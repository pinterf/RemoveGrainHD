// RemoveGrainHD: SIMD version of quantile and rank_limit with sorting networks, no AviSynth dependency.
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// To get a copy of the GNU General Public License write to the Free Software
// Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA, or visit
// http://www.gnu.org/copyleft/gpl.html .

#ifndef RGHD_SIMD_H
#define RGHD_SIMD_H

#include "rghd_core.h"
#include "rghd_network.h"

#include <memory>

namespace rghd {

enum class Cpu { C, SSE2, AVX2, AVX512, NEON };

// Functions for one sample type and instruction set. Sizes are in bytes, multiples of vector_size; no alignment is needed.
// The networks work on 8 and 16 bit unsigned integers, and on 32 bit signed integers in the place of floats: these keys
// sort like the float values.
struct SimdKernels {
  int vector_size;
  // float to key; nullptr for integers: they need no conversion
  void (*load)(uint8_t* dst, const uint8_t* src, int size);
  // the steps of a network stage, on 'size' bytes of each operand
  void (*run)(const Network::Step* steps, int count, uint8_t* const* operands, int size);
  // dst = center, limited to lower .. upper; key to float
  void (*limit)(uint8_t* dst, const uint8_t* center, const uint8_t* lower, const uint8_t* upper, int size);
};

#ifdef INTEL_INTRINSICS
const SimdKernels& get_kernels_sse2(int bits);
const SimdKernels& get_kernels_avx2(int bits);
#endif
#ifdef INTEL_INTRINSICS_AVX512
const SimdKernels& get_kernels_avx512b(int bits);
#endif
#ifdef NEON_INTRINSICS
const SimdKernels& get_kernels_neon(int bits);
#endif

// quantile or rank_limit of one plane with fixed parameters. The output is the same as that of the C version.
class SimdRankFilter {
  const Window window;
  const int bits;
  const bool is_quantile;
  const int rank, urank;
  const SimdKernels& kernels;
  const Network network;

  SimdRankFilter(const Window& window, int bits, bool is_quantile, int rank, int urank, const SimdKernels& kernels);

  bool is_faster() const; // than the C version

  void process_core(const DstPlane& dst, const SrcPlane& center, const SrcPlane& src, const Format& format) const;
  void process_borders(const DstPlane& dst, const SrcPlane& center, const SrcPlane& src, const Format& format) const;
  void process_inside(const DstPlane& dst, const SrcPlane& center, const SrcPlane& src, const Format& format) const;

public:
  // nullptr: the C version has to be used, there is no SIMD version or it would not be faster
  static std::unique_ptr<SimdRankFilter> create_quantile(const Window& window, int bits, int rank, Cpu cpu);
  static std::unique_ptr<SimdRankFilter> create_rank_limit(const Window& window, int bits, int rank, int urank, Cpu cpu);

  // center is not used by quantile
  void process(const DstPlane& dst, const SrcPlane& center, const SrcPlane& src, const Format& format) const;
};

} // namespace rghd

#endif // RGHD_SIMD_H
