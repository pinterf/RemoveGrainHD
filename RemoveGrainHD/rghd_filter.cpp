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

#include "rghd_filter.h"
#include "rghd_half.h"

#include <algorithm>
#include <climits>
#include <cstring>
#include <stdexcept>

namespace rghd {

namespace {

constexpr int DEFAULT_RADIUS = 2;
constexpr int MAX_WEIGHT = 100;
constexpr int MAX_RADIUS = 32767; // the number of values, (2 * radius + 1)^2 * (weight + 2), has to fit into 64 bits

// ------------------------------------------------------------
// Parameters
// ------------------------------------------------------------

// default rank of a window, for one value per position
using DefaultRank = int64_t(int64_t xradius, int64_t yradius);

int64_t window_size(int64_t xradius, int64_t yradius) { return (2 * xradius + 1) * (2 * yradius + 1); }

int64_t median_rank(int64_t xradius, int64_t yradius) { return (window_size(xradius, yradius) + 1) / 2; }
int64_t remove_grain_rank(int64_t xradius, int64_t yradius) { return 2 * std::min(xradius, yradius) + 1; }
int64_t smart_median_pixels(int64_t xradius, int64_t yradius) { return 4 * std::min(xradius, yradius) + 2; }

int to_int(int64_t value) { return (int)std::clamp<int64_t>(value, INT_MIN, INT_MAX); }

const char* const PLANE_SUFFIX[3] = { "_y", "_u", "_v" };

// Limited to -1 (every negative radius means the same: not processed) .. MAX_RADIUS + 1, which is an error in Filter::Filter:
// the window size can be calculated before that, without an overflow
int read_radius(const Arguments& args, const std::string& name, int default_radius) {
  return std::clamp(args.get(name, default_radius), -1, MAX_RADIUS + 1);
}

// radius, radius_y, yradius_y, ...
Params read_windows(const Arguments& args) {
  const int radius = read_radius(args, "radius", DEFAULT_RADIUS);
  Params params{};
  for (int i = 0; i < 3; ++i) {
    const std::string suffix = PLANE_SUFFIX[i];
    const int xradius = read_radius(args, "radius" + suffix, radius);
    params[i].window = { xradius, read_radius(args, "yradius" + suffix, xradius) };
  }
  return params;
}

// ... with the ranks. rank_name: "rank" or "pixels". factor: number of values per window position
Params read_params(const Arguments& args, const std::string& rank_name, bool has_urank, int factor, DefaultRank* default_rank) {
  const int radius = read_radius(args, "radius", DEFAULT_RADIUS);
  const int rank = args.get(rank_name, to_int(factor * default_rank(radius, radius)));
  Params params = read_windows(args);
  for (int i = 0; i < 3; ++i) {
    PlaneParams& p = params[i];
    const std::string suffix = PLANE_SUFFIX[i];
    const int xradius = p.window.xradius, yradius = p.window.yradius;
    // an own window has its own default
    const bool own_window = args.find("radius" + suffix) || args.find("yradius" + suffix);
    const int max_rank = to_int(factor * window_size(xradius, yradius));
    p.rank = std::min(args.get(rank_name + suffix, own_window ? to_int(factor * default_rank(xradius, yradius)) : rank), max_rank);
    if (has_urank)
      p.urank = std::max(args.get("urank" + suffix, p.rank), 1);
    else
      p.rank = std::max(p.rank, 1);
  }
  return params;
}

int read_weight(const Arguments& args) { return std::clamp(args.get("weight", 1), 0, MAX_WEIGHT); }

// opt: 0 = the best one of the processor, 1 = C, 2 to 4 = SSE2, 5 = AVX2, 6 = AVX-512
// (if the processor has it, else the best one below). The numbers are those of MaskTools2 and Expr in AviSynth+,
// where 3 is SSE4.1 and 4 is AVX.
// ARM: 1 = C, else NEON
Cpu select_cpu(const char* name, const Arguments& args) {
  const int opt = args.get("opt", 0);
  if (opt < 0 || opt > 6)
    throw std::runtime_error(std::string(name) + ": opt must be 0 to 6");
#ifdef NEON_INTRINSICS
  return opt != 1 && args.cpu.neon ? Cpu::NEON : Cpu::C;
#else
#ifdef INTEL_INTRINSICS_AVX512
  if ((opt == 0 || opt == 6) && args.cpu.avx512)
    return Cpu::AVX512;
#endif
  if ((opt == 0 || opt >= 5) && args.cpu.avx2)
    return Cpu::AVX2;
  if (opt != 1 && args.cpu.sse2)
    return Cpu::SSE2;
  return Cpu::C;
#endif
}

// ------------------------------------------------------------
// Filters
// ------------------------------------------------------------

// The SIMD version for each plane which is processed: create(params)
using SimdFilters = std::array<std::unique_ptr<SimdRankFilter>, 3>;

template<typename Create>
SimdFilters create_simd_filters(const Filter& filter, const Params& params, Create create) {
  SimdFilters filters;
  for (int i = 0; i < filter.output().plane_count; ++i)
    if (filter.action(i) == PlaneAction::Process)
      filters[i] = create(params[i]);
  return filters;
}

// the previous, current and next frame
Sources temporal_sources(const SourcePlanes& src, int weight) {
  return Sources{ { src[CURRENT], src[PREVIOUS], src[NEXT] }, 3, weight };
}

class Quantile : public Filter {
  SimdFilters simd;

  void process_plane(int plane, const DstPlane& dst, const SourcePlanes& src, const Format& format, const PlaneParams& p) const override {
    if (simd[plane])
      simd[plane]->process(dst, src[CURRENT], src[CURRENT], format);
    else
      quantile(dst, src[CURRENT], format, p.window, p.rank);
  }

public:
  static constexpr const char* NAME = "Quantile";

  explicit Quantile(const Arguments& args) : Filter(NAME, args, read_params(args, "rank", false, 1, median_rank), false, CURRENT) {
    const Cpu cpu = select_cpu(NAME, args);
    simd = create_simd_filters(*this, params, [&](const PlaneParams& p) {
      return SimdRankFilter::create_quantile(p.window, core_bits(), p.rank, cpu);
    });
  }
};

class SmartMedian : public Filter {
  void process_plane(int, const DstPlane& dst, const SourcePlanes& src, const Format& format, const PlaneParams& p) const override {
    smart_median(dst, Sources{ { src[CURRENT] }, 1, 1 }, format, p.window, p.rank);
  }

public:
  static constexpr const char* NAME = "SmartMedian";

  explicit SmartMedian(const Arguments& args)
    : Filter(NAME, args, read_params(args, "pixels", false, 1, smart_median_pixels), false, CURRENT) {}
};

// SmartMedian on the pixels of two clips
class SmartMedian2 : public Filter {
  const int weight;

  void process_plane(int, const DstPlane& dst, const SourcePlanes& src, const Format& format, const PlaneParams& p) const override {
    smart_median(dst, Sources{ { src[CURRENT], src[SECOND] }, 2, weight }, format, p.window, p.rank);
  }

public:
  static constexpr const char* NAME = "SmartMedian2";

  explicit SmartMedian2(const Arguments& args)
    : Filter(NAME, args, read_params(args, "pixels", false, read_weight(args) + 1, smart_median_pixels), false, CURRENT),
    weight(read_weight(args)) {}
};

// SmartMedian on the pixels of the previous, current and next frame
class TemporalSmartMedian : public Filter {
  const int weight;

  void process_plane(int, const DstPlane& dst, const SourcePlanes& src, const Format& format, const PlaneParams& p) const override {
    smart_median(dst, temporal_sources(src, weight), format, p.window, p.rank);
  }

public:
  static constexpr const char* NAME = "TemporalSmartMedian";

  explicit TemporalSmartMedian(const Arguments& args)
    : Filter(NAME, args, read_params(args, "pixels", false, read_weight(args) + 2, smart_median_pixels), true, CURRENT),
    weight(read_weight(args)) {}
};

// RemoveGrainHD and TemporalRemoveGrainHD copy the plane at a negative radius as well
Params copy_at_negative_radius(Params params) {
  for (PlaneParams& p : params)
    p.window = { std::max(p.window.xradius, 0), std::max(p.window.yradius, 0) };
  return params;
}

// The pixels of the second clip 'repair' (default: the clip itself) are limited by the ones of the clip
Slot repair_slot(const Arguments& args) { return args.clips.size() > 1 ? SECOND : CURRENT; }

class RemoveGrainHD : public Filter {
  SimdFilters simd;

  void process_plane(int plane, const DstPlane& dst, const SourcePlanes& src, const Format& format, const PlaneParams& p) const override {
    if (simd[plane])
      simd[plane]->process(dst, src[base], src[CURRENT], format);
    else
      rank_limit(dst, src[base], Sources{ { src[CURRENT] }, 1, 1 }, format, p.window, p.rank, p.urank);
  }

public:
  static constexpr const char* NAME = "RemoveGrainHD";

  explicit RemoveGrainHD(const Arguments& args)
    : Filter(NAME, args, copy_at_negative_radius(read_params(args, "rank", true, 1, remove_grain_rank)), false, repair_slot(args))
  {
    const Cpu cpu = select_cpu(NAME, args);
    simd = create_simd_filters(*this, params, [&](const PlaneParams& p) {
      return SimdRankFilter::create_rank_limit(p.window, core_bits(), p.rank, p.urank, cpu);
    });
  }
};

// RemoveGrainHD, the limits are from the previous, current and next frame
class TemporalRemoveGrainHD : public Filter {
  const int weight;

  void process_plane(int, const DstPlane& dst, const SourcePlanes& src, const Format& format, const PlaneParams& p) const override {
    rank_limit(dst, src[base], temporal_sources(src, weight), format, p.window, p.rank, p.urank);
  }

  static Params read(const Arguments& args) {
    Params params = read_params(args, "rank", true, read_weight(args) + 2, remove_grain_rank);
    for (PlaneParams& p : params)
      p.rank = std::max(p.rank, 1);
    return copy_at_negative_radius(params);
  }

public:
  static constexpr const char* NAME = "TemporalRemoveGrainHD";

  explicit TemporalRemoveGrainHD(const Arguments& args) : Filter(NAME, args, read(args), true, repair_slot(args)), weight(read_weight(args)) {}
};

// The pixels of the clip are limited by their rank in the second clip
class RankRepair : public Filter {
  const bool restore_chroma;

  void process_plane(int, const DstPlane& dst, const SourcePlanes& src, const Format& format, const PlaneParams& p) const override {
    rank_repair(dst, src[CURRENT], src[SECOND], format, p.window);
  }

  // U and V are copied (radius 0) from the second clip
  static bool read_restore_chroma(const Arguments& args) { return args.get("restore_chroma", 0) != 0 && !args.clips[0].is_rgb; }

  static Params read(const Arguments& args) {
    Params params = read_windows(args);
    if (read_restore_chroma(args))
      params[1].window = params[2].window = { 0, 0 };
    return params;
  }

public:
  static constexpr const char* NAME = "RankRepair";

  explicit RankRepair(const Arguments& args) : Filter(NAME, args, read(args), false, CURRENT), restore_chroma(read_restore_chroma(args)) {}

  Slot copy_slot(int plane) const override { return restore_chroma && plane > 0 ? SECOND : CURRENT; }
};

template<typename T>
std::unique_ptr<Filter> create(const Arguments& args) { return std::make_unique<T>(args); }

} // namespace

// ------------------------------------------------------------
// The common part
// ------------------------------------------------------------

bool ClipInfo::same_format(const ClipInfo& other) const {
  return width == other.width && height == other.height && plane_count == other.plane_count && bits == other.bits &&
    is_float == other.is_float && is_planar == other.is_planar && is_rgb == other.is_rgb && has_alpha == other.has_alpha &&
    subsampling_w == other.subsampling_w && subsampling_h == other.subsampling_h;
}

std::optional<int> Arguments::find(const std::string& name) const {
  for (const auto& value : values)
    if (value.first == name)
      return value.second;
  return std::nullopt;
}

Filter::Filter(const char* name, const Arguments& args, const Params& _params, bool _temporal, Slot _base)
  : info(args.clips[0]), params(_params), has_second(args.clips.size() > 1), temporal(_temporal), base(_base)
{
  const auto error = [&](const char* text) { throw std::runtime_error(std::string(name) + ": " + text); };

  if (!info.is_planar) // AviSynth only
    error("only planar color spaces are allowed, use e.g. ConvertToYV16 or ConvertToPlanarRGB");
  if (info.is_float && info.bits != 16 && info.bits != 32)
    error("float samples must have 16 or 32 bits");
  if (!info.is_float && (info.bits < 8 || info.bits > 16)) // VapourSynth only
    error("integer samples must have 8 to 16 bits");

  for (int i = 0; i < info.plane_count; ++i)
    if (std::max(params[i].window.xradius, params[i].window.yradius) > MAX_RADIUS)
      error("radius must not be larger than 32767");

  // the output is as long as the shorter clip
  if (has_second) {
    if (!info.same_format(args.clips[1]))
      error("clips must be of equal type");
    info.num_frames = std::min(info.num_frames, args.clips[1].num_frames);
  }
  if (temporal && info.num_frames < 3)
    error("input clip too short");
}

FrameRequests Filter::requests(int n) const {
  // the temporal filters do not process the first and the last frame
  if (temporal && (n <= 0 || n >= info.num_frames - 1))
    return { { { { base, base == SECOND ? 1 : 0, n } } }, 1, true };

  FrameRequests requests{};
  const auto add = [&](Slot slot, int clip, int frame) { requests.list[requests.count++] = { slot, clip, frame }; };
  if (temporal)
    add(PREVIOUS, 0, n - 1);
  add(CURRENT, 0, n);
  if (temporal)
    add(NEXT, 0, n + 1);
  if (has_second)
    add(SECOND, 1, n);
  return requests;
}

// Radius 0: the plane is copied. Negative radius: not processed.
PlaneAction Filter::action(int plane) const {
  const Window& window = params[plane].window;
  if (window.xradius < 0 || window.yradius < 0)
    return PlaneAction::None;
  return window.xradius == 0 || window.yradius == 0 ? PlaneAction::Copy : PlaneAction::Process;
}

void Filter::process(int plane, const DstPlane& dst, const SourcePlanes& src, int width, int height) const {
  const Format format{ width, height, core_bits() };
  if (info.bits == format.bits) {
    process_plane(plane, dst, src, format, params[plane]);
    return;
  }

  // 16 bit float: the whole planes are converted, and the result back. It is exact: the filters select one of the
  // source pixels, they do not calculate new values. One allocation for all planes, the last one is the output.
  const auto has_plane = [](const SrcPlane& p) { return p.ptr != nullptr; };
  const size_t count = std::count_if(src.begin(), src.end(), has_plane) + 1;
  const ptrdiff_t pitch = ((ptrdiff_t)width * (ptrdiff_t)sizeof(float) + 63) & ~(ptrdiff_t)63;
  const size_t plane_size = (size_t)pitch * height;
  const std::unique_ptr<uint8_t[]> buffer(new uint8_t[plane_size * count]); // not initialized
  uint8_t* next = buffer.get();

  SourcePlanes float_src{};
  for (size_t i = 0; i < src.size(); ++i) {
    if (!has_plane(src[i]))
      continue;
    float_src[i] = { next, pitch };
    for (int y = 0; y < height; ++y, next += pitch) {
      const uint16_t* const s = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(src[i].ptr) + y * src[i].pitch);
      float* const d = reinterpret_cast<float*>(next);
      for (int x = 0; x < width; ++x)
        d[x] = half_to_float(s[x]);
    }
  }

  process_plane(plane, { next, pitch }, float_src, format, params[plane]);

  for (int y = 0; y < height; ++y, next += pitch) {
    const float* const s = reinterpret_cast<const float*>(next);
    uint16_t* const d = reinterpret_cast<uint16_t*>(static_cast<uint8_t*>(dst.ptr) + y * dst.pitch);
    for (int x = 0; x < width; ++x)
      d[x] = float_to_half(s[x]);
  }
}

// planar: a dummy parameter, for compatibility with old AviSynth scripts
const std::array<FilterDefinition, 7> filter_definitions = { {
  { Quantile::NAME, "c[radius]i[rank]i[radius_y]i[yradius_y]i[rank_y]i[radius_u]i[yradius_u]i[rank_u]i[radius_v]i[yradius_v]i[rank_v]i[planar]b[opt]i", create<Quantile> },
  { SmartMedian::NAME, "c[radius]i[pixels]i[radius_y]i[yradius_y]i[pixels_y]i[radius_u]i[yradius_u]i[pixels_u]i[radius_v]i[yradius_v]i[pixels_v]i[planar]b", create<SmartMedian> },
  { RemoveGrainHD::NAME, "c[repair]c[radius]i[rank]i[radius_y]i[yradius_y]i[rank_y]i[urank_y]i[radius_u]i[yradius_u]i[rank_u]i[urank_u]i[radius_v]i[yradius_v]i[rank_v]i[urank_v]i[planar]b[opt]i", create<RemoveGrainHD> },
  { TemporalRemoveGrainHD::NAME, "c[repair]c[radius]i[rank]i[radius_y]i[yradius_y]i[rank_y]i[urank_y]i[radius_u]i[yradius_u]i[rank_u]i[urank_u]i[radius_v]i[yradius_v]i[rank_v]i[urank_v]i[weight]i[planar]b", create<TemporalRemoveGrainHD> },
  { TemporalSmartMedian::NAME, "c[radius]i[pixels]i[radius_y]i[yradius_y]i[pixels_y]i[radius_u]i[yradius_u]i[pixels_u]i[radius_v]i[yradius_v]i[pixels_v]i[weight]i[planar]b", create<TemporalSmartMedian> },
  { SmartMedian2::NAME, "cc[radius]i[pixels]i[radius_y]i[yradius_y]i[pixels_y]i[radius_u]i[yradius_u]i[pixels_u]i[radius_v]i[yradius_v]i[pixels_v]i[weight]i[planar]b", create<SmartMedian2> },
  { RankRepair::NAME, "cc[radius]i[radius_y]i[yradius_y]i[radius_u]i[yradius_u]i[radius_v]i[yradius_v]i[restore_chroma]b[planar]b", create<RankRepair> },
} };

std::vector<Parameter> parse_parameters(const FilterDefinition& definition) {
  std::vector<Parameter> parameters;
  for (const char* p = definition.parameters; *p; ++p) {
    Parameter parameter{ parameters.empty() ? "clip" : "clip2", *p, false };
    if (*p == '[') {
      const char* const end = std::strchr(p, ']');
      parameter = { std::string(p + 1, end), end[1], true };
      p = end + 1;
    }
    parameters.push_back(parameter);
  }
  return parameters;
}

void copy_plane(const DstPlane& dst, const SrcPlane& src, int row_size, int height) {
  uint8_t* d = static_cast<uint8_t*>(dst.ptr);
  const uint8_t* s = static_cast<const uint8_t*>(src.ptr);
  if (dst.pitch == src.pitch && dst.pitch == row_size) {
    std::memcpy(d, s, (size_t)row_size * height);
    return;
  }
  for (int y = 0; y < height; ++y, d += dst.pitch, s += src.pitch)
    std::memcpy(d, s, row_size);
}

} // namespace rghd
