/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file steamAudioChannel.cxx
 * @author Jackson Sutherland
 */

#include "pandabase.h"
#include "reMutexHolder.h"

#include "steamAudioChannel.h"

#include "steamAudioProcessor.h"

#include <phonon.h>

#include <vector>
#include <cmath>

TypeHandle SteamAudioChannel::_type_handle;

//vars


//functions

/**
* Constructs a SteamAudioChannel.
*
* A channel needs to be associated with a particular processor, as it needs to
* keep an identical frame size and sample rate with any effects that need to be applied to it.
*
* source is a string that represents a name of a source. If no source with that name is found within the processor,
* This audio is assumed to be global.
**/
SteamAudioChannel::
SteamAudioChannel(SteamAudioProcessor* pros, std::string source) :
  _lock("SteamAudioChannel::_lock")
{
  _pros = pros;
  _source = source;

  _buffer = IPLAudioBuffer{};

  iplAudioBufferAllocate(SteamAudioProcessor::_steamContext, 2, _pros->_frame_size, &_buffer);//We always use a stereo buffer for channels.
  //Enough effects expect stereo output that it is a logical defualt.
  //Some effects expect a mono input, but we can use steam audio's downmixing functions to work with those.

  clear_buffer();//Since all buffered audio is mixed into this, we need to clear out junk data
}

/**
*
**/
SteamAudioChannel::
~SteamAudioChannel() {
  iplAudioBufferFree(SteamAudioProcessor::_steamContext, &_buffer);
}

/**
* Creates a copy of an existing buffer.
* Note that it is more efficient and customizable to
* call mix_channel() after clear_buffer()
* if you need a channel with a copy of the internal buffer.
**/
SteamAudioChannel::
SteamAudioChannel(const SteamAudioChannel& copy) :
SteamAudioChannel(copy._pros.p(), copy._source)
{
  for (unsigned int i = 0; i < _pros->_frame_size; i++) {
    //delete *b1->buffer.data[i];
    _buffer.data[0][i] = copy._buffer.data[0][i];
    _buffer.data[1][i] = copy._buffer.data[1][i];
  }
}

/**
*
**/
void SteamAudioChannel::
clear_buffer() {
  for (auto i = 0; i < _buffer.numChannels; i++) {
    memset(_buffer.data[i], 0.0f, _buffer.numSamples * sizeof(IPLfloat32));
  }
}

/**
* Load samples from a MovieAudioCursor equivalent to the processor's frame size.
*
* If the cursor has a different sample rate, then this function will automatically resample the audio.
*
* This function only supports mono or stereo audio. If you have more than two channels, it does nothing and returns.
*
* autoClear can be omitted, and defualts to true. If it is true, then clear_buffer() is called before buffering in the new audio.
* This exists as a safeguard to prevent melting your ear off, should you forget to call clear_buffer yourself.
* 
* If silenceOffset is provided, then that many samples of silence is added before audio is taken in.
* This is in the sample rate of the processor.
**/
void SteamAudioChannel::
buffer_audio(MovieAudioCursor& cursor, bool autoClear, int silenceOffset) {
  ReMutexHolder holder(_lock);

  if (autoClear) {
    clear_buffer();
  }

  int numChannels = cursor.audio_channels();
  int cursorRate = cursor.audio_rate();

  if (numChannels > 2) return;

  int numInptSamples;//How many samples we need to read
  if (_pros->_sample_rate == cursorRate) {
    numInptSamples = _pros->_frame_size - silenceOffset;
  }
  else {
    numInptSamples = ceil(((_pros->_frame_size - silenceOffset) * cursorRate) / _pros->_sample_rate) + 1;
  }
  int16_t rawSamples[4096];//use a (seemingly) arbitrary size taken from MovieAudioCursor::read_samples(int n)
  cursor.read_samples(numInptSamples, rawSamples);

  float resampleRatio = static_cast<float>(_pros->_sample_rate) / cursorRate;

  float channel1[4096];//Seperate the samples now,
  float channel2[4096];//as steam audio uses seperate arrays anyways.

  float sixteenToThirtyTwoScale = 1.0f / 32768.0f;
  if (numChannels == 1) {//Only one channel, copy data over
    for (int i = 0; i < numInptSamples; ++i) {
      float floatSample = static_cast<float>(rawSamples[i]) * sixteenToThirtyTwoScale;
      channel1[i] = floatSample;
      channel2[i] = floatSample;
    }
  }
  else {//samples are interleaved, deinterleaving
    for (int i = 0; i < numInptSamples; i++) {
      channel1[i] = static_cast<float>(rawSamples[i * 2]) * sixteenToThirtyTwoScale;
      channel2[i] = static_cast<float>(rawSamples[(i * 2) + 1]) * sixteenToThirtyTwoScale;
    }
  }

  if (resampleRatio != 1) {//source rate is different than our rate
    for (int i = 0; i < numInptSamples; i++) {
      float j = static_cast<float>(i) / resampleRatio;//The actual index representing the timepoint we're attempting to get a sample for
      int j0 = floor(j);
      int j1 = j0 + 1;
      float offset = j - j0;
      assert((j0 < numInptSamples));

      if (j1 > numInptSamples) { j1 = numInptSamples; }

      channel1[i] = ((1 - offset) * channel1[j0]) + (offset * channel1[j1]);
      channel2[i] = ((1 - offset) * channel2[j0]) + (offset * channel2[j1]);
    }
  }

  IPLAudioBuffer tempBuffer{};


  //newBuffer->buffer = IPLAudioBuffer{};
  iplAudioBufferAllocate(SteamAudioProcessor::_steamContext, 2, _pros->_frame_size, &tempBuffer);

  for (unsigned int i = 0; i < _pros->_frame_size; i++) {//Copy data into the buffer.
    //Since this loop only goes up to _frame_size,
    //We don't copy more samples than we need even if we read extra samples for resampling.

    if ((int)i < silenceOffset) {
      tempBuffer.data[0][i] = 0.0f;

      tempBuffer.data[1][i] = 0.0f;
      continue;
    }
    tempBuffer.data[0][i] = channel1[i - silenceOffset];

    tempBuffer.data[1][i] = channel2[i - silenceOffset];
  }

  iplAudioBufferMix(SteamAudioProcessor::_steamContext, &tempBuffer, &_buffer);

  iplAudioBufferFree(SteamAudioProcessor::_steamContext, &tempBuffer);
}

/**
* Use this function to mix another channel into this one.
* 
**/
bool SteamAudioChannel::
mix_channel(SteamAudioChannel& source) {
  if (source._pros != _pros) {
    return false;
  }

  iplAudioBufferMix(SteamAudioProcessor::_steamContext, &(source._buffer), &_buffer);

  return true;
}

/**
* This function behaves very much like buffer_audio, but with one big distinction.
* Instead of having a "silence offset", this function allows you to fade out audio buffered in over a number of frames.
*
* This is intended to be used when abruptly removing a sound from a channel,
* so as to prevent clicks and pops.
*
* The default fade out duration is equal to 512 samples, the default frame size.
**/
void SteamAudioChannel::
fade_out(MovieAudioCursor& cursor, int fadeOut_duration) {
  ReMutexHolder holder(_lock);

  int numChannels = cursor.audio_channels();
  int cursorRate = cursor.audio_rate();

  if (numChannels > 2) return;

  int numInptSamples;//How many samples we need to read
  if (_pros->_sample_rate == cursorRate) {
    numInptSamples = _pros->_frame_size;
  }
  else {
    numInptSamples = ceil(((_pros->_frame_size) * cursorRate) / _pros->_sample_rate) + 1;
  }
  int16_t rawSamples[4096];//use a (seemingly) arbitrary size taken from MovieAudioCursor::read_samples(int n)
  cursor.read_samples(numInptSamples, rawSamples);

  float resampleRatio = static_cast<float>(_pros->_sample_rate) / cursorRate;

  float channel1[4096];//Seperate the samples now,
  float channel2[4096];//as steam audio uses seperate arrays anyways.

  float sixteenToThirtyTwoScale = 1.0f / 32768.0f;
  if (numChannels == 1) {//Only one channel, copy data over
    for (int i = 0; i < numInptSamples; ++i) {
      float floatSample = static_cast<float>(rawSamples[i]) * sixteenToThirtyTwoScale;
      channel1[i] = floatSample;
      channel2[i] = floatSample;
    }
  }
  else {//samples are interleaved, deinterleaving
    for (int i = 0; i < numInptSamples; i++) {
      channel1[i] = static_cast<float>(rawSamples[i * 2]) * sixteenToThirtyTwoScale;
      channel2[i] = static_cast<float>(rawSamples[(i * 2) + 1]) * sixteenToThirtyTwoScale;
    }
  }

  if (resampleRatio != 1) {//source rate is different than our rate
    for (int i = 0; i < numInptSamples; i++) {
      float j = static_cast<float>(i) / resampleRatio;//The actual index representing the timepoint we're attempting to get a sample for
      int j0 = floor(j);
      int j1 = j0 + 1;
      float offset = j - j0;
      assert((j0 < numInptSamples));

      if (j1 > numInptSamples) { j1 = numInptSamples; }

      channel1[i] = ((1 - offset) * channel1[j0]) + (offset * channel1[j1]);
      channel2[i] = ((1 - offset) * channel2[j0]) + (offset * channel2[j1]);
    }
  }

  IPLAudioBuffer tempBuffer{};


  //newBuffer->buffer = IPLAudioBuffer{};
  iplAudioBufferAllocate(SteamAudioProcessor::_steamContext, 2, _pros->_frame_size, &tempBuffer);

  for (unsigned int i = 0; i < _pros->_frame_size; i++) {//Copy data into the buffer.
    //Since this loop only goes up to _frame_size,
    //We don't copy more samples than we need even if we read extra samples for resampling.

    tempBuffer.data[0][i] = channel1[i] * (1-(i/fadeOut_duration));

    tempBuffer.data[1][i] = channel2[i] * (1 - (i / fadeOut_duration));
  }

  iplAudioBufferMix(SteamAudioProcessor::_steamContext, &tempBuffer, &_buffer);

  iplAudioBufferFree(SteamAudioProcessor::_steamContext, &tempBuffer);
}

/**
* Reads the content of this channel's buffer into a UserDataAudio. Frome here, the audio can be handled as a standard MovieAudio.
* This is probably the easiest way to handle the output data.
*
* Note that output audio is always stereo, regardless of what audio you input.
*
* When using a UserDataAudio, be concious of if you have it configured for remove_after_read. Since this is likely to be implemented as a stream,
* the size of your UserDataAudio's internal buffer could get quite large.
* As the output data does not change after calling this function, consider feeding it into additional UserDataAudio instances if you need to send audio to multiple things.
* Alternatively, see get_output() function.
* (e.g. in a game where players communicate through walkie talkies, you can read this class's output into an additioal UserDataAudio, and in turn read that data into a datagram.
* Thus, whenever a player talks, you can hear monsters chasing them through the walkie talkie as well!)
**/
void SteamAudioChannel::
read_into_UserDataAudio(UserDataAudio& uda) {
  float output32[4096];//Make an array with the arbitrary size we used in buffer_audio
  iplAudioBufferInterleave(SteamAudioProcessor::_steamContext, &_buffer, output32);

  int16_t output16[4096];
  for (unsigned int i = 0; i < _pros->_frame_size * 2; ++i) {
    float sample = std::max(-1.0f, std::min(1.0f, output32[i]));

    int16_t convertedSample = static_cast<int16_t>(std::round(sample * 32767.0f));//I guess 32767 is better when going from float to int??
    output16[i] = convertedSample;
  }

  uda.append(output16, _pros->_frame_size);
}

/**
* Returns the output of the last rendered frame as a string.
* This may be useful if you want to perform some other operation of the audio
**/
vector_uchar SteamAudioChannel::
get_output() {
  float output32[4096];//Make an array with the arbitrary size we used in buffer_audio
  iplAudioBufferInterleave(SteamAudioProcessor::_steamContext, &_buffer, output32);

  int16_t output16[4096];
  for (unsigned int i = 0; i < _pros->_frame_size * 2; ++i) {
    float sample = std::max(-1.0f, std::min(1.0f, output32[i]));

    int16_t convertedSample = static_cast<int16_t>(std::round(sample * 32767.0f));//I guess 32767 is better when going from float to int??
    output16[i] = convertedSample;
  }

  vector_uchar result;

  for (unsigned int i = 0; i < _pros->_frame_size * 2; i++) {
    int16_t word = output16[i];
    result.push_back((uint8_t)(word & 255u));
    result.push_back((uint8_t)((word >> 8) & 255u));
  }

  return result;
}
