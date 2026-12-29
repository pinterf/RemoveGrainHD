// RemoveGrainHD: 16 bit float (half) samples to 32 bit float and back, no AviSynth or VapourSynth dependency.
//
// By Rainer Wittmann <gorw@gmx.de>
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

#ifndef RGHD_HALF_H
#define RGHD_HALF_H

#include <cstdint>
#include <cstring>

namespace rghd {

// Plain C++, no F16C needed. They work on the bits of the floats and have no branches, so the compiler can vectorize
// a loop of them. Every half has an exact float value, so half -> float -> half gives back
// the same bits (only a signaling NaN becomes a quiet one).

inline uint32_t float_to_bits(float value) {
  uint32_t bits;
  std::memcpy(&bits, &value, sizeof(bits));
  return bits;
}

inline float bits_to_float(uint32_t bits) {
  float value;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

// half: 1 sign bit, 5 bits exponent (bias 15), 10 bits mantissa; float: 1, 8 (bias 127), 23
inline float half_to_float(uint16_t half) {
  const uint32_t sign = (uint32_t)(half & 0x8000) << 16;
  const uint32_t exponent = half & 0x7c00;
  const uint32_t normal = ((uint32_t)(half & 0x7fff) << 13) + ((127 - 15) << 23);
  // infinity and NaN: the exponent has to be 255
  const uint32_t special = normal + ((128 - 16) << 23);
  // 0 and denormals have no hidden 1 bit: it is put there, then subtracted as 2^-14. No denormal floats are
  // used, so it is right if the host has set "denormals are zero", too.
  const uint32_t denormal = float_to_bits(bits_to_float(normal + (1 << 23)) - 1.0f / 16384);
  return bits_to_float(sign | (exponent == 0 ? denormal : exponent == 0x7c00 ? special : normal));
}

// Rounds to nearest, ties to even
inline uint16_t float_to_half(float number) {
  const uint32_t bits = float_to_bits(number);
  const uint32_t sign = (bits >> 16) & 0x8000;
  const uint32_t value = bits & 0x7fffffff;
  // from 65520 on the rounding gives infinity by itself
  const uint32_t normal = (value - ((127 - 15) << 23) + 0xfff + ((value >> 13) & 1)) >> 13;
  // below 2^-14: the lowest bit of 0.5 is 2^-24, the unit of the denormals; the addition does the rounding
  const uint32_t denormal = float_to_bits(bits_to_float(value) + 0.5f) - 0x3f000000;
  const uint32_t special = value > 0x7f800000 ? 0x7e00 | ((value >> 13) & 0x3ff) : 0x7c00; // NaN, infinity
  return (uint16_t)(sign | (value < 0x38800000 ? denormal : value >= 0x47800000 ? special : normal));
}

} // namespace rghd

#endif // RGHD_HALF_H
