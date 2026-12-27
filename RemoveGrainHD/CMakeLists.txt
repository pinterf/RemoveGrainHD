set(PluginName "RemoveGrainHD")

if(NOT WIN32)
  string(TOLOWER "${PluginName}" PluginName)
endif()

include("Files.cmake")

# Each instruction set has its own files
if(ENABLE_INTEL_SIMD)
  set_source_files_properties("rghd_kernels_avx2.cpp" PROPERTIES COMPILE_OPTIONS "-mavx2")
endif()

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

# Core test program: the cores without the AviSynth front end (no avisynth.h include directory)
if(RGHD_BUILD_TESTS)
  add_executable(rghd_core_test "${CMAKE_CURRENT_SOURCE_DIR}/../tests/core_test.cpp"
    "rghd_core.cpp" "rghd_simd.cpp" "rghd_network.cpp" "rghd_kernels_sse2.cpp" "rghd_kernels_avx2.cpp"
    "rghd_kernels_neon.cpp")
  target_include_directories(rghd_core_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
endif()

install(TARGETS ${PluginName}
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}/avisynth")
