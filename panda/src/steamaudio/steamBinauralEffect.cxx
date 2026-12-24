/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file steamBinauralEffect.cxx
 * @author Jackson Sutherland
 */

#include "pandabase.h"
#include "reMutexHolder.h"

#include "pnotify.h"

#include "config_steamaudio.h"
#include "steamBinauralEffect.h"
#include "steamAudioProcessor.h"

#include <phonon.h>
#include <string>

TypeHandle SteamBinauralEffect::_type_handle;

//vars


//functions

/**
* Note that this class needs additional information while initializing. This is because one step of the process of spatializing audio is quite costly,
* so we do it here during construction rather than freeze the audio processing thread.
* To use this effect properly, ensure that you are passing the same frame_rate and sample_rate that you use for your processor.
* Creating the HRTF this effect uses internally is very time-expensive, so it's reccomended that you avoid creating instances of this on the fly.
* TODO:: it might be valuable to provide a system for caching different hrtfs on the fly.
**/
SteamBinauralEffect::
SteamBinauralEffect(SteamAudioProcessor* pros) :
  SteamAudioEffect(pros)
{
  _directionCalculation = true;
  _direction = LVector3(0, 1, 0);

  _spatial_blend = 1.0f;

  //Construct the HRTF
  IPLHRTFSettings hrtfSettings{};
  hrtfSettings.type = IPL_HRTFTYPE_DEFAULT;
  hrtfSettings.volume = 1.0;

  IPLerror hrtfCreated = iplHRTFCreate(SteamAudioProcessor::_steamContext, &(_pros->_audio_settings), &hrtfSettings, &_hrtf);

  if (hrtfCreated != IPL_STATUS_SUCCESS) {
    steamaudio_cat.error() << "hrtf was not created successfuly!" << std::endl;
  }
  assert(_hrtf != nullptr);

  //Construct the binaural effect
  IPLBinauralEffectSettings effectSettings{};
  effectSettings.hrtf = _hrtf;

  _effect = nullptr;
  IPLerror effectCreated = iplBinauralEffectCreate(SteamAudioProcessor::_steamContext, &(_pros->_audio_settings), &effectSettings, &_effect);

  if (effectCreated != IPL_STATUS_SUCCESS) {
    steamaudio_cat.error() << "Binaural effect was not created successfuly!" << std::endl;
  }
}

/**
*
**/
SteamBinauralEffect::
~SteamBinauralEffect() {//TODO:: implement

}

/**
* Manually set the direction of the binaural effect.
* This is the direction from the listener's position to a sound source.
* This also disables automatic direction calculation.
*
* The vector is normalized within the function for you.
**/
void SteamBinauralEffect::
set_binaural_direction(LVector3 direction) {
  ReMutexHolder holder(_lock);

  _direction = direction.normalized();
  _directionCalculation = false;
}

LVector3 SteamBinauralEffect::
get_binaural_direction() {
  return _direction;
}

void SteamBinauralEffect::
set_binaural_direction_auto() {
  ReMutexHolder holder(_lock);

  _directionCalculation = true;
}

/**
* The spatial blend of this effect determines the ratio to which spatialized audio is mixed with input audio.
* If it is set to 1, you only hear spatialized audio, and if 0 you only hear input audio. (Which wouldn't be very useful.)
* One use case for this is if you want a sound to fade from being spatialized to being diagetic as you approach it.
*
* Spatial blend is set to 1 by default.
**/
void SteamBinauralEffect::
set_spatial_blend(float blend) {
  ReMutexHolder holder(_lock);

  _spatial_blend = blend;
}

float SteamBinauralEffect::
get_spatial_blend() {
  return _spatial_blend;
}

/**
* **NOTE: SteamBinauralEffect doesn't actually use render flags, so you don't need to call this.**
* Nothing will go wrong if you do call it, though.
* 
* Call this to configure a source within this instance's SteamAudioSimulator to simulate the values we need.
* You should make sure to clear/update a sources inputs whenever an effect is changed or removed.
* likewise, make sure sources have their render flags cleared if no channels are using them.
**/
void SteamBinauralEffect::
apply_source_render_flags(SteamAudioChannel& channel) {

}

/**
* Spatializes a sound.
**/
void SteamBinauralEffect::
apply_effect(SteamAudioChannel& channel) {
  nassertv(channel._pros == _pros);

  ReMutexHolder holder(_lock);

  IPLAudioBuffer outBuffer = IPLAudioBuffer{};
  iplAudioBufferAllocate(SteamAudioProcessor::_steamContext, 2, _pros->_frame_size, &outBuffer);

  /**
  * TODO::IPLBinauralEffect supports using a stereo input, but something's going strange and the results are ending up extrememly quiet.
  * Therefore, We're getting this to work by first downmixing the channel's input audio.
  * This does mean that some information is lost, so if anyone can get this working properly without the downmix, it's a welcome change.
  * */
  IPLAudioBuffer downMixed = IPLAudioBuffer{};
  iplAudioBufferAllocate(SteamAudioProcessor::_steamContext, 1, _pros->_frame_size, &downMixed);
  memset(downMixed.data[0], 0.0f, downMixed.numSamples * sizeof(IPLfloat32));

  iplAudioBufferDownmix(SteamAudioProcessor::_steamContext, &(channel._buffer), &downMixed);

  nassertv(outBuffer.numSamples == channel._buffer.numSamples);
  nassertv(outBuffer.numChannels == 2);

  SteamAudioProcessor::source_properties* source = nullptr;
  //Retrieve a pointer to the source
  if (_pros->has_source(channel._source)) {
    source = _pros->_sources[channel._source].get();
  }
  else {
    return;//there is literally no point if we don't have a source
  }

  //Set binaural parameters
  IPLBinauralEffectParams params{};

  if (_directionCalculation) {
    params.direction = iplCalculateRelativeDirection(SteamAudioProcessor::_steamContext, source->sourcePos, _pros->_listener.sourcePos, _pros->_listener.sourceCoord.ahead, _pros->_listener.sourceCoord.up);
    //Todo::Set _direction from the calculated output
  }
  else {
    params.direction = IPLVector3{ _direction.get_x(), _direction.get_z(), -_direction.get_y() };//Steam Audio uses a different coordinate system
  }

  params.hrtf = _hrtf;
  params.interpolation = IPL_HRTFINTERPOLATION_NEAREST;

  params.spatialBlend = _spatial_blend;

  params.peakDelays = nullptr;

  iplBinauralEffectApply(_effect, &params, &downMixed, &outBuffer);

  for (unsigned int i = 0; i < _pros->_frame_size; i++) {
    //delete *b1->buffer.data[i];
    channel._buffer.data[0][i] = outBuffer.data[0][i];
    channel._buffer.data[1][i] = outBuffer.data[1][i];
  }

  iplAudioBufferFree(SteamAudioProcessor::_steamContext, &outBuffer);
  iplAudioBufferFree(SteamAudioProcessor::_steamContext, &downMixed);
}
