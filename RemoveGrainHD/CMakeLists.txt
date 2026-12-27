set(PluginName "RemoveGrainHD")

if(NOT WIN32)
  string(TOLOWER "${PluginName}" PluginName)
endif()

include("Files.cmake")

add_library(${PluginName} SHARED ${RemoveGrainHD_Sources})

set_target_properties(${PluginName} PROPERTIES "OUTPUT_NAME" "${PluginName}")
if(MINGW)
  set_target_properties(${PluginName} PROPERTIES PREFIX "")
  set_target_properties(${PluginName} PROPERTIES IMPORT_PREFIX "")
endif()

# version resource
if(WIN32)
  enable_language(RC)
  target_sources(${PluginName} PRIVATE "RemoveGrainHD.rc")
endif()

target_include_directories(${PluginName} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# dedicated include dir for avisynth.h
target_include_directories(${PluginName} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)

install(TARGETS ${PluginName}
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}/avisynth")
