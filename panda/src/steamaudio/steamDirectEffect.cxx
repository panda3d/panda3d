/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file steamDirectEffect.cxx
 * @author Jackson Sutherland
 */

#include "pandabase.h"
#include "reMutexHolder.h"

#include "pnotify.h"

#include "steamDirectEffect.h"

#include "config_steamaudio.h"

#include "PTA_float.h"
#include "luse.h"

#include <phonon.h>

TypeHandle SteamDirectEffect::_type_handle;

//vars


//functions

/**
*
**/
SteamDirectEffect::
SteamDirectEffect(SteamAudioProcessor* pros) :
  SteamAudioEffect(pros),
  _dist_atten(SAD_GENERATE),
  _dist_atten_amnt(0.6f),

  _air_absorb(SAD_GENERATE),

  _directivity(SAD_GENERATE),
  _directivity_amnt(0.7f),
  _dipole_amnt(0.5f),
  _dipole_pwr(2.0f),

  _occlusion(SAD_GENERATE),
  _occAmnt(0.4f),

  _transmission(SAD_GENERATE)
{
  _air_eq[0] = 0.9f;
  _air_eq[1] = 0.7f;
  _air_eq[2] = 0.5f;

  _trans_amnt[0] = 0.3f;
  _trans_amnt[1] = 0.2f;
  _trans_amnt[2] = 0.1f;

  IPLDirectEffectSettings effectSettings{};
  effectSettings.numChannels = 2;//Currently, the panda3d implementation always uses 2 channels.

  IPLerror effectCreated = iplDirectEffectCreate(SteamAudioProcessor::_steamContext, &(_pros->_audio_settings), &effectSettings, &_effect);

  if (effectCreated != IPL_STATUS_SUCCESS) {
    steamaudio_cat.error() << "Direct effect was not created successfuly!" << std::endl;
  }
}

/**
*
**/
SteamDirectEffect::
~SteamDirectEffect() {
  iplDirectEffectRelease(&_effect);
}

/**
* Call this to configure a source within this instance's SteamAudioSimulator to simulate the values we need.
* You should make sure to clear/update a sources inputs whenever an effect is changed or removed.
* likewise, make sure sources have their render flags cleared if no channels are using them.
**/
void SteamDirectEffect::
apply_source_render_flags(SteamAudioChannel& channel) {
  ReMutexHolder holder(_lock);

  SteamAudioProcessor::source_properties* source = nullptr;
  //Retrieve a pointer to the source
  if (_pros->has_source(channel._source)) {
    source = _pros->_sources[channel._source].get();
  }
  else {
    return;//Doesn't really make sense to test if the listener is occluded from the perspective of the listener
    //source = &(_pros->_listener);
  }

  source->inputs.flags = IPLSimulationFlags(source->inputs.flags | IPL_SIMULATIONFLAGS_DIRECT);

  //Set flags for calculations
  if (_dist_atten == SAD_GENERATE) {
    source->inputs.directFlags = IPLDirectSimulationFlags(source->inputs.directFlags | IPL_DIRECTSIMULATIONFLAGS_DISTANCEATTENUATION);
  }
  if (_air_absorb == SAD_GENERATE) {
    source->inputs.directFlags = IPLDirectSimulationFlags(source->inputs.directFlags | IPL_DIRECTSIMULATIONFLAGS_AIRABSORPTION);
  }
  if (_directivity == SAD_GENERATE) {
    source->inputs.directFlags = IPLDirectSimulationFlags(source->inputs.directFlags | IPL_DIRECTSIMULATIONFLAGS_DIRECTIVITY);
  }
  if (_occlusion == SAD_GENERATE) {
    source->inputs.directFlags = IPLDirectSimulationFlags(source->inputs.directFlags | IPL_DIRECTSIMULATIONFLAGS_OCCLUSION);
  }
  if (_transmission == SAD_GENERATE) {
    source->inputs.directFlags = IPLDirectSimulationFlags(source->inputs.directFlags | IPL_DIRECTSIMULATIONFLAGS_TRANSMISSION);
  }

  //other direct vals
  //TODO:: allow for changing distance attenuation model?
  //TODO:: allow for changing air absorption model?
  //TODO:: allow for altering the directivity model?
  source->inputs.occlusionType = IPL_OCCLUSIONTYPE_RAYCAST;//Probably unnessicary, but it's nice to have a break from the comments
  //and I really would prefer the cheapest occlusion model to be default.
  //TODO:: allow for use of volumetric occlusion? This also means allowing the radius + # of samples to be set.

  //Set the inputs on the source for direct values
  iplSourceSetInputs(source->source, IPL_SIMULATIONFLAGS_DIRECT, &(source->inputs));
}

/**
* Applies this effect to a channel.
**/
bool SteamDirectEffect::
apply_effect(SteamAudioChannel& channel) {
  nassertr(channel._pros == _pros, false);

  ReMutexHolder holder(_lock);

  IPLContext context = SteamAudioProcessor::_steamContext;

  SteamAudioProcessor::source_properties* source = nullptr;
  //Retrieve a pointer to the source
  if (_pros->has_source(channel._source)) {
    source = _pros->_sources[channel._source].get();
  }
  else {
    source = &(_pros->_listener);
  }

  IPLDirectEffectParams params = source->outputs.direct;
  params.flags = IPLDirectEffectFlags{};

  IPLVector3 sourcePosition = source->inputs.source.origin;//Steam audio +y = up, and -z = forward

  IPLVector3 listenerPosition = _pros->_listener.inputs.source.origin;

  switch (_dist_atten) {//Distance Attenuation
  case SAD_USER:
    params.flags = static_cast<IPLDirectEffectFlags>(params.flags | IPL_DIRECTEFFECTFLAGS_APPLYDISTANCEATTENUATION);
    params.distanceAttenuation = _dist_atten_amnt;
    break;
  case SAD_GENERATE:
    params.flags = static_cast<IPLDirectEffectFlags>(params.flags | IPL_DIRECTEFFECTFLAGS_APPLYDISTANCEATTENUATION);
    _dist_atten_amnt = params.distanceAttenuation;
    break;
  }

  switch (_air_absorb) {//Air Absorption
  case SAD_USER:
    params.flags = static_cast<IPLDirectEffectFlags>(params.flags | IPL_DIRECTEFFECTFLAGS_APPLYAIRABSORPTION);
    params.airAbsorption[0] = _air_eq[0];
    params.airAbsorption[1] = _air_eq[1];
    params.airAbsorption[2] = _air_eq[2];
    break;
  case SAD_GENERATE:
    params.flags = static_cast<IPLDirectEffectFlags>(params.flags | IPL_DIRECTEFFECTFLAGS_APPLYAIRABSORPTION);
    _air_eq[0] = params.airAbsorption[0];
    _air_eq[1] = params.airAbsorption[1];
    _air_eq[2] = params.airAbsorption[2];
    break;
  }

  switch (_directivity) {//Directivity
  case SAD_USER:
    params.flags = static_cast<IPLDirectEffectFlags>(params.flags | IPL_DIRECTEFFECTFLAGS_APPLYDIRECTIVITY);
    params.directivity = _directivity_amnt;
    break;
  case SAD_GENERATE:
    params.flags = static_cast<IPLDirectEffectFlags>(params.flags | IPL_DIRECTEFFECTFLAGS_APPLYDIRECTIVITY);
    _directivity_amnt = params.directivity;
    break;
  }

  switch (_occlusion) {//Directivity
  case SAD_USER:
    params.flags = static_cast<IPLDirectEffectFlags>(params.flags | IPL_DIRECTEFFECTFLAGS_APPLYOCCLUSION);
    params.occlusion = _occAmnt;
    break;
  case SAD_GENERATE:
    params.flags = static_cast<IPLDirectEffectFlags>(params.flags | IPL_DIRECTEFFECTFLAGS_APPLYOCCLUSION);
    _occAmnt = params.occlusion;
    break;
  }

  if (_occlusion != SAD_DISABLED) {//Transmission shouldn't be run without occlusion
    switch (_transmission) {//Directivity
    case SAD_USER:
      params.flags = static_cast<IPLDirectEffectFlags>(params.flags | IPL_DIRECTEFFECTFLAGS_APPLYTRANSMISSION);
      params.transmission[0] = _trans_amnt[0];
      params.transmission[1] = _trans_amnt[1];
      params.transmission[2] = _trans_amnt[2];
      break;
    case SAD_GENERATE:
      params.flags = static_cast<IPLDirectEffectFlags>(params.flags | IPL_DIRECTEFFECTFLAGS_APPLYTRANSMISSION);
      _trans_amnt[0] = params.transmission[0];
      _trans_amnt[1] = params.transmission[1];
      _trans_amnt[2] = params.transmission[2];
      break;
    }
  }

  IPLAudioEffectState tailState = iplDirectEffectApply(_effect, &params, &(channel._buffer), &(channel._buffer));//apply effect in-place

  if (tailState == IPL_AUDIOEFFECTSTATE_TAILREMAINING) {
    return true;
  }
  return false;
}

/**
* This function is similar to apply_effect, but it ignores input audio and simply overwrites the channel's internal buffer
* with the remaining tail samples.
* Therefore, if a previous effect in the chain is still providing samples, it would likely be wise to extract that effect's tail
* and call apply_effect before getting this effect's tail.
*
* Many steam audio effects produce sound that needs to extend beyond the input samples.
* For instance, a binaural effect will need additional time to produce inpulse-response samples to model how sounds bounce off the ear.
* Or reflections need aditional time for delayed reverb to play.
* Therefore, each effect can contain additional tail samples that still need to play, even if input has stopped.
* This function and apply_effect(channel) will return true if there are tail samples remaining.
**/
bool SteamDirectEffect::
get_tail(SteamAudioChannel& channel) {
  if (iplDirectEffectGetTailSize(_effect) > 0) {
    IPLAudioEffectState tailState = iplDirectEffectGetTail(_effect, &(channel._buffer));

    if (tailState == IPL_AUDIOEFFECTSTATE_TAILREMAINING) {
      return true;
    }
  }
  return false;
}


//Distance Attenuation

/**
* SAD_DISABLED,//don't use this sub-effect
* SAD_GENERATE,//automatically generate values
* SAD_USER//use user-provided values
**/
void SteamDirectEffect::
set_distance_attenuation(unsigned short state) {
  ReMutexHolder holder(_lock);
  _dist_atten = state;
}

/**
*
**/
unsigned short SteamDirectEffect::
get_distance_attenuation() {
  return _dist_atten;
}

/**
*Manually sets the ammount of distance attenuation.
**/
void SteamDirectEffect::
set_distance_attenuation_amount(float val) {
  ReMutexHolder holder(_lock);
  _dist_atten_amnt = val;
  _dist_atten = SAD_USER;
}

/**
* 
**/
float SteamDirectEffect::
get_distance_attenuation_amount() {
  return _dist_atten_amnt;
}

//Air Absorption

/**
* SAD_DISABLED,//don't use this sub-effect
* SAD_GENERATE,//automatically generate values
* SAD_USER//use user-provided values
**/
void SteamDirectEffect::
set_air_absorption(unsigned short state) {
  ReMutexHolder holder(_lock);
  _air_absorb = state;
}

/**
*
**/
unsigned short SteamDirectEffect::
get_air_absorption() {
  return _air_absorb;
}

/**
*
**/
void SteamDirectEffect::
set_air_eq(float val1, float val2, float val3) {
  ReMutexHolder holder(_lock);
  _air_eq[0] = val1;
  _air_eq[1] = val2;
  _air_eq[2] = val3;
  _air_absorb = SAD_USER;
}

/**
*
**/
PTA_float SteamDirectEffect::
get_air_eq() {
  PTA_float pta;
  pta.reserve(3);
  pta.push_back(_air_eq[0]);
  pta.push_back(_air_eq[1]);
  pta.push_back(_air_eq[2]);
  return pta;
}

//Directivity

/**
* SAD_DISABLED,//don't use this sub-effect
* SAD_GENERATE,//automatically generate values
* SAD_USER//use user-provided values
**/
void SteamDirectEffect::
set_directivity(unsigned short state) {
  ReMutexHolder holder(_lock);
  _directivity_amnt = state;
}

/**
*
**/
unsigned short SteamDirectEffect::
get_directivity() {
  return _directivity_amnt;
}

/**
*
**/
void SteamDirectEffect::
configure_directivity(float directivity_amnt, float dipole_amnt, float dipole_pwr) {
  ReMutexHolder holder(_lock);
  _directivity_amnt = directivity_amnt;
  _dipole_amnt = dipole_amnt;
  _dipole_pwr = dipole_pwr;
  _directivity = SAD_USER;
}

/**
*
**/
float SteamDirectEffect::
get_directivity_amnt() {
  return _directivity_amnt;
}

/**
*
**/
float SteamDirectEffect::
get_dipole_amnt() {
  return _dipole_amnt;
}

/**
*
**/
float SteamDirectEffect::
get_dipole_pwr() {
  return _dipole_pwr;
}

//Occlusion

/**
* SAD_DISABLED,//don't use this sub-effect
* SAD_GENERATE,//automatically generate values
* SAD_USER//use user-provided values
**/
void SteamDirectEffect::
set_occlusion(unsigned short state) {
  ReMutexHolder holder(_lock);
  _occlusion = state;
}

/**
*
**/
unsigned short SteamDirectEffect::
get_occlusion() {
  return _occlusion;
}

/**
*
**/
void SteamDirectEffect::
set_occlusion_amount(float val) {
  ReMutexHolder holder(_lock);
  _occAmnt = val;
  _occlusion = SAD_USER;
}

/**
*
**/
float SteamDirectEffect::
get_occlusion_ammount() {
  return _occAmnt;
}

//transmission

/**
*
**/
void SteamDirectEffect::
set_transmission(unsigned short state) {
  ReMutexHolder holder(_lock);
  _transmission = state;
}

/**
*
**/
unsigned short SteamDirectEffect::
get_transmission() {
  return _transmission;
}

/**
*
**/
void SteamDirectEffect::
set_transmission_eq(float val1, float val2, float val3) {
  ReMutexHolder holder(_lock);
  _trans_amnt[0] = val1;
  _trans_amnt[1] = val2;
  _trans_amnt[2] = val3;
  _transmission = SAD_USER;
}

/**
*
**/
PTA_float SteamDirectEffect::
get_transmission_eq() {
  PTA_float pta;
  pta.reserve(3);
  pta.push_back(_trans_amnt[0]);
  pta.push_back(_trans_amnt[1]);
  pta.push_back(_trans_amnt[2]);
  return pta;
}
