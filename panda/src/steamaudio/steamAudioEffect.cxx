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
* Does Nothing.
**/
void SteamAudioEffect::
apply_effect(SteamAudioChannel& channel) {

}
