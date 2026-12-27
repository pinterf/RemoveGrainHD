// RemoveGrainHD: kernels for the sorting networks, SSE2.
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

#ifdef INTEL_INTRINSICS

#include "rghd_kernels.h"

#include <emmintrin.h>

namespace rghd {

namespace {

struct Integer {
  using Vector = __m128i;
  static constexpr bool IS_KEY = false;

  static Vector load(const uint8_t* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); }
  static void store(uint8_t* p, Vector v) { _mm_storeu_si128(reinterpret_cast<__m128i*>(p), v); }
};

struct Uint8 : Integer {
  static Vector min(Vector a, Vector b) { return _mm_min_epu8(a, b); }
  static Vector max(Vector a, Vector b) { return _mm_max_epu8(a, b); }
  static void min_max(Vector a, Vector b, Vector& lower, Vector& upper) {
    lower = min(a, b);
    upper = max(a, b);
  }
};

// SSE2 has no min and max for unsigned 16 bit and for 32 bit integers.
// 16 bit: the difference with saturation is a - b if a > b, else 0. So a - difference is the smaller one,
// b + difference is the larger one: 3 instructions for both.
struct Uint16 : Integer {
  static Vector min(Vector a, Vector b) { return _mm_sub_epi16(a, _mm_subs_epu16(a, b)); }
  static Vector max(Vector a, Vector b) { return _mm_add_epi16(b, _mm_subs_epu16(a, b)); }
  static void min_max(Vector a, Vector b, Vector& lower, Vector& upper) {
    const Vector difference = _mm_subs_epu16(a, b);
    lower = _mm_sub_epi16(a, difference);
    upper = _mm_add_epi16(b, difference);
  }
};

struct FloatKey : Integer {
  static constexpr bool IS_KEY = true;

  // The bits of a float, read as an integer, sort like the value; only the order of the negative ones is reversed.
  // Inverting their lower 31 bits puts it right: the mask is 0x7fffffff if the sign bit is set, else 0.
  // The same operation converts back, because the sign bit does not change.
  static Vector key(Vector v) {
    return _mm_xor_si128(v, _mm_srli_epi32(_mm_srai_epi32(v, 31), 1));
  }

  static Vector min(Vector a, Vector b) {
    Vector lower, upper;
    min_max(a, b, lower, upper);
    return lower;
  }
  static Vector max(Vector a, Vector b) {
    Vector lower, upper;
    min_max(a, b, lower, upper);
    return upper;
  }
  static void min_max(Vector a, Vector b, Vector& lower, Vector& upper) {
    // a ^ b where a > b, else 0: xor with it swaps the values, or leaves them as they are
    const Vector swap = _mm_and_si128(_mm_xor_si128(a, b), _mm_cmpgt_epi32(a, b));
    lower = _mm_xor_si128(a, swap);
    upper = _mm_xor_si128(b, swap);
  }
};

constexpr SimdKernels KERNELS_8 = make_kernels<Uint8>();
constexpr SimdKernels KERNELS_16 = make_kernels<Uint16>();
constexpr SimdKernels KERNELS_FLOAT = make_kernels<FloatKey>();

} // namespace

const SimdKernels& get_kernels_sse2(int bits) {
  return bits == 8 ? KERNELS_8 : bits <= 16 ? KERNELS_16 : KERNELS_FLOAT;
}

} // namespace rghd

#endif // INTEL_INTRINSICS
