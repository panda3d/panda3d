/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file steamAudioProcessor.cxx
 * @author Jackson Sutherland
 */

#include "config_steamaudio.h"
#include "steamAudioProcessor.h"
#include "steamAudioEffect.h"
#include "steamAudioSceneNode.h"

#include "reMutexHolder.h"
#include "userDataAudio.h"
#include "lmatrix.h"
#include "coordinateSystem.h"
#include "luse.h"

#include <vector>
#include <algorithm>
#include <cmath>


TypeHandle SteamAudioProcessor::_type_handle;

bool SteamAudioProcessor::_steam_audio_active = false;
IPLContext SteamAudioProcessor::_steamContext = IPLContext{};//temporary and invalid; constructed proper in processor construction


/**
*
* frame_size sets how long a segment of audio is processed when render_effects is called.
* Essentially, audio sources and moving objects do not move in steam audio's simulations
* during a single "frame".
* It's a good idea to tie the frame size with how often you pass updated positions to this class.
* (Or vice-versa.)
*
* In the future, there may be ways to render particular effects; like occlusion; more frequently. In this case, frame_size should be the largest delay any effect has before being re-rendered.
*
* sample rate is both the rate that steam audio processes sound, and the rate at which it will be played back, regardless the rate of any audio you buffer in.
*
* Currently there is no way to adjust these values, they are set at 512 and 44100 respectively.
*
* _frame_size cannot be larger than 4096.
**/
SteamAudioProcessor::
SteamAudioProcessor() :
  _lock("SteamAudioProcessor::_lock")
{
  _frame_size = 512;
  _sample_rate = 44100;

  _audio_settings = IPLAudioSettings{};
  _audio_settings.samplingRate = _sample_rate;
  _audio_settings.frameSize = _frame_size;

  if (!_steam_audio_active) {
    //create context
    IPLContextSettings contextSettings{};
    contextSettings.version = STEAMAUDIO_VERSION;

    _steamContext = IPLContext{};
    IPLerror contextCreated = iplContextCreate(&contextSettings, &_steamContext);

    if (contextCreated != IPL_STATUS_SUCCESS) {
      steamaudio_cat.error() << "Steam Audio context was not created successfuly!" << std::endl;
      return;
    }
    else {
      _steam_audio_active = true;
    }
  }

  //create simulator
  //This is not my favorite code that I've written. In hindsight, I should have considered making a SteamAudioSimulationParameters class where parameters could be set before construction.
  //(This is also ugly. but the simulation will simply not run and not throw an error if these aren't defined so *oh well.*)
  //Either way, there are so many parameters to be set here it would be unbelivably ugly to include all this in a constructor.
  //At least there's one advantage to not having *any* constructor parameters yet.
  //If a parameter class is added later, we can have a static default instance of that. Then a constructor that doesn't accept parameters can just call the other constructor,
  //passing in the static default. And voila, no code will be nessicarily depricated.
  // 
  //TODO::Determine if maxDuration needs to be preserved and accessible to effects. see SteamReflectionEffect's constructor.
  _simulation_settings = IPLSimulationSettings{};
  _simulation_settings.flags = IPLSimulationFlags(IPL_SIMULATIONFLAGS_DIRECT | IPL_SIMULATIONFLAGS_REFLECTIONS);// | IPL_SIMULATIONFLAGS_PATHING//TODO::Add this flag in when pathing support is added.
  _simulation_settings.sceneType = IPL_SCENETYPE_DEFAULT;//This actually refers to the raytracer we use. TODO:: If support for hardware ray-tracing is added,
  //detect the best option, and set it here.
  _simulation_settings.reflectionType = IPL_REFLECTIONEFFECTTYPE_HYBRID;//TODO:: This is a strong contender for a configurable feature.
  _simulation_settings.maxNumOcclusionSamples = 1;//TODO:: another strong candidate for configuration.
  _simulation_settings.maxNumRays = 4096;//Is this too many? too few? I have no idea.
  _simulation_settings.numDiffuseSamples = 32;
  _simulation_settings.maxDuration = 2.0f;
  _simulation_settings.maxOrder = 1;
  _simulation_settings.maxNumSources = 16;
  _simulation_settings.numThreads = 1;//TODO:: Multiple threads would be nice, but I'm not sure it should be enabled by default?

  _simulation_settings.samplingRate = _sample_rate;
  _simulation_settings.frameSize = _frame_size;

  _simulator = IPLSimulator{};
  IPLerror simulatorCreated = iplSimulatorCreate(_steamContext, &_simulation_settings, &_simulator);

  if (simulatorCreated != IPL_STATUS_SUCCESS) {
    steamaudio_cat.error() << "simulator was not created successfuly!" << std::endl;
  }

  _listener.initialize(_simulator);

  //Create HRTF
  IPLHRTFSettings hrtfSettings{};
  hrtfSettings.type = IPL_HRTFTYPE_DEFAULT;
  hrtfSettings.volume = 1.0;

  _hrtf = nullptr;
  IPLerror hrtfCreated = iplHRTFCreate(_steamContext, &_audio_settings, &hrtfSettings, &_hrtf);

  if (hrtfCreated != IPL_STATUS_SUCCESS) {
    steamaudio_cat.error() << "hrtf was not created successfuly!" << std::endl;
  }
  assert(_hrtf != nullptr);
}

SteamAudioProcessor::
~SteamAudioProcessor() {
  //TODO::delete anything created with new! (Buffer data, etc)
  //Remember to deallocate anything allocated for steam audio!

  clear_all_sources();
  _listener.destroy();

  iplSimulatorRelease(&_simulator);
  //iplContextRelease(&_steamContext);//TODO:: if there actually is a situation where we want to destroy the context,
  //add a function to do it there.

  iplHRTFRelease(&_hrtf);
}

/**
*Steam Audio has different different axes, so this quickly translates them.
*/
inline void SteamAudioProcessor::
sa_coordinate_transform(float x1, float y1, float z1, IPLVector3& vals) {
  vals.x = x1;
  vals.y = z1;
  vals.z = -y1;
}


//sources
/**
* Adds a source to this Processor's internal list.
* SteamAudioChannels will reference a particular source_name, coorisponding to the name entered into this function.
*
* This is an abstraction around more complex code for creating, updating, and removing sources from steam audio.
* However, Sources will still need to know what effects you intend to simulate.
* Therefore, please call SteamAudioEffect.apply_source_render_flags(channel) after configuring the effect to set these flags.
*
* Steam Audio has a maximum number of sources that may be simulated at any given time. In the future, this may become configurable.
* In the mean time however, this maximum is hard-coded to 16 sources.
* More sources may exist, however they will not be simultaniously simulated.
* NOTE: Sources will not be simulated for reflections or pathing if their respective render flags are not set-
* This means more than 16 sources will be simulated, just only for the effects that they are set for.
**/
bool SteamAudioProcessor::
make_source(std::string source_name) {
  ReMutexHolder holder(_lock);
  if ((_sources.count(source_name) < 1) && _sources.max_size() > _sources.size() && source_name.size() > 0) {
    _sources.emplace(source_name, std::make_unique<source_properties>(_simulator));
      return true;
  }
  else {
    return false;
  }
}

/**
* Removes a source from this processor's internal list.
* Note that this will likely cause all SteamAudioChannels referencing this
* source to start being relative to the listener.
**/
bool SteamAudioProcessor::
remove_source(std::string source_name) {
  ReMutexHolder holder(_lock);
  if (has_source(source_name)) {
    _sources.erase(source_name);
    return true;
  }
  else {
    return false;
  }
}

/**
* If no source name is previded, defaults to the listener.
**/
void SteamAudioProcessor::
set_source_transform(std::string source_name, const LVecBase3& pos) {
  ReMutexHolder holder(_lock);
  source_properties* source;
  if (has_source(source_name)) {
    source = _sources[source_name].get();
  }
  else {
    source = &(_listener);
  }
  sa_coordinate_transform(pos.get_x(), pos.get_y(), pos.get_z(), source->inputs.source.origin);

  iplSourceSetInputs(source->source, IPLSimulationFlags(IPL_SIMULATIONFLAGS_DIRECT | IPL_SIMULATIONFLAGS_REFLECTIONS | IPL_SIMULATIONFLAGS_PATHING), &(source->inputs));
}

void SteamAudioProcessor::
set_listener_transform(const LVecBase3& pos) {
  set_source_transform("", pos);
}

/**
* Configures all elements of a source's coordinate space except for the origin.
* If no source name is previded, defaults to the listener.
**/
void SteamAudioProcessor::
set_source_coordinate_space(std::string source_name, const LVecBase3& ahead, const LVecBase3& up, const LVecBase3& right) {
  ReMutexHolder holder(_lock);
  source_properties* source;
  if (has_source(source_name)) {
    source = _sources[source_name].get();
  }
  else {
    source = &(_listener);
  }
  LVecBase3 normalized = ahead.normalized();
  sa_coordinate_transform(normalized.get_x(), normalized.get_y(), normalized.get_z(), source->inputs.source.ahead);
  normalized = up.normalized();
  sa_coordinate_transform(normalized.get_x(), normalized.get_y(), normalized.get_z(), source->inputs.source.up);
  normalized = right.normalized();
  sa_coordinate_transform(normalized.get_x(), normalized.get_y(), normalized.get_z(), source->inputs.source.right);
}

/**
*
**/
void SteamAudioProcessor::
set_listener_coordinate_space(const LVecBase3& ahead, const LVecBase3& up, const LVecBase3& right) {
  set_source_coordinate_space("", ahead, up, right);
}

/**
* Sets a source's position and coordinate space from a nodepath, as relative to another nodepath.
* If the two nodepaths aren't connected, returns false.
**/
bool SteamAudioProcessor::
set_source_from_nodepath(std::string source_name, const NodePath& root, const NodePath& source) {
  ReMutexHolder holder(_lock);
  if (source.get_common_ancestor(root).is_empty()) {
    return false;
  }

  set_source_transform(source_name, source.get_pos(root));

  LVector3f ahead = root.get_relative_vector(source, LVector3f(0.0f, 1.0f, 0.0f));
  LVector3f up = root.get_relative_vector(source, LVector3f(0.0f, 0.0f, 1.0f));
  LVector3f right = root.get_relative_vector(source, LVector3f(1.0f, 0.0f, 0.0f));
  set_source_coordinate_space(source_name, ahead, up, right);

  return true;
}

/**
* Sets the listener's position and coordinate space from a nodepath, as relative to another nodepath.
**/
bool SteamAudioProcessor::
set_listener_from_nodepath(const NodePath& root, const NodePath& source) {
  return set_source_from_nodepath("", root, source);
}

/**
* clears the render flags for a given source.
*
* This is meant to be called when a effect that is meant to be applied to a particular source changes.
* As the effect may need a greater or lesser amount of data,
* It's valuable to call this before using effect.set_render_flags() to limit the amount of calculations the simulator does.
**/
void SteamAudioProcessor::
clear_source_flags(std::string source_name) {
  if (!has_source(source_name)) { return; }
  IPLSimulationInputs newInputs{};
  newInputs.source = _sources[source_name]->inputs.source;//Preserve the transform
  _sources[source_name]->inputs = newInputs;
  iplSourceSetInputs(_sources[source_name]->source, IPLSimulationFlags(IPL_SIMULATIONFLAGS_DIRECT | IPL_SIMULATIONFLAGS_REFLECTIONS), &(_sources[source_name]->inputs));//| IPL_SIMULATIONFLAGS_PATHING
}

/**
* Like clear_source_flags(), but applies to all sources.
**/
void SteamAudioProcessor::
clear_all_source_flags() {
  for (auto s = _sources.begin(); s != _sources.end(); s++) {
    s->second->inputs = {};
    iplSourceSetInputs(s->second->source, IPLSimulationFlags(IPL_SIMULATIONFLAGS_DIRECT | IPL_SIMULATIONFLAGS_REFLECTIONS | IPL_SIMULATIONFLAGS_PATHING), &(s->second->inputs));
  }
}

/**
*
**/
bool SteamAudioProcessor::
has_source(std::string source_name) {
  return (_sources.count(source_name) == 1);
}

/**
*
**/
int SteamAudioProcessor::
get_num_sources() {
  return _sources.size();
}

/**
*
**/
void SteamAudioProcessor::
clear_all_sources() {
  ReMutexHolder holder(_lock);
  for (auto s = _sources.begin(); s != _sources.end(); s++) {
    s->second->destroy();
  }
  _sources.clear();
//TODO:: Make sure the absence of sources doesn't break anything
}

//configuration

/**
*
**/
int SteamAudioProcessor::
get_frame_size() {
  return _frame_size;
}

/**
*
**/
int SteamAudioProcessor::
get_sample_rate() {
  return _sample_rate;
}

/**
*
**/
void SteamAudioProcessor::
force_simulator_commit() {
  ReMutexHolder holder(_lock);
  iplSimulatorCommit(_simulator);
}

//Rendering/Output
/**
* Runs a simulation based on the passed scene,
* and saves the output.
*
* !It is reccomended to run this in a seperate thread!
* 
* Note that the duration of one frame is not tied to the application framerate;
* it is instead an abstract number of samples. This number of samples / the sample rate determines how often you should
* render audio.
* At the time of writing, frame size and sample rate are hard-coded to 512 and 44100. We may add the ability to choose a frame size and sample rate in the future.
*
* The inputs scene and root are both required.
* scene represents the SteamAudioSceneNode that contains all static geometry, as well as baked nodes if they are present.
* root is a nodepath who's children will be searched for additional SteamAudioSceneNodes that will represent dynamic geometry.
*
* The reason for this distinction is that we don't expect panda3d scenes to be built around steam audio;
* there's a high likelyhood that SteamAudioSceneNodes will be parented to their associated scenes/gameobjects rather than being a critical part of the hierarchy.
**/
void SteamAudioProcessor::
run_simulation(SteamAudioSceneNode& scene, const NodePath& root) {
  ReMutexHolder holder(_lock);

  //prepare scene for rendering
  pvector<IPLInstancedMesh> instancedMeshes{};

  LMatrix4f to_steam = LMatrix4f::convert_mat(get_default_coordinate_system(), CS_yup_left);
  LMatrix4f from_steam = LMatrix4f::convert_mat(CS_yup_left, get_default_coordinate_system());

  NodePathCollection sceneNodeCollection = root.find_all_matches("**/+SteamAudioSceneNode");
  for (auto i = 0; i < sceneNodeCollection.get_num_paths(); ++i) {
    NodePath np = sceneNodeCollection.get_path(i);
    if (np.node() == &scene) continue;
    LMatrix4f steamTransform = from_steam * np.get_mat()* to_steam;

    IPLMatrix4x4 transform = { {
      {steamTransform[0][0], steamTransform[0][1], steamTransform[0][2], steamTransform[0][3],},
      {steamTransform[1][0], steamTransform[1][1], steamTransform[1][2], steamTransform[1][3],},
      {steamTransform[2][0], steamTransform[2][1], steamTransform[2][2], steamTransform[2][3],},
      {steamTransform[3][0], steamTransform[3][1], steamTransform[3][2], steamTransform[3][3],}
    } };

    IPLInstancedMeshSettings instancedMeshSettings{};
    instancedMeshSettings.subScene = ((SteamAudioSceneNode*)np.node())->_scene;
    instancedMeshSettings.transform = transform;

    IPLInstancedMesh instancedMesh = nullptr;
    iplInstancedMeshCreate(scene._scene, &instancedMeshSettings, &instancedMesh);

    instancedMeshes.push_back(instancedMesh);
  }

  iplSceneCommit(scene._scene);

  iplSimulatorSetScene(_simulator, scene._scene);

  //Configure listener (and other parameters?)
  //TODO:: Allow for configuration of shared inputs. see: https://valvesoftware.github.io/steam-audio/doc/capi/simulation.html#_CPPv425IPLSimulationSharedInputs
  IPLSimulationSharedInputs sharedInputs{};
  sharedInputs.listener = _listener.inputs.source;
  sharedInputs.numRays = 4096;
  sharedInputs.numBounces = 16;
  sharedInputs.duration = 2.0f;
  sharedInputs.order = 1;
  sharedInputs.irradianceMinDistance = 1.0f;
  iplSimulatorSetSharedInputs(_simulator, IPLSimulationFlags(IPL_SIMULATIONFLAGS_DIRECT | IPL_SIMULATIONFLAGS_REFLECTIONS), &sharedInputs);//| IPL_SIMULATIONFLAGS_PATHING//TODO::Again, add pathing later

  //Commit the simulator
  iplSimulatorCommit(_simulator);

  //TODO:: remember to select if a reflection mixer is used based on the model!
  
  //run simulation
  iplSimulatorRunDirect(_simulator);
  iplSimulatorRunReflections(_simulator);
  //Todo:: add other simulator calls

  //grab outputs for each source
  for (auto s = _sources.begin(); s != _sources.end(); s++) {
    auto source = s->second.get();
    iplSourceGetOutputs(source->source, source->inputs.flags, &(source->outputs));
  }
  iplSourceGetOutputs(_listener.source, _listener.inputs.flags, &(_listener.outputs));//Get listener outputs

  //Remove instanced meshes and scene
  auto imSize = instancedMeshes.size();
  for (int i = 0; i < imSize; i++) {
    iplInstancedMeshRemove(instancedMeshes[i], scene._scene);
  }
  iplSceneCommit(scene._scene);
  iplSimulatorSetScene(_simulator, nullptr);
  iplSimulatorCommit(_simulator);
}

//source_properties
/**
*Constructs an invalid source_
* Nessicary for listener to exist.
**/
SteamAudioProcessor::source_properties::
source_properties() : source{}, source_invalidated(false), simulatorPointer(nullptr) {
  simulatorPointer = nullptr;

  IPLSourceSettings sourceSettings{};

  inputs = IPLSimulationInputs{};
}

SteamAudioProcessor::source_properties::
source_properties(IPLSimulator _simulator) :
  source_properties()
{
  initialize(_simulator);
}

void SteamAudioProcessor::source_properties::
initialize(IPLSimulator _simulator) {
  simulatorPointer = _simulator;

  //So, we're going to be a bit hacky and set all of IPLSourceSettings's flags to true.
  //This isn't the cleanest and doesn't allow for the end-developer to have full control over the optimisation,
  //But IPLSourceSettings cannot be dynamically changed.
  //Instead, we can use IPLSimulationInputs for dynamically setting if simulations are run with a source.

  IPLSourceSettings sourceSettings{};
  sourceSettings.flags = IPLSimulationFlags(IPL_SIMULATIONFLAGS_DIRECT | IPL_SIMULATIONFLAGS_REFLECTIONS | IPL_SIMULATIONFLAGS_PATHING);
  iplSourceCreate(_simulator, &sourceSettings, &source);

  inputs = IPLSimulationInputs{};
  outputs = IPLSimulationOutputs{};
  //flags are set when a source is added or modified.
  inputs.source.up = IPLVector3{ 0.0f, 1.0f, 0.0f };
  inputs.source.right = IPLVector3{ 1.0f, 0.0f, 0.0f };
  inputs.source.ahead = IPLVector3{ 0.0f, 0.0f, -1.0f };//In steam audio, -z is forward
  inputs.source.origin = IPLVector3{ 0.0f, 0.0f, 0.0f };

  iplSourceAdd(source, _simulator);
  iplSimulatorCommit(_simulator);
}

void SteamAudioProcessor::source_properties::
destroy() {
  iplSourceRemove(source, simulatorPointer);
  iplSourceRelease(&source);
}
