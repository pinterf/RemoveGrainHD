// RemoveGrainHD filter cores: rank filters over a rectangular window, no AviSynth dependency.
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

#ifndef RGHD_CORE_H
#define RGHD_CORE_H

#include <cstddef>
#include <cstdint>

namespace rghd {

// The pitch is in bytes. Samples: uint8_t (8 bits), uint16_t (9 to 16 bits) or float (32 bits)
struct SrcPlane {
  const void* ptr;
  ptrdiff_t pitch;
};

struct DstPlane {
  void* ptr;
  ptrdiff_t pitch;
};

// Size of the planes (width: in pixels) and bits per sample
struct Format {
  int width;
  int height;
  int bits;
};

// The window: (2 * xradius + 1) * (2 * yradius + 1) pixels, both radii >= 1.
// At the borders it is cut at the edge of the plane, ranks are scaled down with its size.
// The plane can be smaller than the window.
struct Window {
  int xradius;
  int yradius;
};

// The pixels which are sorted: the windows of 1 to 3 planes at the same position.
// Each pixel of plane[0] is counted 'weight' times, the pixels of the other planes once.
struct Sources {
  SrcPlane plane[3];
  int count;
  int weight;

  // number of values per window position
  int factor() const { return weight + count - 1; }
};

// Ranks are given for the whole window, from 1 to window size * Sources::factor()

// rank, scaled down from a window of full_size positions to one of 'size'; 0 is rounded up to 1
int scale_rank(int64_t size, int rank, int64_t full_size);

// dst = the value with the given rank; rank 1 is the minimum
void quantile(const DstPlane& dst, const SrcPlane& src, const Format& format, const Window& window, int rank);

// dst = center, limited to the values with rank 'rank' (from below) and 'urank' (from above).
// If they cross, the result is the value with 'rank'. rank < -1: no lower limit, 0 and -1 count as 1.
void rank_limit(const DstPlane& dst, const SrcPlane& center, const Sources& src, const Format& format,
  const Window& window, int rank, int urank);

// dst = median of the 'pixels' values which are nearest to the center pixel (the one of src.plane[0])
void smart_median(const DstPlane& dst, const Sources& src, const Format& format, const Window& window, int pixels);

// dst = src, limited so that its rank within the window is not farther from the middle than that of ref
void rank_repair(const DstPlane& dst, const SrcPlane& src, const SrcPlane& ref, const Format& format,
  const Window& window);

} // namespace rghd

#endif // RGHD_CORE_H
