// RemoveGrainHD: kernels for the sorting networks, AVX-512 BASE: F, CD, BW, DQ, VL (this file is compiled for them).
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

// x64 builds with a compiler which supports AVX-512
#ifdef INTEL_INTRINSICS_AVX512

#include "rghd_kernels.h"

#include <immintrin.h>

namespace rghd {

namespace {

struct Integer {
  using Vector = __m512i;
  static constexpr bool IS_KEY = false;

  static Vector load(const uint8_t* p) { return _mm512_loadu_si512(p); }
  static void store(uint8_t* p, Vector v) { _mm512_storeu_si512(p, v); }
};

struct Uint8 : Integer {
  static Vector min(Vector a, Vector b) { return _mm512_min_epu8(a, b); }
  static Vector max(Vector a, Vector b) { return _mm512_max_epu8(a, b); }
  static void min_max(Vector a, Vector b, Vector& lower, Vector& upper) {
    lower = min(a, b);
    upper = max(a, b);
  }
};

struct Uint16 : Integer {
  static Vector min(Vector a, Vector b) { return _mm512_min_epu16(a, b); }
  static Vector max(Vector a, Vector b) { return _mm512_max_epu16(a, b); }
  static void min_max(Vector a, Vector b, Vector& lower, Vector& upper) {
    lower = min(a, b);
    upper = max(a, b);
  }
};

struct FloatKey : Integer {
  static constexpr bool IS_KEY = true;

  // The bits of a float, read as an integer, sort like the value; only the order of the negative ones is reversed.
  // Inverting their lower 31 bits puts it right: the mask is 0x7fffffff if the sign bit is set, else 0.
  // The same operation converts back, because the sign bit does not change.
  static Vector key(Vector v) {
    return _mm512_xor_si512(v, _mm512_srli_epi32(_mm512_srai_epi32(v, 31), 1));
  }

  static Vector min(Vector a, Vector b) { return _mm512_min_epi32(a, b); }
  static Vector max(Vector a, Vector b) { return _mm512_max_epi32(a, b); }
  static void min_max(Vector a, Vector b, Vector& lower, Vector& upper) {
    lower = min(a, b);
    upper = max(a, b);
  }
};

constexpr SimdKernels KERNELS_8 = make_kernels<Uint8>();
constexpr SimdKernels KERNELS_16 = make_kernels<Uint16>();
constexpr SimdKernels KERNELS_FLOAT = make_kernels<FloatKey>();

} // namespace

const SimdKernels& get_kernels_avx512b(int bits) {
  return bits == 8 ? KERNELS_8 : bits <= 16 ? KERNELS_16 : KERNELS_FLOAT;
}

} // namespace rghd

#endif // INTEL_INTRINSICS_AVX512
