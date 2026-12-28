// RemoveGrainHD: AviSynth front end. The filters are in rghd_filter.cpp.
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

// A C plugin: the AviSynth C interface through avsc::Library, nothing is linked. One DLL works with an AviSynth built with
// any compiler. AviSynth+ 3.7.4+ (V11) calls avisynth_c_plugin_init2, older ones and classic 2.6 (LoadCPlugin)
// avisynth_c_plugin_init.

// The loader includes windows.h. Without the OLE headers: the ones of the Windows XP SDK do not compile with /permissive-
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "avisynth_c_loader.hpp" // instead of avisynth_c.h
#include "rghd_filter.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdint>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

// The AviSynth which loads the plugin: function pointers and version flags. Set once in init_plugin, then read-only.
avsc::Library lib;
// File-scope atomic: no TLS, no thread-safe local-static initialization is needed (Windows XP)
std::atomic_flag init_lock = ATOMIC_FLAG_INIT;

struct ReleaseClip { void operator()(AVS_Clip* clip) const { lib.avs_release_clip(clip); } };
struct ReleaseFrame { void operator()(AVS_VideoFrame* frame) const { lib.avs_release_video_frame(frame); } };
using ClipPtr = std::unique_ptr<AVS_Clip, ReleaseClip>;
using FramePtr = std::unique_ptr<AVS_VideoFrame, ReleaseFrame>;

// What belongs to a clip of ours: AVS_FilterInfo::user_data
struct Instance {
  std::unique_ptr<rghd::Filter> filter;
  std::vector<ClipPtr> clips; // the sources
};

constexpr int PLANES_YUV[3] = { AVS_PLANAR_Y, AVS_PLANAR_U, AVS_PLANAR_V };
constexpr int PLANES_RGB[3] = { AVS_PLANAR_G, AVS_PLANAR_B, AVS_PLANAR_R };

rghd::ClipInfo clip_info(const AVS_VideoInfo* vi) {
  rghd::ClipInfo info{};
  info.width = vi->width;
  info.height = vi->height;
  info.num_frames = vi->num_frames;
  info.is_planar = avs_is_planar(vi) != 0;
  if (!info.is_planar)
    return info;
  const int components = lib.avs_num_components(vi);
  info.plane_count = components <= 2 ? 1 : 3; // Y, YA: 1
  info.has_alpha = components == 2 || components == 4;
  info.bits = lib.avs_bits_per_component(vi);
  info.is_float = info.bits == 32 || lib.avs_is_float16(vi);
  info.is_rgb = lib.avs_is_planar_rgb(vi) || lib.avs_is_planar_rgba(vi);
  if (info.plane_count == 3 && !info.is_rgb) {
    info.subsampling_w = lib.avs_get_plane_width_subsampling(vi, AVS_PLANAR_U);
    info.subsampling_h = lib.avs_get_plane_height_subsampling(vi, AVS_PLANAR_U);
  }
  return info;
}

rghd::CpuFeatures cpu_features(AVS_ScriptEnvironment* env) {
  const int64_t flags = lib.get_cpu_flags_ex(env);
  const auto has = [flags](int64_t mask) { return (flags & mask) == mask; };
  rghd::CpuFeatures cpu{};
  // x86 and ARM use the same bits for different features
#if defined(INTEL_INTRINSICS)
  cpu.sse2 = has(AVS_CPU_SSE2);
  cpu.avx2 = has(AVS_CPUF_AVX2);
  cpu.avx512 = has(AVS_CPUF_AVX512_BASE);
#elif defined(NEON_INTRINSICS)
  cpu.neon = has(AVS_CPUF_ARM_NEON);
#else
  (void)has;
#endif
  return cpu;
}

// AviSynth keeps a copy of the text
const char* save_string(AVS_ScriptEnvironment* env, const std::string& text) {
  const char* saved = lib.avs_save_string(env, text.c_str(), -1);
  return saved ? saved : "RemoveGrainHD: error";
}

FramePtr get_source(const ClipPtr& clip, int n) {
  FramePtr frame(lib.avs_get_frame(clip.get(), n));
  if (!frame) {
    const char* error = lib.avs_clip_get_error(clip.get());
    throw std::runtime_error(error ? error : "RemoveGrainHD: no frame from the source clip");
  }
  return frame;
}

// With the frame properties of src: from AviSynth+ 3.7.1 (32 bit: 3.7.2) on
FramePtr new_frame(AVS_FilterInfo* fi, const AVS_VideoFrame* src) {
  FramePtr frame;
  if (lib.has_frame_props && lib.has_at_least_v10)
    frame.reset(lib.avs_new_video_frame_p_a(fi->env, &fi->vi, src, AVS_FRAME_ALIGN));
  else {
    frame.reset(lib.avs_new_video_frame(fi->env, &fi->vi));
    if (frame && lib.has_frame_props)
      lib.avs_copy_frame_props(fi->env, src, frame.get());
  }
  if (!frame)
    throw std::runtime_error("RemoveGrainHD: no memory for a new frame");
  return frame;
}

rghd::SrcPlane src_plane(const FramePtr& frame, int id) {
  return { lib.avs_get_read_ptr_p(frame.get(), id), lib.avs_get_pitch_p(frame.get(), id) };
}

FramePtr process_frame(AVS_FilterInfo* fi, int n) {
  const Instance& instance = *static_cast<const Instance*>(fi->user_data);
  const rghd::Filter& filter = *instance.filter;

  FramePtr src[rghd::SLOT_COUNT];
  const rghd::FrameRequests requests = filter.requests(std::clamp(n, 0, fi->vi.num_frames - 1));
  for (const rghd::FrameRequest& request : requests)
    src[request.slot] = get_source(instance.clips[request.clip], request.n);
  if (requests.unchanged)
    return std::move(src[requests.begin()->slot]);

  const FramePtr& base = src[filter.base_slot()];
  FramePtr dst = new_frame(fi, base.get());
  const auto copy = [&](const FramePtr& from, int id) {
    rghd::copy_plane({ lib.avs_get_write_ptr_p(dst.get(), id), lib.avs_get_pitch_p(dst.get(), id) }, src_plane(from, id),
      lib.avs_get_row_size_p(dst.get(), id), lib.avs_get_height_p(dst.get(), id));
  };

  const rghd::ClipInfo& info = filter.output();
  if (info.has_alpha)
    copy(base, AVS_PLANAR_A);
  for (int i = 0; i < info.plane_count; ++i) {
    const int id = (info.is_rgb ? PLANES_RGB : PLANES_YUV)[i];
    switch (filter.action(i)) {
    case rghd::PlaneAction::Process: {
      rghd::SourcePlanes planes{};
      for (const rghd::FrameRequest& request : requests)
        planes[request.slot] = src_plane(src[request.slot], id);
      filter.process(i, { lib.avs_get_write_ptr_p(dst.get(), id), lib.avs_get_pitch_p(dst.get(), id) }, planes,
        lib.avs_get_row_size_p(dst.get(), id) / (info.bits == 8 ? 1 : info.bits <= 16 ? 2 : 4), lib.avs_get_height_p(dst.get(), id));
      break;
    }
    case rghd::PlaneAction::Copy:
      copy(src[filter.copy_slot(i)], id);
      break;
    case rghd::PlaneAction::None:
      break;
    }
  }
  return dst;
}

// ------------------------------------------------------------
// Called by AviSynth: no exception may leave these functions
// ------------------------------------------------------------

AVS_VideoFrame* AVSC_CC get_frame(AVS_FilterInfo* fi, int n) {
  // before V10 AviSynth looks only at fi->error, it must be set on every failure
  try {
    return process_frame(fi, n).release();
  }
  catch (const std::exception& e) {
    fi->error = save_string(fi->env, e.what());
  }
  catch (...) {
    fi->error = "RemoveGrainHD: unknown error";
  }
  return nullptr;
}

int AVSC_CC set_cache_hints(AVS_FilterInfo*, int cachehints, int) {
  return cachehints == AVS_CACHE_GET_MTMODE ? AVS_MT_NICE_FILTER : 0;
}

void AVSC_CC free_filter(AVS_FilterInfo* fi) {
  delete static_cast<Instance*>(fi->user_data);
  fi->user_data = nullptr;
}

// user_data: the FilterDefinition
AVS_Value AVSC_CC create_filter(AVS_ScriptEnvironment* env, AVS_Value args, void* user_data) {
  const rghd::FilterDefinition& definition = *static_cast<const rghd::FilterDefinition*>(user_data);
  try {
    auto instance = std::make_unique<Instance>();
    rghd::Arguments arguments;
    arguments.cpu = cpu_features(env);
    int index = 0;
    for (const rghd::Parameter& parameter : rghd::parse_parameters(definition)) {
      const AVS_Value value = lib.avs_get_array_elt(args, index++); // belongs to args, not released
      if (!lib.avs_val_defined(value))
        continue;
      if (parameter.type == 'c') {
        instance->clips.emplace_back(lib.avs_take_clip(value, env));
        arguments.clips.push_back(clip_info(lib.avs_get_video_info(instance->clips.back().get())));
      }
      else if (parameter.type == 'b')
        arguments.values.emplace_back(parameter.name, lib.avs_get_as_bool(value) ? 1 : 0);
      else // an integer may arrive as a 64 bit value
        arguments.values.emplace_back(parameter.name, (int)std::clamp<int64_t>(lib.avs_get_as_long(value), INT_MIN, INT_MAX));
    }
    instance->filter = definition.create(arguments);

    AVS_FilterInfo* fi = nullptr;
    const ClipPtr clip(lib.avs_new_c_filter(env, &fi, lib.avs_get_array_elt(args, 0), 1)); // fi->vi: the one of the first clip
    fi->vi.num_frames = instance->filter->output().num_frames;
    fi->get_frame = get_frame;
    fi->set_cache_hints = set_cache_hints;
    fi->free_filter = free_filter;
    fi->user_data = instance.release();
    return lib.avs_new_value_clip(clip.get());
  }
  catch (const std::exception& e) {
    return avs_new_value_error(save_string(env, e.what()));
  }
  catch (...) {
    return avs_new_value_error("RemoveGrainHD: unknown error");
  }
}

const char* init_plugin(AVS_ScriptEnvironment* env, bool called_from_init2) {
  while (init_lock.test_and_set(std::memory_order_acquire)) {}
  // the AviSynth which is loading the plugin; never load one by name (another copy, or none, on POSIX)
  const bool bound = lib.loaded() || lib.bind_plugin();
  if (bound && lib.interface_version == 0)
    lib.detect_plugin_env(env, called_from_init2);
  init_lock.clear(std::memory_order_release);
  if (!bound)
    return "RemoveGrainHD: AviSynth is not loaded";

  // for every environment
  for (const rghd::FilterDefinition& definition : rghd::filter_definitions)
    lib.avs_add_function(env, definition.name, definition.parameters, create_filter, const_cast<rghd::FilterDefinition*>(&definition));
  return "RemoveGrainHD: denoisers for boxes of any size";
}

} // namespace

// AviSynth V10 and below, classic 2.6
AVSC_EXPORT const char* AVSC_CC avisynth_c_plugin_init(AVS_ScriptEnvironment* env) {
  return init_plugin(env, false);
}

// AviSynth V11+ (3.7.4+) looks for this first
AVSC_EXPORT const char* AVSC_CC avisynth_c_plugin_init2(AVS_ScriptEnvironment* env) {
  return init_plugin(env, true);
}
