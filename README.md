# RemoveGrainHD

A collection of denoising filters for AviSynth+ (and classic AviSynth 2.6) and VapourSynth by Rainer Wittmann (Kassandro): the median
type modes of RemoveGrain and Repair for boxes of any size, not only 3x3.

* Formats: all planar ones, 8-16 bit integer, 16 and 32 bit float
* Builds: Windows x86, x64 (also for Windows XP and 7) and ARM64 (`RemoveGrainHD.dll`), Linux x86-64 and aarch64 (`libremovegrainhd.so`),
  macOS arm64 and x86-64 (`libremovegrainhd.dylib`, macOS 11.0 and 10.15 or newer; tested on macOS 15)
* License: GPL v2 or later

## Requirements (Windows)

The x86 and x64 DLLs need the Microsoft Visual C++ Redistributable, x86 for the 32 bit and x64 for the 64 bit plugin:

| Build | Windows | Visual C++ Redistributable |
|---|---|---|
| `ClangCL` | 10 and 11 | the latest: [x86](https://aka.ms/vc14/vc_redist.x86.exe), [x64](https://aka.ms/vc14/vc_redist.x64.exe) |
| `MSVC_XP` | 7 SP1, 8, 8.1 | 14.44, the last one for Windows 7: [x86](https://aka.ms/vs/17/release/vc_redist.x86.exe), [x64](https://aka.ms/vs/17/release/vc_redist.x64.exe) |
| `MSVC_XP` | XP SP3, Vista | 14.28.29213 or 14.27, newer ones do not run on XP |

The current AviSynth+ needs the same ones. With an older AviSynth (e.g. classic 2.6) the installed runtime may be too old:
the plugin does not load, or it crashes, until the runtime is updated. The ARM64 DLL does not need it.

Source: https://github.com/pinterf/RemoveGrainHD
Avisynth wiki: http://avisynth.nl/index.php/RemoveGrainHD
Forum: https://forum.doom9.org/showthread.php?t=129539

The full documentation, with examples, measurements and the change log, is
[RemoveGrainHD.htm](RemoveGrainHD/documentation/RemoveGrainHD.htm). This page is a short reference.

Versions 0.8 and 0.9 were made with heavy AI assistance (Claude Opus 5.6, Anthropic): bug hunt, rewrite of the core, high bit depth,
SIMD and NEON code, builds, tests, measurements and documentation. Directed and reviewed by pinterf.

Note: the DLL of the old v0.5, `RemoveGrainHDS.dll`, must be deleted to avoid a collision.

## Contents

- [Formats](#formats)
- [AviSynth and VapourSynth](#avisynth-and-vapoursynth)
- [Functions](#functions)
- [Common parameters](#common-parameters)
- [Planes which are not filtered](#planes-which-are-not-filtered)
- [The default ranks](#the-default-ranks)
- [The same with other plugins](#the-same-with-other-plugins)
- [CPU support, the opt parameter](#cpu-support-the-opt-parameter)
- [Building](#building)

## Formats

* Y, YUV (any chroma subsampling), planar RGB, with or without alpha; 8, 10, 12, 14, 16 bit integer, 16 and 32 bit float.
* 16 bit float (half): in AviSynth+ from interface V15 on. It is processed as 32 bit float, the result is exact.
* The alpha plane is copied.
* YUY2 and packed RGB (RGB24, RGB32, ...) give an error. Convert them first, e.g. `ConvertToYV16()` or
  `ConvertToPlanarRGB()`.

## AviSynth and VapourSynth

The same file is a plugin for both.

**AviSynth**: a C interface plugin since version 0.9.

* AviSynth+: `LoadPlugin` or the plugin folder, as before.
* Classic AviSynth 2.6: only `LoadCPlugin("RemoveGrainHD.dll")` works, `LoadPlugin` says "not an AviSynth 2.6 or 2.5 plugin".
* Frame properties are passed from AviSynth+ 3.7.2 on (64 bit: 3.7.1).

**VapourSynth**: R55 or newer (API 4), namespace `removegrainhd`. For VapourSynth R74 or newer there are Python wheels
(Windows x64, macOS, Linux x86-64 and aarch64 with glibc 2.27 or newer), the plugin is then loaded automatically. They are
files of the [GitHub release](https://github.com/pinterf/RemoveGrainHD/releases), not on PyPI: download the one for the system, then e.g.

```
pip install vapoursynth_removegrainhd-0.9-py3-none-win_amd64.whl
```

The wheels work with every Python version for which VapourSynth has a package (R74 and newer: Python 3.12 or newer). There is one
wheel for all processors: SSE2, AVX2 and AVX-512 are in the same file. Or without a wheel:

```
core.std.LoadPlugin("RemoveGrainHD.dll")   # not needed if it is in the plugin folder
clip = core.removegrainhd.RemoveGrainHD(clip, radius=2)
clip = core.removegrainhd.RankRepair(clip, clip2=original, radius=1)
```

* Functions, parameters, defaults and output are the same as in AviSynth. The second clip of `SmartMedian2` and `RankRepair`
  is `clip2`. There is no `planar`.
* RGB: `_y` is G, `_u` is B, `_v` is R, as in AviSynth.
* 8 to 16 bit integer, 16 and 32 bit float, constant format and size. VapourSynth clips have no alpha plane.

## Functions

"Box" is the rectangle around the pixel, (2\*radius + 1) x (2\*yradius + 1) pixels. The pixel itself belongs to it.

"Rank" is a position, not a pixel value or a threshold: sort the values of the box from the smallest to the largest one, the
rank tells which one is taken. In a 5x5 box (25 values) rank 1 is the minimum, 13 the median, 25 the maximum.

"urank" is the upper rank, for the upper limit, counted from the other end: 1 is the maximum. The "u" is not the U plane, the
plane is the last letter: `urank_y`, `urank_u`, `urank_v`. There is no `urank` for all planes; the default is the rank.

Example, a 3x3 box with the pixel 99 in the middle, sorted: 12 15 15 18 20 21 25 30 99. `Quantile` gives 20 (rank 5, the
median). `RemoveGrainHD` with rank 2 allows 15 (2nd smallest) to 30 (2nd largest), so 99 becomes 30.

| function | what it does |
|---|---|
| `Quantile` | Replaces the pixel by the `rank`-th smallest one of the box. Default: the median. |
| `RemoveGrainHD` | Limits the pixel between the `rank`-th smallest and the `urank`-th largest one of the box. |
| `TemporalRemoveGrainHD` | As `RemoveGrainHD`, with the boxes of the previous, the current and the next frame together. |
| `SmartMedian` | About the median of the `pixels` values of the box which are nearest to the pixel. |
| `SmartMedian2` | As `SmartMedian`, with the boxes of two clips together. |
| `TemporalSmartMedian` | As `SmartMedian`, with the boxes of the previous, the current and the next frame together. |
| `RankRepair` | Limits the pixel of the first clip: its rank in the box may not be farther from the middle than the rank of the pixel of the second clip. |

```
Quantile(clip, int "radius", int "rank",
  int "radius_y", int "yradius_y", int "rank_y", int "radius_u", int "yradius_u", int "rank_u",
  int "radius_v", int "yradius_v", int "rank_v", bool "planar", int "opt")

RemoveGrainHD(clip, clip "repair", int "radius", int "rank",
  int "radius_y", int "yradius_y", int "rank_y", int "urank_y",
  int "radius_u", int "yradius_u", int "rank_u", int "urank_u",
  int "radius_v", int "yradius_v", int "rank_v", int "urank_v", bool "planar", int "opt")

TemporalRemoveGrainHD(clip, clip "repair", int "radius", int "rank",
  int "radius_y", int "yradius_y", int "rank_y", int "urank_y",
  int "radius_u", int "yradius_u", int "rank_u", int "urank_u",
  int "radius_v", int "yradius_v", int "rank_v", int "urank_v", int "weight", bool "planar")

SmartMedian(clip, int "radius", int "pixels",
  int "radius_y", int "yradius_y", int "pixels_y", int "radius_u", int "yradius_u", int "pixels_u",
  int "radius_v", int "yradius_v", int "pixels_v", bool "planar")

SmartMedian2(clip, clip, int "radius", int "pixels",
  int "radius_y", int "yradius_y", int "pixels_y", int "radius_u", int "yradius_u", int "pixels_u",
  int "radius_v", int "yradius_v", int "pixels_v", int "weight", bool "planar")

TemporalSmartMedian(clip, int "radius", int "pixels",
  int "radius_y", int "yradius_y", int "pixels_y", int "radius_u", int "yradius_u", int "pixels_u",
  int "radius_v", int "yradius_v", int "pixels_v", int "weight", bool "planar")

RankRepair(clip, clip, int "radius", int "radius_y", int "yradius_y", int "radius_u", int "yradius_u",
  int "radius_v", int "yradius_v", bool "restore_chroma", bool "planar")
```

## Common parameters

* `radius` (default 2): the radius of the box, for all planes. `radius_y`, `radius_u`, `radius_v`: for one plane.
  For RGB clips `_y` is G, `_u` is B, `_v` is R.
* `yradius_y`, `yradius_u`, `yradius_v` (default: the horizontal radius of the plane): the vertical radius.
* Radius 0 copies the plane, a negative radius can leave it undefined, see [Planes which are not filtered](#planes-which-are-not-filtered).
* `rank`, `pixels`, and with `_y`, `_u`, `_v` for one plane: see below. `urank_y`, `urank_u`, `urank_v`
  (default: the rank of the plane): the upper limit. Rank 1 is the minimum, or the maximum in case of `urank`.
* `repair`: the pixels of this clip are limited, with the boxes of the first clip. Default: the first clip itself.
* `weight` (default 1, 0 to 100): how many times the pixels of the current frame (`SmartMedian2`: the first clip) are
  counted.
* `restore_chroma` (default false): U and V are copied from the second clip. Not used for RGB.
* `planar`: dummy, exists for compatibility reasons.
* Values out of range give no error, they are limited: `rank` and `pixels` to 1 up to the number of values in the box,
  `weight` to 0 to 100.
* Near the borders the box is cut off at the edge of the plane, the ranks are reduced with its size.
* The temporal filters do not change the first and the last frame.

## Planes which are not filtered

By default all planes are filtered, except alpha. The output is always a new frame, the source is never overwritten.

| plane | content in the output |
|---|---|
| alpha | copied |
| radius 0 (e.g. `radius_u=0, radius_v=0`) | copied |
| negative radius, `RemoveGrainHD` and `TemporalRemoveGrainHD` | copied |
| negative radius, all other filters | **undefined**: not processed and not copied. Only if the plane is not used later, else use 0 |
| U and V, `RankRepair` with `restore_chroma=true` | copied from the second clip |

The copy is made from the first clip; with `repair` (`RemoveGrainHD`, `TemporalRemoveGrainHD`) from the `repair` clip, because
that is the one which is filtered.

## The default ranks

| filter | default |
|---|---|
| `Quantile` | the median of the box |
| `RemoveGrainHD` | 2\*r + 1, r is the smaller one of the two radii |
| `TemporalRemoveGrainHD` | (2 + weight) \* (2\*r + 1) |
| `SmartMedian` | 2 \* (2\*r + 1) |
| `SmartMedian2` | (1 + weight) \* 2 \* (2\*r + 1) |
| `TemporalSmartMedian` | (2 + weight) \* 2 \* (2\*r + 1) |

A higher rank is stronger, up to the median. A larger radius with the same rank is weaker. `RemoveGrainHD` removes a spot
from a flat background if the spot has fewer pixels than the rank: with the default ranks 2x2 spots at radius 2 to 4,
3x3 spots only from radius 5 on. For larger grain, e.g. in film scans, give a higher rank.

## The same with other plugins

| here | elsewhere |
|---|---|
| `RemoveGrainHD(radius=1, rank=2, 3, 4, 5)` | RgTools `RemoveGrain(mode=1, 2, 3, 4)` |
| `RemoveGrainHD(a, repair=b, radius=1, rank=1, 2, 3, 4)` | RgTools `Repair(b, a, mode=1, 2, 3, 4)` |
| `Quantile(radius=1)` | RgTools `RemoveGrain(mode=4)` |
| `Quantile(radius=n)` | MedianBlur2 `MedianBlur(n, n, n)` |

The RgTools filters differ at the border pixels, which they copy, and they are faster.

## CPU support, the opt parameter

`Quantile` and `RemoveGrainHD` have SIMD versions up to radius 6, for all bit depths. Larger boxes, the borders and the
other filters use C code. All versions give the same result.

| opt | x86, x64 | aarch64 |
|---|---|---|
| 0 | automatic (default) | automatic (default) |
| 1 | C | C |
| 2, 3, 4 | SSE2 | NEON |
| 5 | AVX2 | NEON |
| 6 | AVX-512 (x64 only, not in the Windows XP build; F, CD, BW, DQ, VL) | NEON |

If the processor does not have the requested one, the best one below it is used. The numbers are the ones of MaskTools2
and `Expr` (`RemoveGrain` of RgTools differs: 4 is AVX2).

Frames per second, one 1920x1080 plane, 8 bit, one thread; in brackets: times the speed of C on the same processor.

| i7-11700 | C | AVX2 | AVX-512 |
|---|---|---|---|
| `Quantile(radius=1)` | 33 | 1175 (36x) | 1510 (46x) |
| `Quantile(radius=2)` | 31 | 336 (11x) | 434 (14x) |
| `Quantile(radius=3)` | 29 | 118 (4x) | 160 (5.5x) |
| `RemoveGrainHD(radius=1)` | 24 | 930 (39x) | 1128 (47x) |
| `RemoveGrainHD(radius=2)` | 22 | 278 (13x) | 331 (15x) |
| `RemoveGrainHD(radius=3)` | 22 | 138 (6x) | 192 (9x) |

| Raspberry Pi 5 | C | NEON |
|---|---|---|
| `Quantile(radius=1)` | 13 | 318 (24x) |
| `Quantile(radius=2)` | 15 | 97 (6.5x) |
| `Quantile(radius=3)` | 13 | 34 (2.6x) |
| `RemoveGrainHD(radius=1)` | 12 | 248 (20x) |
| `RemoveGrainHD(radius=2)` | 10 | 85 (8x) |
| `RemoveGrainHD(radius=3)` | 10 | 43 (4x) |

The speed of the C code depends on the picture, it is much slower on strong noise; the SIMD speed changes less. With SIMD,
16 bit takes about 2 times as long, 32 bit float 4 to 5 times. 16 bit float is
slower than 32 bit float (about 1.5 to 2.5 times the time), because it is converted.

## Building

### Visual Studio 2026

Open `RemoveGrainHD.slnx`. Configurations, for Win32 and x64:

* `Release`: MSVC, v145 toolset
* `Rel_Clang`: LLVM (ClangCL), the component "C++ Clang tools for Windows" is needed. This is the released `ClangCL` build.

Output: `Build\<platform>\<configuration>\RemoveGrainHD.dll`

### Visual Studio 2022, for Windows XP and Windows 7

Open `RemoveGrainHD.sln`, configuration `Release_v141_xp`, for Win32 and x64. It needs the component "C++ Windows XP
Support for VS 2017 (v141) tools". This is the released `MSVC_XP` build: no AVX-512, 10-25% slower than ClangCL,
the same output.

### Windows GCC or Clang

MinGW installed by MSYS2 (e.g. `C:\msys64\mingw64\bin` on the PATH), CMake and Ninja.
From the project root:

```
cmake -B build\mingw -S . -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build\mingw
```

For Clang add `-DCMAKE_CXX_COMPILER=clang++`. Output: `build\mingw\RemoveGrainHD\RemoveGrainHD.dll`

The 64 bit DLLs of any compiler work in an AviSynth+ of any compiler. 32 bit: an AviSynth+ which was built with GCC has another
calling convention (cdecl), it needs a plugin built with `-DCMAKE_CXX_FLAGS=-DAVSC_WIN32_GCC32`. The released DLLs do not work there.

### Windows on ARM64

Cross-compiled on x64 with [llvm-mingw](https://github.com/mstorsjo/llvm-mingw/releases) (UCRT), CMake and Ninja:

```
set LLVM_MINGW_ROOT=<llvm-mingw folder>
build_arm64_mingw.bat
```

Output: `out\ARM64\llvm-mingw\RemoveGrainHD.dll`

### Linux, macOS

```
git clone https://github.com/pinterf/RemoveGrainHD
cd RemoveGrainHD
cmake -B build -S .
cmake --build build
```

Output: `build/RemoveGrainHD/libremovegrainhd.so` (macOS: `.dylib`). Install (to `<libdir>/avisynth`) and uninstall:

```
sudo cmake --install build
sudo cmake --build build --target uninstall
```

Useful hints:

* build after clean: `cmake --build build --clean-first`
* `ENABLE_INTEL_SIMD` (x86) and `ENABLE_NEON_SIMD` (ARM64) are set automatically from the target processor.
  With `-DENABLE_INTEL_SIMD=OFF` or `-DENABLE_NEON_SIMD=OFF` a plain C build is made.
* macOS: one architecture per build. `-DCMAKE_OSX_ARCHITECTURES=x86_64` on Apple silicon makes the Intel version, `lipo`
  can join the two.

### macOS, cross-compiled on Windows

`build_macos.bat` builds the arm64 (macOS 11.0 or later) and the x86_64 (macOS 10.15 or later) version with the clang of
llvm-mingw, lld as `ld64.lld` and Apple's `MacOSX.sdk`, and joins them. The setup is the one of the AviSynth+ macOS build
(AviSynth+ documentation: contributing/cross_macos.rst). Settings: `LLVM_MINGW_ROOT`, `MACOS_SDK`, `MACOS_LD`.
Ninja and Python are needed. The SDK prints the warning "no longer supported by libc++" for macOS 10.15, it is harmless.

Output: `out\macOS\universal\libremovegrainhd.dylib`

### Linux, cross-compiled on Windows

`build_linux_zig.bat` builds the x86-64 and the aarch64 version with [zig](https://ziglang.org) (`pip install ziglang`, or set
`ZIG`), CMake and Ninja. They work from glibc 2.27 on and do not need libstdc++, a normal build needs the glibc of the machine
on which it was made.

Output: `out\Linux\x86_64\libremovegrainhd.so`, `out\Linux\aarch64\libremovegrainhd.so`

### Release

`build_release.bat`: the ClangCL, the v141_xp, the ARM64, the macOS and the Linux builds and the documentation into
`build\release\<version>\` and a .7z archive, and the Python wheels into `build\release\wheels-<version>\`.

`python scripts/make_wheels.py <release folder> [output folder]` makes only the wheels. It compiles nothing, it packs the files of the
release. `tests/wheel_test.py` tests an installed wheel.

A missing tool (VS 2022, llvm-mingw, macOS SDK, zig) only skips its builds, with a warning; the switches are described
at the top of the file. Without zig there are no Linux files and no Linux wheels.

The Linux files can come from elsewhere, too: put them into `Linux\x86_64` and `Linux\aarch64` of the release folder, then
run `make_wheels.py`. They must not need a glibc newer than 2.27, nor libstdc++ (GCC:
`-static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL`, on an old enough system); the script checks this.

### Core test

`tests/core_test.cpp` runs the filter cores without AviSynth, compares them to a simple reference, and every SIMD version of
the processor to C. The printed hashes must be the same on every platform.

```
cmake -B build -S . -DRGHD_BUILD_TESTS=ON
cmake --build build
build/RemoveGrainHD/rghd_core_test
```

### Plugin tests

`tests/plugin_test.cpp` loads the plugin into AviSynth+, `tests/vs_test.cpp` into VapourSynth and AviSynth+ together, and
compares the two outputs. Both are programs of one file, e.g.:

```
g++ -std=c++17 -O2 -IRemoveGrainHD/include tests/plugin_test.cpp -o plugin_test -ldl
g++ -std=c++17 -O2 -IRemoveGrainHD/include tests/vs_test.cpp -o vs_test -ldl
./plugin_test <full path of the plugin> [rounds]
./vs_test <full path of the plugin> [rounds]
```

On Windows without `-ldl`. `avisynth.dll` and `libvapoursynth.dll` (older versions: `vapoursynth.dll`)
have to be found on the PATH.
