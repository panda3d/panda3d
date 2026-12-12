/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file steamAudioSceneNode.cxx
 * @author Jackson Sutherland
 */

#include "pandabase.h"

#include "geomVertexReader.h"
#include "geomNode.h"
#include "pnotify.h"
#include "renderState.h"
#include "textureAttrib.h"

#include "reMutexHolder.h"

#include "bamWriter.h"
#include "bamReader.h"
#include "datagram.h"
#include "datagramIterator.h"

#include "vector_uchar.h"

#include "steamAudioSceneNode.h"

#include "steamAudioProcessor.h"

#include <phonon.h>
#include <algorithm>

TypeHandle SteamAudioSceneNode::_type_handle;

//vars


//functions

/**
*
**/
SteamAudioSceneNode::
SteamAudioSceneNode(std::string name) :
  PandaNode(name),
  _lock("SteamAudioSceneNode::_lock")
{
  IPLSceneSettings sceneSettings{};
  sceneSettings.type = IPL_SCENETYPE_DEFAULT;

  if (!(SteamAudioProcessor::_steam_audio_active)) {
    SteamAudioProcessor tempProc = SteamAudioProcessor();
  }

  _scene = nullptr;
  iplSceneCreate(SteamAudioProcessor::_steamContext, &sceneSettings, &_scene);

  add_material("generic", 0.10f, 0.20f, 0.30f, 0.05f, 0.100f, 0.050f, 0.030f);//Add generic material
}

/**
*
**/
SteamAudioSceneNode::
~SteamAudioSceneNode() {
  iplSceneRelease(&_scene);
}

/**
*
**/
SteamAudioSceneNode::
SteamAudioSceneNode(const SteamAudioSceneNode& copy) :
  PandaNode(copy),
  _lock("SteamAudioSceneNode::_lock")
{//Note: Use serialization when implementing this
  //Ensure Steam Audio Context exists
  if (!(SteamAudioProcessor::_steam_audio_active)) {
    SteamAudioProcessor tempProc = SteamAudioProcessor();
  }

  IPLSerializedObjectSettings soSettings{};

  IPLSerializedObject serializedScene = nullptr;
  iplSerializedObjectCreate(SteamAudioProcessor::_steamContext, &soSettings, &serializedScene);

  iplSceneSave(copy._scene, serializedScene);

  IPLSceneSettings sceneSettings{};
  sceneSettings.type = IPL_SCENETYPE_DEFAULT;

  iplSceneLoad(SteamAudioProcessor::_steamContext, &sceneSettings, serializedScene, nullptr, nullptr, &_scene);

  for (auto matIter = copy._materials.begin(); matIter != copy._materials.end(); matIter++) {
    _materials[matIter->first] = matIter->second;
  }//Should also copy generic material...
  if (_materials.find("generic") != _materials.end()) {
    add_material("generic", 0.10f, 0.20f, 0.30f, 0.05f, 0.100f, 0.050f, 0.030f);//But we'll do this as a failsafe.
  }
  

  //TODO:: Copy probes when implemented
}

/**
* Adds a material to this node's internal list.
* When you later add geometry, the associated material can be referenced by name.
*
* See https://valvesoftware.github.io/steam-audio/doc/capi/scene.html#_CPPv411IPLMaterial
* for a explanation on what each parameter does, and some example values.
**/
void SteamAudioSceneNode::
add_material(std::string name, float air_low, float air_mid, float air_hi, float scatter, float trans_lo, float trans_mid, float trans_hi) {
  ReMutexHolder holder(_lock);
  _materials[name] = { { air_low, air_mid, air_hi}, scatter, { trans_lo, trans_mid, trans_hi } };
}

/**
* Adds a material to this node's internal list.
* When you later add geometry, the associated material can be referenced by name.
**/
void SteamAudioSceneNode::
clear_materials() {
  ReMutexHolder holder(_lock);
  _materials.clear();
  add_material("generic", 0.10f, 0.20f, 0.30f, 0.05f, 0.100f, 0.050f, 0.030f);//Add generic material
}

/**
* Constructs an IPLStaticMesh from a vector of pairs between geoms and material names.
* This function exists to define the logic for building a static mesh once,
* so there can be multiple implementations of providing the geoms for one.
**/
IPLStaticMesh SteamAudioSceneNode::
build_mesh(meshBuildArgs args, LMatrix4 transform) {
  ReMutexHolder holder(_lock);

  pvector<IPLVector3> vertices;
  pvector<IPLTriangle> triangles;
  pvector<IPLMaterial> materials;
  pvector<IPLint32> materialIndices;

  int numFoundVerts = 0;//This is an offset; we're combining multiple geoms into one mesh,
  //So we need to offset the verticies referenced by triangles.

  for (int i = 0; i < args.size(); i++) {
    //Materials need to be assigned per-triangle, so we set them up here.
    IPLMaterial argMat = args[i].second;

    int matSlot = 0;

    bool matFound = false;
    for (int m = 0; m < materials.size(); m++) {
      if (
        materials[m].absorption[0] == argMat.absorption[0] && materials[m].absorption[1] == argMat.absorption[1] && materials[m].absorption[2] == argMat.absorption[2] &&
        materials[m].scattering == argMat.scattering &&
        materials[m].transmission[0] == argMat.transmission[0] && materials[m].transmission[1] == argMat.transmission[1] && materials[m].transmission[2] == argMat.transmission[2]
        ) {
        matSlot = m;
        matFound = true;
        break;
      }
    }
    if (!matFound) {
      materials.push_back(argMat);
      matSlot = materials.size() - 1;
    }

    //Make Triangles
    //This might seem counter-intuitive to do before we record the vertex positions;
    //But this lets us increment numFoundVerts while processing verticies, so we can keep triangle references matched with their origin.
    //Since we're rolling multiple geoms into one IPLStaticMesh
    for (auto p = 0; p < args[i].first->get_num_primitives(); ++p) {
      CPT(GeomPrimitive) prim = args[i].first->get_primitive(i)->decompose();

      if (prim->get_primitive_type() != GeomEnums::PT_polygons) {//Probably line segments, return
        continue;
      }

      for (auto j = 0; j < prim->get_num_vertices(); j += 3) {
        triangles.push_back({ prim->get_vertex(j) + numFoundVerts, prim->get_vertex(j + 1) + numFoundVerts, prim->get_vertex(j + 2) + numFoundVerts });
        materialIndices.push_back(matSlot);//We need to push back per triangle
      }
    }

    //Begin Processing Verticies
    CPT(GeomVertexData) vdata = args[i].first->get_vertex_data();
    GeomVertexReader vertex(vdata, "vertex");

    while (!vertex.is_at_end()) {
      LVector3 v = vertex.get_data3();

      
      v = (LVector3)(transform.xform_point(v));
      

      vertices.push_back({ v.get_x(), v.get_z(), -v.get_y() });

      numFoundVerts++;
    }
  }

  IPLStaticMeshSettings staticMeshSettings{};
  staticMeshSettings.numVertices = vertices.size();
  staticMeshSettings.numTriangles = triangles.size();
  staticMeshSettings.numMaterials = materials.size();
  staticMeshSettings.vertices = vertices.data();
  staticMeshSettings.triangles = triangles.data();
  staticMeshSettings.materialIndices = materialIndices.data();
  staticMeshSettings.materials = materials.data();

  IPLStaticMesh staticMesh = nullptr;
  iplStaticMeshCreate(_scene, &staticMeshSettings, &staticMesh);

  return staticMesh;
}


/**
* Adds a Geom to this node's internal Steam Audio scene.
* This isn't particularly semantically efficeint, but it may be ideal for a more custom way
* of adding geometry.
*
* geometry is assumed to be relative to this node.
*
* If transform is optionally defined, verticies will be transformed accordingly.
* One way this may be useful is by getting the transform via thisNode.get_mat(nodePathWhereGeomIsLocated)
* So that the geom is essentially placed where it belongs in the scene graph.
**/
void SteamAudioSceneNode::
add_gemometry(Geom* geometry, std::string material, LMatrix4 transform) {
  ReMutexHolder holder(_lock);

  nassertv(_materials.find(material) != _materials.end());
  IPLStaticMesh mesh = build_mesh(meshBuildArgs{ meshBuildArg{geometry, _materials[material]}, }, transform);

  iplStaticMeshAdd(mesh, _scene);
  iplSceneCommit(_scene);
}

/**
* Iterates through a nodepath's decendents and adds all encountered GeomNodes to this node's scene.
* Additionally, this function will try to match the name of the base texture of a geom to any coorisponding
* audio materials defined within this node.
*
* The rationale behind this is that each texture would represent some unique kind of surface;
* This isn't the most efficient or the most open way to build the scene, but it's an abstraction that may speed implementation along.
*
* All geometry is assumed to be relative to this nodepath, so it's probably a good idea to keep this node
* uniform with whatever nodepath you scan from.
**/
void SteamAudioSceneNode::
add_scene_by_texture_name(NodePath root) {
  ReMutexHolder holder(_lock);

  NodePathCollection geomNodeCollection = root.find_all_matches("**/+GeomNode");

  meshBuildArgs args = {};

  for (auto i = 0; i < geomNodeCollection.get_num_paths(); ++i) {
    PT(GeomNode) geomnode = DCAST(GeomNode, geomNodeCollection.get_path(i).node());

    for (auto j = 0; j < geomnode->get_num_geoms(); ++j) {
      CPT(Geom) geom = geomnode->get_geom(j);
      const RenderState* state = geomnode->get_geom_state(j);

      std::string matName = "generic";
      if (state->has_attrib(TextureAttrib::get_class_type())) {
        const TextureAttrib* texAttr = DCAST(TextureAttrib, state->get_attrib(TextureAttrib::get_class_type()));
        if (texAttr == nullptr) { continue; }
        Texture* tex = texAttr->get_texture();
        if (tex != nullptr && _materials.find(tex->get_name()) != _materials.end()) {
          matName = tex->get_name();
        }
      }

      args.push_back(meshBuildArg{(Geom*)geom.p(), _materials[matName]});
    }
    IPLStaticMesh mesh = build_mesh(args, root.get_mat(geomNodeCollection.get_path(i)));

    iplStaticMeshAdd(mesh, _scene);
    iplStaticMeshRelease(&mesh);
  }

  iplSceneCommit(_scene);
}

/**
 * Tells the BamReader how to create objects of type SteamAudioSceneNode.
 */
void SteamAudioSceneNode::
register_with_read_factory() {
  BamReader::get_factory()->register_factory(get_class_type(), make_from_bam);
}

/**
 * Writes the contents of this object to the datagram for shipping out to a
 * Bam file.
 */
void SteamAudioSceneNode::
write_datagram(BamWriter* manager, Datagram& dg) {
  PandaNode::write_datagram(manager, dg);

  IPLSerializedObjectSettings soSettings{};

  IPLSerializedObject serializedScene = nullptr;
  iplSerializedObjectCreate(SteamAudioProcessor::_steamContext, &soSettings, &serializedScene);

  iplSceneSave(_scene, serializedScene);

  IPLbyte* data = iplSerializedObjectGetData(serializedScene);
  IPLsize size = iplSerializedObjectGetSize(serializedScene);

  // Construct the vector_uchar using begin and end pointers
  dg.add_blob32(vector_uchar(data, data + size));
}

/**
 * This function is called by the BamReader's factory when a new object of
 * type SteamAudioSceneNode is encountered in the Bam file.  It should create the
 * SteamAudioSceneNode and extract its information from the file.
 */
TypedWritable* SteamAudioSceneNode::
make_from_bam(const FactoryParams& params) {
  SteamAudioSceneNode* node = new SteamAudioSceneNode("");
  DatagramIterator scan;
  BamReader* manager;

  parse_params(params, scan, manager);
  node->fillin(scan, manager);

  return node;
}

/**
 * This internal function is called by make_from_bam to read in all of the
 * relevant data from the BamFile for the new SteamAudioSceneNode.
 */
void SteamAudioSceneNode::
fillin(DatagramIterator& scan, BamReader* manager) {
  PandaNode::fillin(scan, manager);

  if (!(SteamAudioProcessor::_steam_audio_active)) {//ensure we have steam audio context
    SteamAudioProcessor tempProc = SteamAudioProcessor();
  }

  vector_uchar sceneBlob = scan.get_blob32();

  IPLSerializedObjectSettings sSceneSettings{};
  sSceneSettings.size = sceneBlob.size();
  sSceneSettings.data = sceneBlob.data();

  IPLSerializedObject serializedScene = nullptr;
  iplSerializedObjectCreate(SteamAudioProcessor::_steamContext, &sSceneSettings, &serializedScene);

  IPLSceneSettings sceneSettings{};
  sceneSettings.type = IPL_SCENETYPE_DEFAULT;

  iplSceneLoad(SteamAudioProcessor::_steamContext, &sceneSettings, serializedScene, nullptr, nullptr, &_scene);
}
