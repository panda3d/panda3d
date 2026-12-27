/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file steamAudioEffect.cxx
 * @author Jackson Sutherland
 */

#include "pandabase.h"
#include "reMutexHolder.h"

#include "steamAudioEffect.h"

#include <phonon.h>

#include <string>

TypeHandle SteamAudioEffect::_type_handle;

//vars


//functions

/**
*
**/
SteamAudioEffect::
SteamAudioEffect(SteamAudioProcessor* pros) :
  _isActive(true),
  _lock("SteamAudioEffect::_lock")
{
  _pros = pros;
}

/**
*
**/
SteamAudioEffect::
~SteamAudioEffect() {

}

/**
* If we're not active, we just skip this effect.
**/
void SteamAudioEffect::
set_active(bool val) {
  ReMutexHolder holder(_lock);
  _isActive = val;
}

/**
*Retrieves the _is_active flag.
**/
bool SteamAudioEffect::
get_active() {
  return _isActive;
}

/**
* Call this to configure a source within this instance's SteamAudioSimulator to simulate the values we need.
* You should make sure to clear/update a sources inputs whenever an effect is changed or removed.
* likewise, make sure sources have their render flags cleared if no channels are using them.
**/
void SteamAudioEffect::
apply_source_render_flags(SteamAudioChannel& channel) {

}

/**
* Does Nothing in this base class.
*
* Many steam audio effects produce sound that needs to extend beyond the input samples.
* For instance, a binaural effect will need additional time to produce inpulse-response samples to model how sounds bounce off the ear.
* Or reflections need aditional time for delayed reverb to play.
* Therefore, each effect can contain additional tail samples that still need to play, even if input has stopped.
* This function and get_tail(channel) will return true if there are tail samples remaining.
**/
bool SteamAudioEffect::
apply_effect(SteamAudioChannel& channel) {
  return true;
}

/**
* Does Nothing in this base class.
*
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
bool SteamAudioEffect::
get_tail(SteamAudioChannel& channel) {
  return true;
}
