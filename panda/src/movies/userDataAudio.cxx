/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file userDataAudio.cxx
 * @author jyelon
 * @date 2007-07-02
 */

#include "userDataAudio.h"
#include "userDataAudioCursor.h"

TypeHandle UserDataAudio::_type_handle;

/**
 * This constructor returns a UserDataAudio --- a means to supply raw audio
 * samples manually.
 */
UserDataAudio::
UserDataAudio(int rate, int channels, bool remove_after_read) :
  MovieAudio("User Data Audio"),
  _desired_rate(rate),
  _desired_channels(channels),
  _aborted(false),
  _remove_after_read(remove_after_read)
{
}

/**
 *
 */
UserDataAudio::
~UserDataAudio() {
}

/**
 * Open this audio, returning a UserDataAudioCursor.  A UserDataAudio can only
 * be opened by one consumer at a time, unless remove_after_read is false.
 */
PT(MovieAudioCursor) UserDataAudio::
open() {
  if (_remove_after_read && _exclusive_cursor.test_and_set(std::memory_order_acquire)) {
    nassert_raise("A UserDataAudio with remove_after_read can only be opened by one consumer at a time.");
    return nullptr;
  }
  return new UserDataAudioCursor(this);
}

/**
 * Read audio samples from the stream.  N is the number of samples you wish to
 * read.  Your buffer must be equal in size to N * channels.  Multiple-channel
 * audio will be interleaved.
 */
int UserDataAudio::
read_samples(int n, int16_t *data) {
  if (n <= 0) {
    return 0;
  }

  LightMutexHolder holder(_lock);
  int ready = (_data.size() / _desired_channels);
  int desired = n * _desired_channels;
  if (n > ready) {
    n = ready;
  }
  int avail = n * _desired_channels;
  int16_t *end = std::copy(_data.begin(), _data.begin() + avail, data);
  std::fill(end, data + desired, 0);
  _data.erase(_data.begin(), _data.begin() + avail);
  return n;
}

/**
 * Appends audio samples to the buffer.
 */
void UserDataAudio::
append(int16_t *data, int n) {
  nassertv_always(n >= 0);
  size_t num_words = (size_t)n * _desired_channels;

  LightMutexHolder holder(_lock);
  nassertv(!_aborted);

  _data.insert(_data.end(), data, data + num_words);
}

/**
 * Appends audio samples to the buffer from a datagram.  This is intended to
 * make it easy to send streaming raw audio over a network.
 */
void UserDataAudio::
append(DatagramIterator *src, int n) {
  nassertv_always(n >= 0);
  size_t maxlen = src->get_remaining_size() / (2 * _desired_channels);
  if ((size_t)n > maxlen) {
    n = (int)maxlen;
  }
  size_t num_words = (size_t)n * _desired_channels;

  LightMutexHolder holder(_lock);
  nassertv(!_aborted);

  size_t offset = _data.size();
  _data.resize(offset + num_words);

  for (size_t i = 0; i < num_words; ++i) {
    _data[offset + i] = src->get_int16();
  }
}

/**
 * Appends audio samples to the buffer from a string.  The samples must be
 * stored little-endian in the string.  This is not particularly efficient,
 * but it may be convenient to deal with samples in python.
 */
void UserDataAudio::
append(const vector_uchar &str) {
  size_t samples = str.size() / (2 * _desired_channels);
  size_t num_words = samples * _desired_channels;

  LightMutexHolder holder(_lock);
  nassertv(!_aborted);

  size_t offset = _data.size();
  _data.resize(offset + num_words);

  for (size_t i = 0; i < num_words; ++i) {
    int c1 = ((unsigned char)str[i*2+0]);
    int c2 = ((unsigned char)str[i*2+1]);
    int16_t n = (c1 | (c2 << 8));
    _data[offset + i] = n;
  }
}

/**
 * Promises not to append any more samples, ie, this marks the end of the
 * audio stream.
 */
void UserDataAudio::
done() {
  LightMutexHolder holder(_lock);
  _aborted = true;
}
