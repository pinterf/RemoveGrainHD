// RemoveGrainHD: kernels for the sorting networks, NEON (64 bit ARM: every processor has it).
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

#ifdef NEON_INTRINSICS

#include "rghd_kernels.h"

#include <arm_neon.h>

namespace rghd {

namespace {

struct Uint8 {
  using Vector = uint8x16_t;
  static constexpr bool IS_KEY = false;

  static Vector load(const uint8_t* p) { return vld1q_u8(p); }
  static void store(uint8_t* p, Vector v) { vst1q_u8(p, v); }
  static Vector min(Vector a, Vector b) { return vminq_u8(a, b); }
  static Vector max(Vector a, Vector b) { return vmaxq_u8(a, b); }
  static void min_max(Vector a, Vector b, Vector& lower, Vector& upper) {
    lower = min(a, b);
    upper = max(a, b);
  }
};

struct Uint16 {
  using Vector = uint16x8_t;
  static constexpr bool IS_KEY = false;

  static Vector load(const uint8_t* p) { return vreinterpretq_u16_u8(vld1q_u8(p)); }
  static void store(uint8_t* p, Vector v) { vst1q_u8(p, vreinterpretq_u8_u16(v)); }
  static Vector min(Vector a, Vector b) { return vminq_u16(a, b); }
  static Vector max(Vector a, Vector b) { return vmaxq_u16(a, b); }
  static void min_max(Vector a, Vector b, Vector& lower, Vector& upper) {
    lower = min(a, b);
    upper = max(a, b);
  }
};

struct FloatKey {
  using Vector = int32x4_t;
  static constexpr bool IS_KEY = true;

  static Vector load(const uint8_t* p) { return vreinterpretq_s32_u8(vld1q_u8(p)); }
  static void store(uint8_t* p, Vector v) { vst1q_u8(p, vreinterpretq_u8_s32(v)); }

  // The bits of a float, read as an integer, sort like the value; only the order of the negative ones is reversed.
  // Inverting their lower 31 bits puts it right: the mask is 0x7fffffff if the sign bit is set, else 0.
  // The same operation converts back, because the sign bit does not change.
  static Vector key(Vector v) {
    return veorq_s32(v, vreinterpretq_s32_u32(vshrq_n_u32(vreinterpretq_u32_s32(vshrq_n_s32(v, 31)), 1)));
  }

  static Vector min(Vector a, Vector b) { return vminq_s32(a, b); }
  static Vector max(Vector a, Vector b) { return vmaxq_s32(a, b); }
  static void min_max(Vector a, Vector b, Vector& lower, Vector& upper) {
    lower = min(a, b);
    upper = max(a, b);
  }
};

constexpr SimdKernels KERNELS_8 = make_kernels<Uint8>();
constexpr SimdKernels KERNELS_16 = make_kernels<Uint16>();
constexpr SimdKernels KERNELS_FLOAT = make_kernels<FloatKey>();

} // namespace

const SimdKernels& get_kernels_neon(int bits) {
  return bits == 8 ? KERNELS_8 : bits <= 16 ? KERNELS_16 : KERNELS_FLOAT;
}

} // namespace rghd

#endif // NEON_INTRINSICS
