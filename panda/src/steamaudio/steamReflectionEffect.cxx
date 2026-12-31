/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file steamReflectionEffect.cxx
 * @author Jackson Sutherland
 */

#include "pandabase.h"
#include "reMutexHolder.h"

#include "pnotify.h"

#include "config_steamaudio.h"
#include "steamReflectionEffect.h"
#include "steamAudioProcessor.h"

#include <phonon.h>
#include <string>
#include <cmath>

TypeHandle SteamReflectionEffect::_type_handle;

//vars


//functions

/**
* Note that this class needs additional information while initializing. This is because one step of the process of spatializing audio is quite costly,
* so we do it here during construction rather than freeze the audio processing thread.
* To use this effect properly, ensure that you are passing the same frame_rate and sample_rate that you use for your processor.
* Creating the HRTF this effect uses internally is very time-expensive, so it's reccomended that you avoid creating instances of this on the fly.
* TODO:: it might be valuable to provide a system for caching different hrtfs on the fly.
**/
SteamReflectionEffect::
SteamReflectionEffect(SteamAudioProcessor* pros) :
  SteamAudioEffect(pros)
{
  _reverbScale[0] = 1.0f;
  _reverbScale[1] = 1.0f;
  _reverbScale[2] = 1.0f;

  _hybridTransitionTime = 0.8f;

  _hybridOverlap = 0.25f;

  //Construct the binaural effect
  IPLReflectionEffectSettings effectSettings{};
  effectSettings.type = IPL_REFLECTIONEFFECTTYPE_HYBRID;//This is currently what we use in SteamAudioProcessor.
  //TODO::when/if the reflection type becomes configurable, we should ensure that reflection effects always match the algorithm of their processor

  effectSettings.irSize = ceil(2.0f * static_cast<float>(_pros->_sample_rate)); // 2.0f (IR duration) * sampling rate
  //TODO::test if steam audio caps the IR duration or refuses to run. This is nessicary to enable deeper customization of simulation parameters.

  effectSettings.numChannels = 4; //Reflections are rendered using Ambisonics

  _effect = nullptr;
  IPLerror effectCreated = iplReflectionEffectCreate(SteamAudioProcessor::_steamContext, &(_pros->_audio_settings), &effectSettings, &_effect);

  if (effectCreated != IPL_STATUS_SUCCESS) {
    steamaudio_cat.error() << "Reflection effect was not created successfuly!" << std::endl;
  }

  //Create the ambisonics binaural effect
  IPLAmbisonicsBinauralEffectSettings abeSettings{};
  abeSettings.hrtf = _pros->_hrtf;
  abeSettings.maxOrder = 1;

  _ambisonicsBinauralEffect = nullptr;
  IPLerror abeCreated = iplAmbisonicsBinauralEffectCreate(SteamAudioProcessor::_steamContext, &(_pros->_audio_settings), &abeSettings, &_ambisonicsBinauralEffect);

  if (abeCreated != IPL_STATUS_SUCCESS) {
    steamaudio_cat.error() << "ambisonics binaural effect was not created successfuly!" << std::endl;
  }
}

/**
*
**/
SteamReflectionEffect::
~SteamReflectionEffect() {//TODO:: implement
  iplReflectionEffectRelease(&_effect);
  iplAmbisonicsBinauralEffectRelease(&_ambisonicsBinauralEffect);
}

/**
* Call this to configure a source within this instance's SteamAudioSimulator to simulate the values we need.
* You should make sure to clear + update a sources inputs whenever an effect is changed or removed.
* likewise, make sure sources have their render flags cleared if no channels are using them.
**/
void SteamReflectionEffect::
apply_source_render_flags(SteamAudioChannel& channel) {
  ReMutexHolder holder(_lock);

  SteamAudioProcessor::source_properties* source = nullptr;
  //Retrieve a pointer to the source
  if (_pros->has_source(channel._source)) {
    source = _pros->_sources[channel._source].get();
  }
  else {
    source = &(_pros->_listener);
  }

  source->inputs.flags = IPLSimulationFlags(source->inputs.flags | IPL_SIMULATIONFLAGS_REFLECTIONS);

  source->inputs.reverbScale[0] = _reverbScale[0];
  source->inputs.reverbScale[1] = _reverbScale[1];
  source->inputs.reverbScale[2] = _reverbScale[2];

  source->inputs.hybridReverbTransitionTime = _hybridTransitionTime;

  source->inputs.hybridReverbOverlapPercent = _hybridOverlap;

  //TODO:: add our configurations to the source inputs
}

/**
* Renders reflections/reverb.
*
* Please note that the steam audio api expects mono audio to be passed into this effect.
* As such, all audio passing through this effect will be down-mixed, causing a loss of detail.
* This also can invalidate previous application of binaural effects, so consider that in your audio pipeline.
**/
bool SteamReflectionEffect::
apply_effect(SteamAudioChannel& channel) {
  nassertr(channel._pros == _pros, false);

  bool have_tail = false;

  ReMutexHolder holder(_lock);

  IPLAudioBuffer outBuffer = IPLAudioBuffer{};//TODO:: get proper order if ambisonics rendering becomes configurable.
  iplAudioBufferAllocate(SteamAudioProcessor::_steamContext, 4, _pros->_frame_size, &outBuffer);//Create a ambisonics buffer

  IPLAudioBuffer downMixed = IPLAudioBuffer{};
  iplAudioBufferAllocate(SteamAudioProcessor::_steamContext, 1, _pros->_frame_size, &downMixed);
  memset(downMixed.data[0], 0.0f, downMixed.numSamples * sizeof(IPLfloat32));

  iplAudioBufferDownmix(SteamAudioProcessor::_steamContext, &(channel._buffer), &downMixed);

  SteamAudioProcessor::source_properties* source = nullptr;
  //Retrieve a pointer to the source
  if (_pros->has_source(channel._source)) {
    source = _pros->_sources[channel._source].get();
  }
  else {
    source = &(_pros->_listener);
  }

  //Set parameters and apply effect
  IPLReflectionEffectParams params = source->outputs.reflections;

  params.numChannels = 4;
  params.irSize = ceil(2.0f * static_cast<float>(_pros->_sample_rate));

  IPLAudioEffectState tailState = iplReflectionEffectApply(_effect, &params, &downMixed, &outBuffer, nullptr);//TODO:: set mixer if we ever use other reflection models

  if (tailState == IPL_AUDIOEFFECTSTATE_TAILREMAINING) { have_tail = true; }

  //render the ambisonics buffer down to stereo
  IPLAmbisonicsBinauralEffectParams abeParams{};
  abeParams.hrtf = _pros->_hrtf;
  abeParams.order = 1;//TODO:: get proper order if this becomes configurable.

  IPLAudioBuffer renderedBuffer = IPLAudioBuffer{};//TODO:: get proper order if ambisonics rendering becomes configurable.
  iplAudioBufferAllocate(SteamAudioProcessor::_steamContext, 2, _pros->_frame_size, &renderedBuffer);//Create a ambisonics buffer

  tailState = iplAmbisonicsBinauralEffectApply(_ambisonicsBinauralEffect, &abeParams, &outBuffer, &renderedBuffer);

  if (tailState == IPL_AUDIOEFFECTSTATE_TAILREMAINING) { have_tail = true; }

  for (unsigned int i = 0; i < _pros->_frame_size; i++) {
    //delete *b1->buffer.data[i];
    channel._buffer.data[0][i] = renderedBuffer.data[0][i];
    channel._buffer.data[1][i] = renderedBuffer.data[1][i];
  }

  iplAudioBufferFree(SteamAudioProcessor::_steamContext, &outBuffer);
  iplAudioBufferFree(SteamAudioProcessor::_steamContext, &downMixed);
  iplAudioBufferFree(SteamAudioProcessor::_steamContext, &renderedBuffer);

  return have_tail;
}

/**
* This function is similar to apply_effect, but it ignores input audio and simply overwrites the channel's internal buffer
* with the remaining tail samples.
* Therefore, if a previous effect in the chain is still providing tail samples, it would likely be wise to extract that effect's tail
* and call apply_effect here before getting this effect's tail.
*
* Many steam audio effects produce sound that needs to extend beyond the input samples.
* For instance, a binaural effect will need additional time to produce inpulse-response samples to model how sounds bounce off the ear.
* Or reflections need aditional time for delayed reverb to play.
* Therefore, each effect can contain additional tail samples that still need to play, even if input has stopped.
* This function and apply_effect(channel) will return true if there are tail samples remaining.
**/
bool SteamReflectionEffect::
get_tail(SteamAudioChannel& channel) {
  if (iplReflectionEffectGetTailSize(_effect) > 0) {
    bool have_tail = false;

    IPLAudioBuffer outBuffer = IPLAudioBuffer{};//TODO:: get proper order if ambisonics rendering becomes configurable.
    iplAudioBufferAllocate(SteamAudioProcessor::_steamContext, 4, _pros->_frame_size, &outBuffer);//Create a ambisonics buffer

    IPLAudioEffectState tailState = iplReflectionEffectGetTail(_effect, &outBuffer, nullptr);//TODO:: set mixer if we ever use other reflection effect models

    if (tailState == IPL_AUDIOEFFECTSTATE_TAILREMAINING) { have_tail = true; }

    //render the ambisonics buffer down to stereo
    IPLAmbisonicsBinauralEffectParams abeParams{};
    abeParams.hrtf = _pros->_hrtf;
    abeParams.order = 1;//TODO:: get proper order if this becomes configurable.

    IPLAudioBuffer renderedBuffer = IPLAudioBuffer{};//TODO:: get proper order if ambisonics rendering becomes configurable.
    iplAudioBufferAllocate(SteamAudioProcessor::_steamContext, 2, _pros->_frame_size, &renderedBuffer);//Create a ambisonics buffer

    tailState = iplAmbisonicsBinauralEffectApply(_ambisonicsBinauralEffect, &abeParams, &outBuffer, &renderedBuffer);

    if (tailState == IPL_AUDIOEFFECTSTATE_TAILREMAINING) { have_tail = true; }

    for (unsigned int i = 0; i < _pros->_frame_size; i++) {
      //delete *b1->buffer.data[i];
      channel._buffer.data[0][i] = renderedBuffer.data[0][i];
      channel._buffer.data[1][i] = renderedBuffer.data[1][i];
    }

    iplAudioBufferFree(SteamAudioProcessor::_steamContext, &outBuffer);
    iplAudioBufferFree(SteamAudioProcessor::_steamContext, &renderedBuffer);

    return have_tail;
  }
  else if (iplAmbisonicsBinauralEffectGetTailSize(_ambisonicsBinauralEffect) > 0) {
    IPLAudioEffectState tailState = iplAmbisonicsBinauralEffectGetTail(_ambisonicsBinauralEffect, &(channel._buffer));

    if (tailState == IPL_AUDIOEFFECTSTATE_TAILREMAINING) { return true; }
    else { return false; }
  }
  return false;
}

/**
* This takes effect when calling apply_source_render_flags().
**/
void SteamReflectionEffect::
set_reverb_scale(float band0, float band1, float band2) {
  ReMutexHolder holder(_lock);
  _reverbScale[0] = band0;
  _reverbScale[1] = band1;
  _reverbScale[2] = band2;
}

/**
* Returns an iterable.
**/
PTA_float SteamReflectionEffect::
get_reverb_scale() {
  PTA_float pta;
  pta.reserve(3);
  pta.push_back(_reverbScale[0]);
  pta.push_back(_reverbScale[1]);
  pta.push_back(_reverbScale[2]);
  return pta;
}

/**
* This only applies for processors using the hybrid reflection model.
* (At the time of writing, this is the only implemented model.)
*
* The hybrid transition time controls how many seconds of convolution reverb are played before switching to parametric reverb.
* This takes effect when calling apply_source_render_flags().
**/
void SteamReflectionEffect::
set_hybrid_transition_time(float time) {
  _hybridTransitionTime = time;
}

/**
* 
**/
float SteamReflectionEffect::
get_hybrid_transition_time() {
  return _hybridTransitionTime;
}

/**
* This only applies for processors using the hybrid reflection model.
* (At the time of writing, this is the only implemented model.)
*
* This controls how much of <hybrid transition time> is blended with parametric reverb before fully switching over.
* This takes effect when calling apply_source_render_flags().
**/
void SteamReflectionEffect::
set_hybrid_overlap_percent(float percent) {
  _hybridOverlap = percent;
}

/**
*
**/
float SteamReflectionEffect::
get_hybrid_overlap_percent() {
  return _hybridOverlap;
}
