/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file steamAudioProcessor.h
 * @author Jackson Sutherland
 */

#ifndef STEAMAUDIOPROCESSOR_H
#define STEAMAUDIOPROCESSOR_H

#include "pandabase.h"
#include "typedObject.h"

#include "plist.h"
#include "pmap.h"
#include "pset.h"
#include "pvector.h"

#include "pta_LVecBase3.h"
#include "reMutex.h"

#include "nodePath.h"

#include <phonon.h>

#include <string>
#include <memory>

//class NodePath;//Not used yet, but would be useful for automatic setting of source/listener transforms.
#include "movieAudioCursor.h"
class UserDataAudio;

class SteamAudioEffect;
class SteamDirectEffect;
class SteamBinauralEffect;
class SteamReflectionEffect;

class SteamAudioSceneNode;

class SteamAudioChannel;

/**
* This class is what processes audio data and applies steam audio effects.
**/
class EXPCL_STEAM_AUDIO SteamAudioProcessor : public TypedReferenceCount {
PUBLISHED:
  SteamAudioProcessor();
  ~SteamAudioProcessor();

  //source methods
  bool make_source(std::string source_name);
  bool remove_source(std::string source_name);
  //TODO:: remove_source

  //source transformation methods
  void set_source_transform(std::string source_name, const LVecBase3& pos);
  void set_listener_transform(const LVecBase3& pos);

  //Clearing source flags
  void clear_source_flags(std::string source_name);
  void clear_all_source_flags();

  bool has_source(std::string name);
  int get_num_sources();
  void clear_all_sources();

  //Simulation
  void run_simulation(SteamAudioSceneNode& scene, const NodePath& root);

  //configuration
  int get_frame_size();

  int get_sample_rate();

protected:
  friend class SteamAudioEffect;
  friend class SteamDirectEffect;
  friend class SteamBinauralEffect;
  friend class SteamReflectionEffect;

  friend class SteamAudioSceneNode;

  friend class SteamAudioChannel;

  static bool _steam_audio_active;//track if the context has been made.
  //context will be made once at least one instance of this class has been constructed.
  static IPLContext _steamContext;
  IPLSimulator _simulator;
  IPLSimulationSettings _simulation_settings;

  //configuration
  unsigned int _frame_size;
  unsigned int _sample_rate;

  void sa_coordinate_transform(float x1, float y1, float z1, IPLVector3& vals);

  IPLAudioSettings _audio_settings;

  //Used both for the processor's ambisonics binaural effect, and for SteamBinauralEffect
  IPLHRTF _hrtf;//head relative transfer function

  //sources/simulation
  class source_properties {
  public:
    source_properties();
    source_properties(IPLSimulator _simulator);
    void initialize(IPLSimulator _simulator);
    void destroy();
  private:
    source_properties(const SteamAudioProcessor&) = delete;
    source_properties& operator=(const SteamAudioProcessor&) = delete;

    friend class SteamAudioProcessor;
    friend class SteamAudioEffect;
    friend class SteamDirectEffect;
    friend class SteamBinauralEffect;
    friend class SteamReflectionEffect;

    IPLVector3 sourcePos;
    IPLCoordinateSpace3 sourceCoord;//TODO::Verify that there's actually a reason to keep a duplicate of this information that's
    //already inside inputs. So far, the only real use for this has been preserving transform after resetting source flags,
    //But even then sourcePos is probably redundant on it's own.
    //And we could just make a temporary copy of the transform instead of constantly saving it in memory.
    //For right now though, I want to get everything working first. changing this should be trivial.

    IPLSimulationInputs inputs;
    IPLSimulationOutputs outputs;

    IPLSource source;//This will be done hackilly; see constructor function for details.

    bool source_invalidated;//if true, then the inputs for this source were changed and iplSourceSetInputs needs to be called on this source before the next simulation.

    IPLSimulator simulatorPointer;//Exists so the destructor can properly remove the source
  };

  typedef pmap<std::string, std::unique_ptr<source_properties>> Sources;
  Sources _sources;

  source_properties _listener;

private:
  //reMutex
  ReMutex _lock;//I think a full ReMutex is better, as this is a prime canidate for using threads

public:
  //delete copy operations
  SteamAudioProcessor(const SteamAudioProcessor&) = delete;
  SteamAudioProcessor& operator=(const SteamAudioProcessor&) = delete;

  void force_simulator_commit();

public:
  static TypeHandle get_class_type() {
    return _type_handle;
  }
  static void init_type() {
    TypedReferenceCount::init_type();
    register_type(_type_handle, "SteamAudioProcessor", TypedReferenceCount::get_class_type());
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
