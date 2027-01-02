/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file userDataAudio.I
 * @author jyelon
 * @date 2007-07-02
 */

/**
 * Returns the sample rate passed in the constructor.
 */
INLINE int UserDataAudio::
get_sample_rate() const {
  return _desired_rate;
}

/**
 * Returns the channel count passed in the constructor.
 */
INLINE int UserDataAudio::
get_num_channels() const {
  return _desired_channels;
}

/**
 * Returns the number of samples queued in the UserDataAudio.  In the case of
 * remove_after_read=true, this can be used to determine how many samples have
 * been read by the audio back-end, though it won't tell you how many have been
 * played (they may still be buffered on the back-end).  Otherwise, it is the
 * entire length of the clip.
 * The number returned is per-channel; multiply this by the channel count to
 * get the total number of values in the buffer.
 */
INLINE size_t UserDataAudio::
get_num_samples() const {
  LightMutexHolder holder(_lock);
  return _data.size() / _desired_channels;
}
