set(PluginName "RemoveGrainHD")

if(NOT WIN32)
  string(TOLOWER "${PluginName}" PluginName)
endif()

include("Files.cmake")

# AVX-512 as in AviSynth+: INTEL_INTRINSICS_AVX512 only for x64 builds with a compiler supporting it (GCC, Clang 9.0 or newer).
# Otherwise the *_avx512.cpp, *_avx512b.cpp files are left out; their dispatch is guarded by INTEL_INTRINSICS_AVX512.
set(DEFINE_AVX512 FALSE)
if(ENABLE_INTEL_SIMD AND CMAKE_SIZEOF_VOID_P EQUAL 8)
  if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 9.0)
    set(DEFINE_AVX512 TRUE)
  else()
    message(STATUS "Disabling AVX-512: ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} is too old (requires 9.0+).")
  endif()
endif()
if(NOT DEFINE_AVX512)
  list(FILTER RemoveGrainHD_Sources EXCLUDE REGEX ".*_avx512b?\\.(cpp|hpp|h)$")
endif()

# Each instruction set has its own files
if(ENABLE_INTEL_SIMD)
  file(GLOB SRCS_AVX2 "*_avx2.cpp")
  set_source_files_properties(${SRCS_AVX2} PROPERTIES COMPILE_FLAGS " -mavx2 -mfma ")
  # *_avx512b.cpp = "BASE" (F, CD, BW, DQ, VL; dispatched on CPUF_AVX512_BASE).
  # *_avx512.cpp would be "FAST" (dispatched on CPUF_AVX512_FAST), there is none yet
  file(GLOB SRCS_AVX512B "*_avx512b.cpp")
  set_source_files_properties(${SRCS_AVX512B} PROPERTIES COMPILE_FLAGS " -mfma -mbmi2 -mavx512f -mavx512cd -mavx512bw -mavx512dq -mavx512vl ")
endif()

add_library(${PluginName} SHARED ${RemoveGrainHD_Sources})
if(DEFINE_AVX512)
  target_compile_definitions(${PluginName} PRIVATE INTEL_INTRINSICS_AVX512)
endif()

set_target_properties(${PluginName} PROPERTIES "OUTPUT_NAME" "${PluginName}")
if(MINGW)
  set_target_properties(${PluginName} PROPERTIES PREFIX "")
  set_target_properties(${PluginName} PROPERTIES IMPORT_PREFIX "")
endif()

# Export the plugin entry points only, as on Windows. Without it Linux could also share the static data of
# avisynth_c_loader.hpp between plugins which use the loader. A few weak std:: template functions remain visible, harmless
set_target_properties(${PluginName} PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

# version resource
if(WIN32)
  enable_language(RC)
  target_sources(${PluginName} PRIVATE "RemoveGrainHD.rc")
endif()

target_include_directories(${PluginName} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# dedicated include dir for avisynth_c.h, VapourSynth4.h
target_include_directories(${PluginName} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
# avisynth_c_loader.hpp: dlopen. Neither AviSynth nor VapourSynth is linked
target_link_libraries(${PluginName} PRIVATE ${CMAKE_DL_LIBS})

# Core test program: the cores without the AviSynth front end (no avisynth.h include directory)
if(RGHD_BUILD_TESTS)
  add_executable(rghd_core_test "${CMAKE_CURRENT_SOURCE_DIR}/../tests/core_test.cpp"
    "rghd_core.cpp" "rghd_simd.cpp" "rghd_network.cpp" "rghd_kernels_sse2.cpp" "rghd_kernels_avx2.cpp"
    "rghd_kernels_neon.cpp")
  target_include_directories(rghd_core_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  if(DEFINE_AVX512)
    target_sources(rghd_core_test PRIVATE "rghd_kernels_avx512b.cpp")
    target_compile_definitions(rghd_core_test PRIVATE INTEL_INTRINSICS_AVX512)
  endif()
endif()

install(TARGETS ${PluginName}
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}/avisynth")
