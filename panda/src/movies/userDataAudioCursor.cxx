/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file userDataAudioCursor.cxx
 * @author jyelon
 * @date 2007-07-02
 */

#include "userDataAudioCursor.h"

TypeHandle UserDataAudioCursor::_type_handle;

/**
 *
 */
UserDataAudioCursor::
UserDataAudioCursor(UserDataAudio *src) :
  MovieAudioCursor(src)
{
  _audio_rate = src->_desired_rate;
  _audio_channels = src->_desired_channels;
  _can_seek = !src->_remove_after_read;
  _can_seek_fast = !src->_remove_after_read;
  _aborted = false;
  if(!src->_remove_after_read) {
    LightMutexHolder holder(src->_lock);
    assert(src->_aborted && "UserData was not closed before by a done() call");
    _length = static_cast<double>(src->_data.size() / _audio_channels) / _audio_rate;
  }
}

/**
 *
 */
UserDataAudioCursor::
~UserDataAudioCursor() {
  UserDataAudio *source = (UserDataAudio*)(MovieAudio*)_source;
  if (source->_remove_after_read) {
    source->_exclusive_cursor.clear(std::memory_order_release);
  }
}

/**
 * Read audio samples from the stream.  N is the number of samples you wish to
 * read.  Your buffer must be equal in size to N * channels.  Multiple-channel
 * audio will be interleaved.
 */
int UserDataAudioCursor::
read_samples(int n, int16_t *data) {
  if (n <= 0) {
    return 0;
  }

  UserDataAudio *source = (UserDataAudio*)(MovieAudio*)_source;

  if (source->_remove_after_read) {
    n = source->read_samples(n, data);
  }
  else {
    LightMutexHolder holder(source->_lock);
    int offset = _samples_read * _audio_channels;
    int avail = source->_data.size() - offset;
    int desired = n * _audio_channels;
    if (avail > desired) avail = desired;

    int16_t *end = std::copy(source->_data.begin() + offset,
                             source->_data.begin() + offset + avail, data);
    std::fill(end, data + desired, 0);

    n = avail / _audio_channels;
  }

  _samples_read += n;
  return n;
}

/**
 * Set the offset if possible.
 */
void UserDataAudioCursor::
seek(double t) {
  if (_can_seek) {
    // _samples_read is an absolute position here, so _last_seek stays 0.
    t = std::min(std::max(t, 0.0), _length);
    _samples_read = (int64_t)(t * _audio_rate + 0.5);
    _last_seek = 0.0;
  } else {
    _samples_read = 0;
    _last_seek = t;
  }
}

/**
 * Returns the number of audio samples ready to be read.
 */
int UserDataAudioCursor::
ready() const {
  UserDataAudio *source = (UserDataAudio*)(MovieAudio*)_source;

  LightMutexHolder holder(source->_lock);
  ((UserDataAudioCursor*)this)->_aborted = source->_aborted;

  size_t num_samples = source->_data.size() / (size_t)_audio_channels;
  if (source->_remove_after_read) {
    return (int)num_samples;
  } else {
    return (int)num_samples - _samples_read;
  }
}
