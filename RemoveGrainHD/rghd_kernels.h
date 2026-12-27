// RemoveGrainHD: SIMD kernels for the sorting networks, for any instruction set.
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

// Included by the rghd_kernels_*.cpp files: each one is compiled for its own instruction set, so everything
// is in an anonymous namespace here, and nothing is used from the standard library.
//
// The template parameter has the operations of a sample type:
//   Vector, load(p), store(p, v), min_max(a, b, min, max), min(a, b), max(a, b)
//   IS_KEY: the samples are float outside of the network, key(v) converts in both directions

#ifndef RGHD_KERNELS_H
#define RGHD_KERNELS_H

#include "rghd_simd.h"

namespace rghd {

namespace {

template<typename Ops>
void load_keys(uint8_t* dst, const uint8_t* src, int size) {
  for (int i = 0; i < size; i += (int)sizeof(typename Ops::Vector))
    Ops::store(dst + i, Ops::key(Ops::load(src + i)));
}

template<typename Ops>
void run_steps(const Network::Step* steps, int count, uint8_t* const* operands, int size) {
  constexpr int STEP = (int)sizeof(typename Ops::Vector);
  for (const Network::Step* s = steps; s != steps + count; ++s) {
    const uint8_t* const a = operands[s->a];
    const uint8_t* const b = operands[s->b];
    if (s->min >= 0 && s->max >= 0) {
      uint8_t* const min = operands[s->min];
      uint8_t* const max = operands[s->max];
      for (int i = 0; i < size; i += STEP) {
        typename Ops::Vector lower, upper;
        Ops::min_max(Ops::load(a + i), Ops::load(b + i), lower, upper);
        Ops::store(min + i, lower);
        Ops::store(max + i, upper);
      }
    }
    else if (s->min >= 0) {
      uint8_t* const min = operands[s->min];
      for (int i = 0; i < size; i += STEP)
        Ops::store(min + i, Ops::min(Ops::load(a + i), Ops::load(b + i)));
    }
    else {
      uint8_t* const max = operands[s->max];
      for (int i = 0; i < size; i += STEP)
        Ops::store(max + i, Ops::max(Ops::load(a + i), Ops::load(b + i)));
    }
  }
}

template<typename Ops>
void limit(uint8_t* dst, const uint8_t* center, const uint8_t* lower, const uint8_t* upper, int size) {
  for (int i = 0; i < size; i += (int)sizeof(typename Ops::Vector)) {
    const auto v = Ops::min(Ops::max(Ops::load(center + i), Ops::load(lower + i)), Ops::load(upper + i));
    if constexpr (Ops::IS_KEY)
      Ops::store(dst + i, Ops::key(v));
    else
      Ops::store(dst + i, v);
  }
}

template<typename Ops>
constexpr SimdKernels make_kernels() {
  if constexpr (Ops::IS_KEY)
    return { (int)sizeof(typename Ops::Vector), load_keys<Ops>, run_steps<Ops>, limit<Ops> };
  else
    return { (int)sizeof(typename Ops::Vector), nullptr, run_steps<Ops>, limit<Ops> };
}

} // namespace

} // namespace rghd

#endif // RGHD_KERNELS_H
