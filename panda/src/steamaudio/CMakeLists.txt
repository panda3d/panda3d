if(HAVE_STEAMAUDIO)
  set(P3STEAMAUDIO_HEADERS
    config_steamaudio.h
    steamAudioProcessor.h
    steamAudioEffect.h
    steamDirectEffect.h
    steamBinauralEffect.h
    steamReflectionEffect.h
    steamAudioSceneNode.h
    steamAudioChannel.h
  )

  set(P3STEAMAUDIO_SOURCES
    config_steamaudio.cxx steamAudioProcessor.cxx steamAudioEffect.cxx steamDirectEffect.cxx steamBinauralEffect.cxx steamReflectionEffect.cxx steamAudioSceneNode.cxx steamAudioChannel.cxx
  )


  composite_sources(p3steam_audio P3STEAMAUDIO_SOURCES)
  add_library(p3steam_audio ${MODULE_TYPE} ${P3STEAMAUDIO_HEADERS} ${P3STEAMAUDIO_SOURCES})
  set_target_properties(p3steam_audio PROPERTIES DEFINE_SYMBOL BUILDING_STEAM_AUDIO)
  target_link_libraries(p3steam_audio panda)

  target_link_libraries(p3steam_audio "PKG::SteamAudio")

  install(TARGETS p3steam_audio
    EXPORT SteamAudio COMPONENT SteamAudio
    DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/panda3d
    ARCHIVE COMPONENT SteamAudioDevel)
  install(FILES ${P3STEAMAUDIO_HEADERS} COMPONENT SteamAudioDevel DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/panda3d)

  export_targets(SteamAudio NAMESPACE "Panda3D::SteamAudio::" COMPONENT SteamAudioDevel)
endif()
