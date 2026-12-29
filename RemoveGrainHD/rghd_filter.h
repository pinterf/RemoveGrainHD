// RemoveGrainHD filters: parameters, checks and the processing of a frame, no AviSynth or VapourSynth dependency.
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

#ifndef RGHD_FILTER_H
#define RGHD_FILTER_H

#include "rghd_core.h"
#include "rghd_simd.h"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// How a host (AviSynth, VapourSynth) uses the filters:
// - it registers the functions of filter_definitions, the parameters come from parse_parameters()
// - on a call it collects the given parameters in Arguments, and calls FilterDefinition::create.
//   Any error is a std::exception, its text is for the user
// - for each output frame it gets the frames of Filter::requests(), and calls Filter::process() for the planes
namespace rghd {

// Planes are numbered 0, 1, 2: Y, U, V or G, B, R. Alpha is not one of them, the host has to copy it.
struct ClipInfo {
  int width;
  int height;
  int num_frames;
  int plane_count; // 1 or 3
  int bits;        // per sample
  bool is_float;
  bool is_planar;
  bool is_rgb;
  bool has_alpha;
  int subsampling_w, subsampling_h; // of U and V, log2

  // all but the number of frames
  bool same_format(const ClipInfo& other) const;
};

struct CpuFeatures {
  bool sse2;
  bool avx2;
  bool avx512; // F, CD, BW, DQ, VL
  bool neon;
};

// The parameters which were given in the script
struct Arguments {
  std::vector<ClipInfo> clips; // 1 or 2
  std::vector<std::pair<std::string, int>> values; // bool: 0, 1
  CpuFeatures cpu;

  std::optional<int> find(const std::string& name) const;
  int get(const std::string& name, int default_value) const { return find(name).value_or(default_value); }
};

struct PlaneParams {
  Window window;
  int rank;  // 'pixels' of the smart medians
  int urank; // RemoveGrainHD, TemporalRemoveGrainHD
};

using Params = std::array<PlaneParams, 3>;

// The source frames of an output frame n
enum Slot {
  CURRENT,  // first clip, n
  PREVIOUS, // first clip, n - 1
  NEXT,     // first clip, n + 1
  SECOND,   // second clip, n
  SLOT_COUNT
};

struct FrameRequest {
  Slot slot;
  int clip; // 0: first, 1: second
  int n;
};

struct FrameRequests {
  std::array<FrameRequest, SLOT_COUNT> list;
  int count;
  bool unchanged; // the only frame of the list is the output frame

  const FrameRequest* begin() const { return list.data(); }
  const FrameRequest* end() const { return list.data() + count; }
};

// One plane of the source frames, indexed by Slot. Slots which are not requested are not used.
using SourcePlanes = std::array<SrcPlane, SLOT_COUNT>;

enum class PlaneAction {
  Process,
  Copy, // from the frame Filter::copy_slot()
  None  // intentional, saves time: the content is undefined, the script takes this plane from another clip
};

class Filter {
public:
  virtual ~Filter() = default;
  Filter(const Filter&) = delete;
  Filter& operator=(const Filter&) = delete;

  const ClipInfo& output() const { return info; } // the format is the one of the first clip
  bool is_temporal() const { return temporal; }

  FrameRequests requests(int n) const;

  // The frame which is filtered: the output gets its frame properties and its alpha plane
  Slot base_slot() const { return base; }

  PlaneAction action(int plane) const;
  virtual Slot copy_slot(int /*plane*/) const { return base; }

  // For the planes with PlaneAction::Process. width, height: of the plane. Can be called from any thread.
  void process(int plane, const DstPlane& dst, const SourcePlanes& src, int width, int height) const;

protected:
  ClipInfo info;
  const Params params;
  const bool has_second;
  const bool temporal;
  const Slot base;

  Filter(const char* name, const Arguments& args, const Params& params, bool temporal, Slot base);

  // Bits per sample inside the filters: 16 bit float is processed as 32 bit float
  int core_bits() const { return info.is_float ? 32 : info.bits; }

  // format.bits: core_bits()
  virtual void process_plane(int plane, const DstPlane& dst, const SourcePlanes& src, const Format& format,
    const PlaneParams& p) const = 0;
};

// One script function
struct FilterDefinition {
  const char* name;
  const char* parameters; // as in AviSynth: c clip, i integer, b bool, with [name] before the optional ones
  std::unique_ptr<Filter> (*create)(const Arguments& args);
};

extern const std::array<FilterDefinition, 7> filter_definitions;

struct Parameter {
  std::string name; // the ones without a name in AviSynth: clip, clip2
  char type;        // c, i, b
  bool optional;
};

std::vector<Parameter> parse_parameters(const FilterDefinition& definition);

// Copies the visible part of a plane. row_size: in bytes
void copy_plane(const DstPlane& dst, const SrcPlane& src, int row_size, int height);

} // namespace rghd

#endif // RGHD_FILTER_H
