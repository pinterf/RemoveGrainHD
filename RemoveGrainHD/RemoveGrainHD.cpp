// RemoveGrainHD: an Avisynth plugin for removing grain from progressive video, AviSynth front end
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

#include "avisynth.h"
#include "rghd_core.h"
#include "rghd_simd.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cstdint>
#include <memory>

using rghd::Cpu;
using rghd::DstPlane;
using rghd::Format;
using rghd::Sources;
using rghd::SimdRankFilter;
using rghd::SrcPlane;
using rghd::Window;

namespace {

constexpr int DEFAULT_RADIUS = 2;
constexpr int MAX_WEIGHT = 100;

// ------------------------------------------------------------
// Parameters
// ------------------------------------------------------------

struct PlaneParams {
  Window window;
  int rank;  // 'pixels' of the smart medians
  int urank; // RemoveGrainHD, TemporalRemoveGrainHD
};

using Params = std::array<PlaneParams, 3>;

// default rank of a window, for one value per position
using DefaultRank = int64_t(int64_t xradius, int64_t yradius);

int64_t window_size(int64_t xradius, int64_t yradius) { return (2 * xradius + 1) * (2 * yradius + 1); }

int64_t median_rank(int64_t xradius, int64_t yradius) { return (window_size(xradius, yradius) + 1) / 2; }
int64_t remove_grain_rank(int64_t xradius, int64_t yradius) { return 2 * std::min(xradius, yradius) + 1; }
int64_t smart_median_pixels(int64_t xradius, int64_t yradius) { return 4 * std::min(xradius, yradius) + 2; }

int to_int(int64_t value) { return (int)std::clamp<int64_t>(value, INT_MIN, INT_MAX); }

// Index of the parameters in the argument list. The ones of Y, U and V follow each other:
// radius_y, yradius_y, rank_y (and urank_y), radius_u, ...
struct ArgIndex {
  int radius;
  int rank;     // -1: the filter has no rank
  int radius_y;
  bool has_urank;
};

// factor: number of values per window position
Params read_params(const AVSValue& args, const ArgIndex& index, int factor, DefaultRank* default_rank) {
  const int radius = args[index.radius].AsInt(DEFAULT_RADIUS);
  const bool has_rank = index.rank >= 0;
  const int rank = has_rank ? args[index.rank].AsInt(to_int(factor * default_rank(radius, radius))) : 0;
  const int stride = 2 + (has_rank ? 1 : 0) + (index.has_urank ? 1 : 0);

  Params params{};
  int i = index.radius_y;
  for (PlaneParams& p : params) {
    const AVSValue& arg_xradius = args[i];
    const AVSValue& arg_yradius = args[i + 1];
    const int xradius = arg_xradius.AsInt(radius);
    const int yradius = arg_yradius.AsInt(xradius);
    p.window = { xradius, yradius };

    if (has_rank) {
      // an own window has its own default
      const bool own_window = arg_xradius.Defined() || arg_yradius.Defined();
      const int max_rank = to_int(factor * window_size(xradius, yradius));
      p.rank = std::min(args[i + 2].AsInt(own_window ? to_int(factor * default_rank(xradius, yradius)) : rank), max_rank);
      if (index.has_urank)
        p.urank = std::max(args[i + 3].AsInt(p.rank), 1);
      else
        p.rank = std::max(p.rank, 1);
    }
    i += stride;
  }
  return params;
}

int read_weight(const AVSValue& arg) { return std::clamp(arg.AsInt(1), 0, MAX_WEIGHT); }

// ------------------------------------------------------------
// Filters
// ------------------------------------------------------------

// The common part: format check, planes, frame properties, alpha
class RankFilter : public GenericVideoFilter {
  const std::array<int, 3> plane_ids;
  const int plane_count;
  const bool has_alpha;
  bool has_frame_props;

protected:
  const char* const name;
  const Params params;

  RankFilter(PClip _child, const char* _name, const Params& _params, IScriptEnvironment* env)
    : GenericVideoFilter(_child),
    plane_ids(vi.IsRGB() ? std::array<int, 3>{ PLANAR_G, PLANAR_B, PLANAR_R } : std::array<int, 3>{ PLANAR_Y, PLANAR_U, PLANAR_V }),
    plane_count(vi.NumComponents() <= 2 ? 1 : 3), // Y, YA: 1
    has_alpha(vi.IsYUVA() || vi.IsPlanarRGBA() || vi.NumComponents() == 2),
    name(_name), params(_params)
  {
    if (!vi.IsPlanar())
      env->ThrowError("%s: only planar color spaces are allowed, use e.g. ConvertToYV16 or ConvertToPlanarRGB", name);
    if (vi.IsFloat16()) // it has 16 bits per component as well
      env->ThrowError("%s: 16 bit float is not supported, use 32 bit float", name);

    has_frame_props = true;
    try { env->CheckVersion(8); }
    catch (const AvisynthError&) { has_frame_props = false; }
  }

  // The second clip must have the same format; the output is as long as the shorter one
  void check_second_clip(const PClip& clip, IScriptEnvironment* env) {
    // the order of U and V (YV12, I420) does not matter
    constexpr int UV_ORDER = VideoInfo::CS_VPlaneFirst | VideoInfo::CS_UPlaneFirst;
    const VideoInfo& vi2 = clip->GetVideoInfo();
    if (vi.width != vi2.width || vi.height != vi2.height || (vi.pixel_type | UV_ORDER) != (vi2.pixel_type | UV_ORDER))
      env->ThrowError("%s: clips must be of equal type", name);
    vi.num_frames = std::min(vi.num_frames, vi2.num_frames);
  }

  void check_temporal(IScriptEnvironment* env) const {
    if (vi.num_frames < 3)
      env->ThrowError("%s: input clip too short", name);
  }

  // opt: 0 = the best one of the processor, 1 = C, 2 to 4 = SSE2, 5 = AVX2, 6 = AVX-512
  // (if the processor has it, else the best one below). The numbers are those of MaskTools2 and Expr in AviSynth+,
  // where 3 is SSE4.1 and 4 is AVX.
  // ARM: 1 = C, else NEON
  Cpu select_cpu(int opt, IScriptEnvironment* env) const {
    if (opt < 0 || opt > 6)
      env->ThrowError("%s: opt must be 0 to 6", name);
    const int flags = env->GetCPUFlags();
#ifdef NEON_INTRINSICS
    // other processors use the same bits for other features
    return opt != 1 && (flags & CPUF_ARM_NEON) ? Cpu::NEON : Cpu::C;
#else
#ifdef INTEL_INTRINSICS_AVX512
    if ((opt == 0 || opt == 6) && (flags & CPUF_AVX512_BASE) == CPUF_AVX512_BASE)
      return Cpu::AVX512;
#endif
    if ((opt == 0 || opt >= 5) && (flags & CPUF_AVX2))
      return Cpu::AVX2;
    if (opt != 1 && (flags & CPUF_SSE2))
      return Cpu::SSE2;
    return Cpu::C;
#endif
  }

  // The SIMD version for each plane which has a window: create(params)
  using SimdFilters = std::array<std::unique_ptr<SimdRankFilter>, 3>;

  template<typename Create>
  SimdFilters create_simd_filters(Create create) const {
    SimdFilters filters;
    for (int i = 0; i < plane_count; ++i)
      if (params[i].window.xradius > 0 && params[i].window.yradius > 0)
        filters[i] = create(params[i]);
    return filters;
  }

  // The temporal filters do not process the first and the last frame
  bool has_neighbours(int n) const { return n > 0 && n < vi.num_frames - 1; }

  // New frame with the frame properties and the alpha plane of src
  PVideoFrame new_frame(PVideoFrame& src, IScriptEnvironment* env) const {
    PVideoFrame dst = has_frame_props ? env->NewVideoFrameP(vi, &src) : env->NewVideoFrame(vi);
    if (has_alpha)
      copy_plane(dst, src, PLANAR_A, env);
    return dst;
  }

  SrcPlane src_plane(const PVideoFrame& frame, int i) const {
    return { frame->GetReadPtr(plane_ids[i]), frame->GetPitch(plane_ids[i]) };
  }

  // Calls process(i, dst, format, params) for each plane which has a window.
  // Radius 0: the plane is copied from base(i). Negative radius: the plane is not processed, its content is undefined.
  template<typename Base, typename Process>
  void for_each_plane(PVideoFrame& dst, IScriptEnvironment* env, Base base, Process process) const {
    for (int i = 0; i < plane_count; ++i) {
      const int id = plane_ids[i];
      const Window& window = params[i].window;
      if (window.xradius < 0 || window.yradius < 0)
        continue;
      if (window.xradius == 0 || window.yradius == 0)
        copy_plane(dst, base(i), id, env);
      else
        process(i, DstPlane{ dst->GetWritePtr(id), dst->GetPitch(id) },
          Format{ dst->GetRowSize(id) / vi.ComponentSize(), dst->GetHeight(id), vi.BitsPerComponent() }, params[i]);
    }
  }

private:
  static void copy_plane(PVideoFrame& dst, const PVideoFrame& src, int id, IScriptEnvironment* env) {
    env->BitBlt(dst->GetWritePtr(id), dst->GetPitch(id), src->GetReadPtr(id), src->GetPitch(id), src->GetRowSize(id), src->GetHeight(id));
  }

public:
  int __stdcall SetCacheHints(int cachehints, int) override {
    return cachehints == CACHE_GET_MTMODE ? MT_NICE_FILTER : 0;
  }
};

class Quantile : public RankFilter {
  SimdFilters simd;

public:
  Quantile(PClip _child, const Params& _params, int opt, IScriptEnvironment* env) : RankFilter(_child, "Quantile", _params, env) {
    const Cpu cpu = select_cpu(opt, env);
    simd = create_simd_filters([&](const PlaneParams& p) {
      return SimdRankFilter::create_quantile(p.window, vi.BitsPerComponent(), p.rank, cpu);
    });
  }

  PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override {
    PVideoFrame src = child->GetFrame(n, env);
    PVideoFrame dst = new_frame(src, env);
    for_each_plane(dst, env, [&](int) { return src; },
      [&](int i, const DstPlane& d, const Format& format, const PlaneParams& p) {
        const SrcPlane s = src_plane(src, i);
        if (simd[i])
          simd[i]->process(d, s, s, format);
        else
          rghd::quantile(d, s, format, p.window, p.rank);
      });
    return dst;
  }

  static AVSValue __cdecl Create(AVSValue args, void*, IScriptEnvironment* env) {
    enum { CLIP, RADIUS, RANK, RADIUS_Y, OPT = RADIUS_Y + 10 };
    return new Quantile(args[CLIP].AsClip(), read_params(args, { RADIUS, RANK, RADIUS_Y, false }, 1, median_rank), args[OPT].AsInt(0), env);
  }
};

class SmartMedian : public RankFilter {
public:
  SmartMedian(PClip _child, const Params& _params, IScriptEnvironment* env) : RankFilter(_child, "SmartMedian", _params, env) {}

  PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override {
    PVideoFrame src = child->GetFrame(n, env);
    PVideoFrame dst = new_frame(src, env);
    for_each_plane(dst, env, [&](int) { return src; },
      [&](int i, const DstPlane& d, const Format& format, const PlaneParams& p) {
        rghd::smart_median(d, Sources{ { src_plane(src, i) }, 1, 1 }, format, p.window, p.rank);
      });
    return dst;
  }

  static AVSValue __cdecl Create(AVSValue args, void*, IScriptEnvironment* env) {
    enum { CLIP, RADIUS, PIXELS, RADIUS_Y };
    return new SmartMedian(args[CLIP].AsClip(), read_params(args, { RADIUS, PIXELS, RADIUS_Y, false }, 1, smart_median_pixels), env);
  }
};

// SmartMedian on the pixels of two clips
class SmartMedian2 : public RankFilter {
  PClip child2;
  const int weight;

public:
  SmartMedian2(PClip _child, PClip _child2, const Params& _params, int _weight, IScriptEnvironment* env)
    : RankFilter(_child, "SmartMedian2", _params, env), child2(_child2), weight(_weight)
  {
    check_second_clip(child2, env);
  }

  PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override {
    PVideoFrame src2 = child2->GetFrame(n, env);
    PVideoFrame src = child->GetFrame(n, env);
    PVideoFrame dst = new_frame(src, env);
    for_each_plane(dst, env, [&](int) { return src; },
      [&](int i, const DstPlane& d, const Format& format, const PlaneParams& p) {
        rghd::smart_median(d, Sources{ { src_plane(src, i), src_plane(src2, i) }, 2, weight }, format, p.window, p.rank);
      });
    return dst;
  }

  static AVSValue __cdecl Create(AVSValue args, void*, IScriptEnvironment* env) {
    enum { CLIP, CLIP2, RADIUS, PIXELS, RADIUS_Y, WEIGHT = RADIUS_Y + 9 };
    const int weight = read_weight(args[WEIGHT]);
    const Params params = read_params(args, { RADIUS, PIXELS, RADIUS_Y, false }, weight + 1, smart_median_pixels);
    return new SmartMedian2(args[CLIP].AsClip(), args[CLIP2].AsClip(), params, weight, env);
  }
};

// SmartMedian on the pixels of the previous, current and next frame
class TemporalSmartMedian : public RankFilter {
  const int weight;

public:
  TemporalSmartMedian(PClip _child, const Params& _params, int _weight, IScriptEnvironment* env)
    : RankFilter(_child, "TemporalSmartMedian", _params, env), weight(_weight)
  {
    check_temporal(env);
  }

  PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override {
    if (!has_neighbours(n))
      return child->GetFrame(n, env);
    PVideoFrame prev = child->GetFrame(n - 1, env);
    PVideoFrame src = child->GetFrame(n, env);
    PVideoFrame next = child->GetFrame(n + 1, env);
    PVideoFrame dst = new_frame(src, env);
    for_each_plane(dst, env, [&](int) { return src; },
      [&](int i, const DstPlane& d, const Format& format, const PlaneParams& p) {
        const Sources sources{ { src_plane(src, i), src_plane(prev, i), src_plane(next, i) }, 3, weight };
        rghd::smart_median(d, sources, format, p.window, p.rank);
      });
    return dst;
  }

  static AVSValue __cdecl Create(AVSValue args, void*, IScriptEnvironment* env) {
    enum { CLIP, RADIUS, PIXELS, RADIUS_Y, WEIGHT = RADIUS_Y + 9 };
    const int weight = read_weight(args[WEIGHT]);
    const Params params = read_params(args, { RADIUS, PIXELS, RADIUS_Y, false }, weight + 2, smart_median_pixels);
    return new TemporalSmartMedian(args[CLIP].AsClip(), params, weight, env);
  }
};

// RemoveGrainHD and TemporalRemoveGrainHD copy the plane at a negative radius as well
Params copy_at_negative_radius(Params params) {
  for (PlaneParams& p : params)
    p.window = { std::max(p.window.xradius, 0), std::max(p.window.yradius, 0) };
  return params;
}

// The pixels of 'repair' (default: the clip itself) are limited by the ones of the clip
class RemoveGrainHD : public RankFilter {
  PClip repair;
  SimdFilters simd;

public:
  RemoveGrainHD(PClip _child, PClip _repair, const Params& _params, int opt, IScriptEnvironment* env)
    : RankFilter(_child, "RemoveGrainHD", copy_at_negative_radius(_params), env), repair(_repair)
  {
    check_second_clip(repair, env);
    const Cpu cpu = select_cpu(opt, env);
    simd = create_simd_filters([&](const PlaneParams& p) {
      return SimdRankFilter::create_rank_limit(p.window, vi.BitsPerComponent(), p.rank, p.urank, cpu);
    });
  }

  PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override {
    PVideoFrame center = repair->GetFrame(n, env);
    PVideoFrame src = child->GetFrame(n, env);
    PVideoFrame dst = new_frame(center, env);
    for_each_plane(dst, env, [&](int) { return center; },
      [&](int i, const DstPlane& d, const Format& format, const PlaneParams& p) {
        const SrcPlane c = src_plane(center, i), s = src_plane(src, i);
        if (simd[i])
          simd[i]->process(d, c, s, format);
        else
          rghd::rank_limit(d, c, Sources{ { s }, 1, 1 }, format, p.window, p.rank, p.urank);
      });
    return dst;
  }

  static AVSValue __cdecl Create(AVSValue args, void*, IScriptEnvironment* env) {
    enum { CLIP, REPAIR, RADIUS, RANK, RADIUS_Y, OPT = RADIUS_Y + 13 };
    const PClip clip = args[CLIP].AsClip();
    const PClip repair = args[REPAIR].Defined() ? args[REPAIR].AsClip() : clip;
    return new RemoveGrainHD(clip, repair, read_params(args, { RADIUS, RANK, RADIUS_Y, true }, 1, remove_grain_rank), args[OPT].AsInt(0), env);
  }
};

// RemoveGrainHD, the limits are from the previous, current and next frame
class TemporalRemoveGrainHD : public RankFilter {
  PClip repair;
  const int weight;

public:
  TemporalRemoveGrainHD(PClip _child, PClip _repair, const Params& _params, int _weight, IScriptEnvironment* env)
    : RankFilter(_child, "TemporalRemoveGrainHD", copy_at_negative_radius(_params), env), repair(_repair), weight(_weight)
  {
    check_second_clip(repair, env);
    check_temporal(env);
  }

  PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override {
    PVideoFrame center = repair->GetFrame(n, env);
    if (!has_neighbours(n))
      return center;
    PVideoFrame prev = child->GetFrame(n - 1, env);
    PVideoFrame src = child->GetFrame(n, env);
    PVideoFrame next = child->GetFrame(n + 1, env);
    PVideoFrame dst = new_frame(center, env);
    for_each_plane(dst, env, [&](int) { return center; },
      [&](int i, const DstPlane& d, const Format& format, const PlaneParams& p) {
        const Sources sources{ { src_plane(src, i), src_plane(prev, i), src_plane(next, i) }, 3, weight };
        rghd::rank_limit(d, src_plane(center, i), sources, format, p.window, p.rank, p.urank);
      });
    return dst;
  }

  static AVSValue __cdecl Create(AVSValue args, void*, IScriptEnvironment* env) {
    enum { CLIP, REPAIR, RADIUS, RANK, RADIUS_Y, WEIGHT = RADIUS_Y + 12 };
    const PClip clip = args[CLIP].AsClip();
    const PClip repair = args[REPAIR].Defined() ? args[REPAIR].AsClip() : clip;
    const int weight = read_weight(args[WEIGHT]);
    Params params = read_params(args, { RADIUS, RANK, RADIUS_Y, true }, weight + 2, remove_grain_rank);
    for (PlaneParams& p : params)
      p.rank = std::max(p.rank, 1);
    return new TemporalRemoveGrainHD(clip, repair, params, weight, env);
  }
};

// The pixels of the clip are limited by their rank in the second clip
class RankRepair : public RankFilter {
  PClip child2;
  const bool restore_chroma;

  // restore_chroma: U and V are copied (radius 0) from the second clip
  static Params chroma_copy(Params params, bool restore_chroma) {
    if (restore_chroma)
      params[1].window = params[2].window = { 0, 0 };
    return params;
  }

public:
  RankRepair(PClip _child, PClip _child2, const Params& _params, bool _restore_chroma, IScriptEnvironment* env)
    : RankFilter(_child, "RankRepair", chroma_copy(_params, _restore_chroma), env), child2(_child2), restore_chroma(_restore_chroma)
  {
    check_second_clip(child2, env);
  }

  PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override {
    PVideoFrame ref = child2->GetFrame(n, env);
    PVideoFrame src = child->GetFrame(n, env);
    PVideoFrame dst = new_frame(src, env);
    for_each_plane(dst, env, [&](int i) { return restore_chroma && i > 0 ? ref : src; },
      [&](int i, const DstPlane& d, const Format& format, const PlaneParams& p) {
        rghd::rank_repair(d, src_plane(src, i), src_plane(ref, i), format, p.window);
      });
    return dst;
  }

  static AVSValue __cdecl Create(AVSValue args, void*, IScriptEnvironment* env) {
    enum { CLIP, CLIP2, RADIUS, RADIUS_Y, RESTORE_CHROMA = RADIUS_Y + 6 };
    const PClip clip = args[CLIP].AsClip();
    const bool restore_chroma = args[RESTORE_CHROMA].AsBool(false) && !clip->GetVideoInfo().IsRGB();
    return new RankRepair(clip, args[CLIP2].AsClip(), read_params(args, { RADIUS, -1, RADIUS_Y, false }, 1, nullptr), restore_chroma, env);
  }
};

} // namespace

const AVS_Linkage* AVS_linkage = nullptr;

extern "C" __declspec(dllexport) const char* __stdcall AvisynthPluginInit3(IScriptEnvironment* env, const AVS_Linkage* const vectors) {
  AVS_linkage = vectors;
  // planar: a dummy parameter, for compatibility
  env->AddFunction("Quantile", "c[radius]i[rank]i[radius_y]i[yradius_y]i[rank_y]i[radius_u]i[yradius_u]i[rank_u]i[radius_v]i[yradius_v]i[rank_v]i[planar]b[opt]i", Quantile::Create, nullptr);
  env->AddFunction("SmartMedian", "c[radius]i[pixels]i[radius_y]i[yradius_y]i[pixels_y]i[radius_u]i[yradius_u]i[pixels_u]i[radius_v]i[yradius_v]i[pixels_v]i[planar]b", SmartMedian::Create, nullptr);
  env->AddFunction("RemoveGrainHD", "c[repair]c[radius]i[rank]i[radius_y]i[yradius_y]i[rank_y]i[urank_y]i[radius_u]i[yradius_u]i[rank_u]i[urank_u]i[radius_v]i[yradius_v]i[rank_v]i[urank_v]i[planar]b[opt]i", RemoveGrainHD::Create, nullptr);
  env->AddFunction("TemporalRemoveGrainHD", "c[repair]c[radius]i[rank]i[radius_y]i[yradius_y]i[rank_y]i[urank_y]i[radius_u]i[yradius_u]i[rank_u]i[urank_u]i[radius_v]i[yradius_v]i[rank_v]i[urank_v]i[weight]i[planar]b", TemporalRemoveGrainHD::Create, nullptr);
  env->AddFunction("TemporalSmartMedian", "c[radius]i[pixels]i[radius_y]i[yradius_y]i[pixels_y]i[radius_u]i[yradius_u]i[pixels_u]i[radius_v]i[yradius_v]i[pixels_v]i[weight]i[planar]b", TemporalSmartMedian::Create, nullptr);
  env->AddFunction("SmartMedian2", "cc[radius]i[pixels]i[radius_y]i[yradius_y]i[pixels_y]i[radius_u]i[yradius_u]i[pixels_u]i[radius_v]i[yradius_v]i[pixels_v]i[weight]i[planar]b", SmartMedian2::Create, nullptr);
  env->AddFunction("RankRepair", "cc[radius]i[radius_y]i[yradius_y]i[radius_u]i[yradius_u]i[radius_v]i[yradius_v]i[restore_chroma]b[planar]b", RankRepair::Create, nullptr);
  return nullptr;
}
