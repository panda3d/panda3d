/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file steamReflectionEffect.h
 * @author Jackson Sutherland
 */

#ifndef STEAMREFLECTIONEFFECT_H
#define STEAMREFLECTIONEFFECT_H

#include "pandabase.h"
#include "typedObject.h"
#include "pta_float.h"

#include "luse.h"

#include "steamAudioEffect.h"

#include <phonon.h>

 /**
 * Renders reflections or reverb.
 *
 * As reflections can be a particularly expensive effect,
 * it is reccomended to save rendering *true* reflections for important sounds.
 * For the rest of your sounds, you can instead use this effect to render reverb.
 * The process of doing this is very simple; You just need to create a SteamAudioChannel with an empty source name,
 * So as to reference the listener as the effect's source.
 * Then, you run every sound through their binaural+direct+etc effects in their own seperate SteamAudioChannels,
 * before mixing all those channels into the one you created for this effect.
 * This way, reverb is calculated for all those sounds at once, saving an incredible amount of processing time and resources.
 **/
class EXPCL_STEAM_AUDIO SteamReflectionEffect : public SteamAudioEffect {

  friend class SteamAudioProcessor;

PUBLISHED:
  SteamReflectionEffect(SteamAudioProcessor* pros);
  ~SteamReflectionEffect();

  virtual void apply_source_render_flags(SteamAudioChannel& channel);
  virtual bool apply_effect(SteamAudioChannel& channel);
  virtual bool get_tail(SteamAudioChannel& channel);

  void set_reverb_scale(float band0, float band1, float band2);
  PTA_float get_reverb_scale();

  void set_hybrid_transition_time(float time);
  float get_hybrid_transition_time();

  void set_hybrid_overlap_percent(float percent);
  float get_hybrid_overlap_percent();

protected:
  IPLReflectionEffect _effect;
  IPLAmbisonicsBinauralEffect _ambisonicsBinauralEffect;

  float _reverbScale[3];
  float _hybridTransitionTime;
  float _hybridOverlap;
public:
  static TypeHandle get_class_type() {
    return _type_handle;
  }
  static void init_type() {
    TypedObject::init_type();
    register_type(_type_handle, "SteamReflectionEffect", SteamAudioEffect::get_class_type());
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
