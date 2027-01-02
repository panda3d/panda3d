/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file steamAudioSceneNode.h
 * @author Jackson Sutherland
 */

#ifndef STEAMAUDIOSCENENODE_H
#define STEAMAUDIOSCENENODE_H

#include "pandabase.h"
#include "pvector.h"
#include "pmap.h"

#include "reMutex.h"

#include "pandaNode.h"
#include "geom.h"
#include "nodePath.h"

#include <phonon.h>

#include "steamAudioProcessor.h"

#include <string>
#include <utility>


/**
* This node represents a Steam Audio "scene". In order for this to be useful though, you must add geometry to the node via one of it's methods.
*
* Note that while steam audio does support dynamic geometry, it expects there to be a primary scene that stays totally static. This is nessicary to bake
* probes for reflections and pathing.
*
* Panda3d's implementation of steam audio treats the SteamAudioSceneNode Nodepath passed into the render function as the "root" of the scene.
* Any SteamAudioSceneNode children of that "root" are treated as dynamic geometry.
* Therefore, you should put all geometry you do not expect to move into the "root" node, and attach auxilary nodes to any large moving objects in your scene.
*
* Sooner or later, we should probably add support for baking probes to this node.
**/
class EXPCL_STEAM_AUDIO SteamAudioSceneNode : public PandaNode {

  friend class SteamAudioProcessor;

PUBLISHED:
  SteamAudioSceneNode(std::string name);
  ~SteamAudioSceneNode();

  void add_material(std::string name, float air_low, float air_mid, float air_hi, float scatter, float trans_lo, float trans_mid, float trans_hi);
  void clear_materials();

  void add_gemometry(Geom* geometry, std::string material, LMatrix4 transform = LMatrix4::ident_mat());

  void add_scene_by_texture_name(NodePath root);

protected:
  SteamAudioSceneNode(const SteamAudioSceneNode &copy);

  IPLScene _scene;

  //I don't think we need these?
  //typedef pvector<IPLStaticMesh> SteamMeshes;
  //SteamMeshes _meshes;

  typedef pmap<std::string, IPLMaterial> SteamMaterials;
  SteamMaterials _materials;

  ReMutex _lock;

private:
  typedef std::pair<Geom*, IPLMaterial> meshBuildArg;
  typedef pvector<meshBuildArg> meshBuildArgs;
  IPLStaticMesh build_mesh(meshBuildArgs args, LMatrix4 transform = LMatrix4::ident_mat());

public:
  static void register_with_read_factory();
  virtual void write_datagram(BamWriter* manager, Datagram& dg);

protected:
  static TypedWritable* make_from_bam(const FactoryParams& params);
  void fillin(DatagramIterator& scan, BamReader* manager);

public:
  static TypeHandle get_class_type() {
    return _type_handle;
  }
  static void init_type() {
    PandaNode::init_type();
    register_type(_type_handle, "SteamAudioSceneNode", PandaNode::get_class_type());
  }
  virtual TypeHandle get_type() const {
    return get_class_type();
  }
  virtual TypeHandle force_init_type() {
    init_type();
    return get_class_type();
  }
private:
  static TypeHandle _type_handle;
};

#endif
