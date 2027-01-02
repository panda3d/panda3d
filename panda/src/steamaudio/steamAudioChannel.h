/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file steamAudioChannel.h
 * @author Jackson Sutherland
 */

#ifndef STEAMAUDIOCHANNEL_H
#define STEAMAUDIOCHANNEL_H

#include "pandabase.h"
#include "typedObject.h"

#include "reMutex.h"

#include <phonon.h>

#include "steamAudioProcessor.h"

class SteamAudioEffect;
class SteamDirectEffect;
class SteamBinauralEffect;
class SteamReflectionEffect;

class EXPCL_STEAM_AUDIO SteamAudioChannel : public TypedReferenceCount {

  friend class SteamAudioProcessor;

  friend class SteamAudioEffect;
  friend class SteamDirectEffect;
  friend class SteamBinauralEffect;
  friend class SteamReflectionEffect;
PUBLISHED:
  SteamAudioChannel(SteamAudioProcessor* pros, std::string source = "");
  ~SteamAudioChannel();
  SteamAudioChannel(const SteamAudioChannel& copy);

  void clear_buffer();

  void buffer_audio(MovieAudioCursor& cursor, bool autoClear = true, int silenceOffset = 0);
  bool mix_channel(SteamAudioChannel& source);

  //Tools to avoid popping when a sound is removed
  void fade_out(MovieAudioCursor& cursor, int fadeOut_duration = 512);

  void read_into_UserDataAudio(UserDataAudio& uda);
  vector_uchar get_output();

protected:
  IPLAudioBuffer _buffer;

  ReMutex _lock;

  PT(SteamAudioProcessor) _pros;
  std::string _source;

public:
  static TypeHandle get_class_type() {
    return _type_handle;
  }
  static void init_type() {
    TypedObject::init_type();
    register_type(_type_handle, "SteamAudioChannel", TypedReferenceCount::get_class_type());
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
