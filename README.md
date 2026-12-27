# RemoveGrainHD

A collection of  Avisynth denoising filters by Rainer Wittmann

Port of classic RemoveGrainHD 0.5 to Avisynth v2.6 interface (x86/x64)

Note: Previous v0.5 DLL version named RemoveGraindHDS.dll must be deleted to avoid collision

Avisynth wiki: http://avisynth.nl/index.php/RemoveGrainHD
Forum: https://forum.doom9.org/showthread.php?t=129539

Build instructions
==================
## Visual Studio 2026

Open `RemoveGrainHD.slnx`. Configurations, for Win32 and x64:

* `Release`: MSVC, v145 toolset
* `Rel_Clang`: LLVM (ClangCL), the component "C++ Clang tools for Windows" is needed

Output: `Build\<platform>\<configuration>\RemoveGrainHD.dll`

## Windows GCC or Clang

MinGW installed by MSYS2 (e.g. `C:\msys64\mingw64\bin` on the PATH), CMake and Ninja.
From the project root:

```
cmake -B build\mingw -S . -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build\mingw
```

For Clang add `-DCMAKE_CXX_COMPILER=clang++`. Output: `build\mingw\RemoveGrainHD\RemoveGrainHD.dll`

## Windows on ARM64

Cross-compiled on x64 with [llvm-mingw](https://github.com/mstorsjo/llvm-mingw/releases) (UCRT), CMake and Ninja:

```
set LLVM_MINGW_ROOT=<llvm-mingw folder>
build_arm64_mingw.bat
```

Output: `out\ARM64\llvm-mingw\RemoveGrainHD.dll`

## Linux

```
git clone https://github.com/pinterf/RemoveGrainHD
cd RemoveGrainHD
cmake -B build -S .
cmake --build build
```

Output: `build/RemoveGrainHD/libremovegrainhd.so`. Install and uninstall:

```
sudo cmake --install build
sudo cmake --build build --target uninstall
```

Useful hints:

* build after clean: `cmake --build build --clean-first`
* `ENABLE_INTEL_SIMD` (x86) and `ENABLE_NEON_SIMD` (ARM64) are set automatically from the target processor.
  They have no effect yet, the plugin has only C code.

## Core test

`tests/core_test.cpp` runs the filter cores without AviSynth and compares them to a simple reference. The printed
hashes must be the same on every platform.

```
cmake -B build -S . -DRGHD_BUILD_TESTS=ON
cmake --build build
build/RemoveGrainHD/rghd_core_test
```
