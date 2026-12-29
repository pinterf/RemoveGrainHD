// RemoveGrainHD VapourSynth test: the built plugin in a real VapourSynth, its output compared to the one in AviSynth+.
//
//   vs_test <plugin file> [rounds]
//
// The program is a small host of both. It loads AviSynth+ and VapourSynth (R55 or newer, API 4) at run time, the same
// plugin file into both, and gives the same noise to the filters. Checked with random formats and parameters:
// - every plane is the same as in AviSynth+ (plugin_test checks that one)
// - 16 bit float: also the same as the 32 bit float output for the same values. AviSynth+ has the format from interface V15 on
// - the frame properties come from the clip which is filtered
// - wrong parameters end in an error message
// Exit code: 0 if everything is right.
//
// Only C interfaces are used: any compiler can be used, whatever AviSynth+ and VapourSynth were built with.

#define NOMINMAX
#include <avisynth_c_loader.hpp>
#include <vapoursynth/VapourSynth4.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>
#include <random>
#include <string>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <dlfcn.h>
#endif

namespace {

avsc::Library avs;
AVS_ScriptEnvironment* env = nullptr;
const VSAPI* vsapi = nullptr;
VSCore* core = nullptr;

std::mt19937 rng(4711);
int random_int(int min, int max) { return min + (int)(rng() % (uint32_t)(max - min + 1)); }

constexpr int FRAMES = 6;

struct Format {
  const char* name; // AviSynth
  VSColorFamily family;
  int bits, sub_w, sub_h;
  VSSampleType type = stInteger;
  const char* as_float = nullptr; // 16 bit float: the name of the format with 32 bits
};

const Format formats[] = {
  { "Y8", cfGray, 8, 0, 0 }, { "YV12", cfYUV, 8, 1, 1 }, { "YV411", cfYUV, 8, 2, 0 }, { "YV16", cfYUV, 8, 1, 0 },
  { "YV24", cfYUV, 8, 0, 0 }, { "RGBP8", cfRGB, 8, 0, 0 }, { "Y10", cfGray, 10, 0, 0 }, { "YUV420P10", cfYUV, 10, 1, 1 },
  { "YUV422P12", cfYUV, 12, 1, 0 }, { "RGBP14", cfRGB, 14, 0, 0 }, { "YUV420P16", cfYUV, 16, 1, 1 }, { "RGBP16", cfRGB, 16, 0, 0 },
  { "Y32", cfGray, 32, 0, 0, stFloat }, { "YUV420PS", cfYUV, 32, 1, 1, stFloat }, { "YUV444PS", cfYUV, 32, 0, 0, stFloat },
  { "RGBPS", cfRGB, 32, 0, 0, stFloat },
  // the last ones: 16 bit float
  { "YH", cfGray, 16, 0, 0, stFloat, "Y32" }, { "YUV420PH", cfYUV, 16, 1, 1, stFloat, "YUV420PS" },
  { "YUV444PH", cfYUV, 16, 0, 0, stFloat, "YUV444PS" }, { "RGBPH", cfRGB, 16, 0, 0, stFloat, "RGBPS" },
};
constexpr int HALF_FORMATS = 4;

// 16 bit float, calculated from the definition of the format, not with the code of the plugin
float half_value(uint16_t half) {
  const int exponent = half >> 10 & 31, mantissa = half & 1023;
  const double value = exponent ? std::ldexp(1024 + mantissa, exponent - 25) : std::ldexp(mantissa, -24);
  return (float)(half & 0x8000 ? -value : value);
}
uint16_t nearest_half(double value) {
  const double v = std::fabs(value);
  const int exponent = v < std::ldexp(1, -14) ? -14 : std::ilogb(v);
  const int mantissa = (int)std::nearbyint(std::ldexp(v, 10 - exponent)); // 2048: carries into the exponent
  return (uint16_t)((std::signbit(value) ? 0x8000 : 0) + (exponent + 14) * 1024 + mantissa);
}

struct Source {
  Format format;
  int width, height, frames;
  uint32_t seed;
  bool half_values = false; // 32 bit float, but only values which 16 bit float has
  int planes() const { return format.family == cfGray ? 1 : 3; }
  int bytes() const { return format.bits == 8 ? 1 : format.bits <= 16 ? 2 : 4; }
  int plane_width(int i) const { return width >> (i ? format.sub_w : 0); }
  int plane_height(int i) const { return height >> (i ? format.sub_h : 0); }
};

// plane: 0, 1, 2 = Y, U, V or G, B, R
int avs_plane(const Source& s, int i) {
  static const int yuv[] = { AVS_PLANAR_Y, AVS_PLANAR_U, AVS_PLANAR_V }, rgb[] = { AVS_PLANAR_G, AVS_PLANAR_B, AVS_PLANAR_R };
  return (s.format.family == cfRGB ? rgb : yuv)[i];
}
int vs_plane(const Source& s, int i) { return s.format.family == cfRGB ? (i + 1) % 3 : i; }

// a gradient with noise and some outliers
void fill(const Source& s, int n, int plane, uint8_t* row, ptrdiff_t pitch) {
  std::mt19937 noise(s.seed * 1000 + (uint32_t)n * 10 + (uint32_t)plane);
  for (int y = 0; y < s.plane_height(plane); ++y, row += pitch)
    for (int x = 0; x < s.plane_width(plane); ++x) {
      const uint32_t r = noise();
      const int v = r % 16 == 0 ? (int)(r >> 16) : std::clamp(x * 600 + y * 400 + (int)(r >> 16) % 12000, 0, 65535);
      if (s.bytes() == 1)
        row[x] = (uint8_t)(v >> 8);
      else if (s.format.type == stInteger)
        reinterpret_cast<uint16_t*>(row)[x] = (uint16_t)(v >> (16 - s.format.bits));
      else {
        float value = (float)(v - 16384) / 32768.0f;
        if (r % 64 == 1) // tiny ones: denormal in 16 bits
          value /= 65536.0f;
        if (s.bytes() == 2)
          reinterpret_cast<uint16_t*>(row)[x] = nearest_half(value);
        else
          reinterpret_cast<float*>(row)[x] = s.half_values ? half_value(nearest_half(value)) : value;
      }
    }
}

using Bytes = std::vector<uint8_t>;

Bytes plane_bytes(const Source& s, int plane, const uint8_t* row, ptrdiff_t pitch) {
  Bytes bytes;
  for (int y = 0; y < s.plane_height(plane); ++y, row += pitch)
    bytes.insert(bytes.end(), row, row + s.plane_width(plane) * s.bytes());
  return bytes;
}

// the 32 bit float output in 16 bits
Bytes to_half(const Bytes& bytes) {
  Bytes result(bytes.size() / 2);
  for (size_t i = 0; i < bytes.size() / 4; ++i) {
    float value;
    memcpy(&value, &bytes[i * 4], 4);
    const uint16_t half = nearest_half(value);
    memcpy(&result[i * 2], &half, 2);
  }
  return result;
}

// ---- AviSynth ----

AVS_VideoFrame* AVSC_CC avs_source_frame(AVS_FilterInfo* fi, int n) {
  const Source& s = *static_cast<const Source*>(fi->user_data);
  AVS_VideoFrame* frame = avs.avs_new_video_frame(fi->env, &fi->vi);
  for (int i = 0; i < s.planes(); ++i)
    fill(s, std::clamp(n, 0, s.frames - 1), i, avs.avs_get_write_ptr_p(frame, avs_plane(s, i)), avs.avs_get_pitch_p(frame, avs_plane(s, i)));
  return frame;
}
void AVSC_CC avs_source_free(AVS_FilterInfo* fi) { delete static_cast<Source*>(fi->user_data); }

AVS_Value avs_eval(const std::string& script) {
  return avs.avs_invoke(env, "Eval", avs_new_value_string(avs.avs_save_string(env, script.c_str(), -1)), nullptr);
}

void avs_set_source(const char* name, const Source& s) {
  AVS_Value blank = avs_eval("BlankClip(length=" + std::to_string(s.frames) + ", width=" + std::to_string(s.width) + ", height=" +
    std::to_string(s.height) + ", pixel_type=\"" + s.format.name + "\")");
  AVS_FilterInfo* fi = nullptr;
  AVS_Clip* clip = avs.avs_new_c_filter(env, &fi, blank, 1);
  fi->get_frame = avs_source_frame;
  fi->free_filter = avs_source_free;
  fi->user_data = new Source(s);
  AVS_Value value = avs.avs_new_value_clip(clip);
  avs.avs_set_var(env, name, value);
  avs.avs_release_value(value);
  avs.avs_release_clip(clip);
  avs.avs_release_value(blank);
}

// ---- VapourSynth ----

struct VsSource { Source source; VSVideoInfo vi; };

const VSFrame* VS_CC vs_source_frame(int n, int activation, void* data, void**, VSFrameContext*, VSCore* c, const VSAPI* api) {
  if (activation != arInitial)
    return nullptr;
  const VsSource& v = *static_cast<const VsSource*>(data);
  VSFrame* frame = api->newVideoFrame(&v.vi.format, v.vi.width, v.vi.height, nullptr, c);
  for (int i = 0; i < v.source.planes(); ++i) {
    const int plane = vs_plane(v.source, i);
    fill(v.source, n, i, api->getWritePtr(frame, plane), api->getStride(frame, plane));
  }
  api->mapSetInt(api->getFramePropertiesRW(frame), "_Test", v.source.seed * 100 + n, maReplace);
  return frame;
}
void VS_CC vs_source_free(void* data, VSCore*, const VSAPI*) { delete static_cast<VsSource*>(data); }

VSNode* vs_source(const Source& s) {
  auto* v = new VsSource{ s, {} };
  vsapi->queryVideoFormat(&v->vi.format, s.format.family, s.format.type, s.format.bits, s.format.sub_w, s.format.sub_h, core);
  v->vi.fpsNum = 25;
  v->vi.fpsDen = 1;
  v->vi.width = s.width;
  v->vi.height = s.height;
  v->vi.numFrames = s.frames;
  return vsapi->createVideoFilter2("Noise", &v->vi, vs_source_frame, vs_source_free, fmParallel, nullptr, 0, v, core);
}

using Values = std::vector<std::pair<std::string, int>>;

// The filter, or nullptr and the error text. repair: the name of the second clip, nullptr: there is none
VSNode* vs_call(const char* filter, VSNode* a, const char* second_name, VSNode* b, const Values& values, std::string& error) {
  VSMap* args = vsapi->createMap();
  vsapi->mapSetNode(args, "clip", a, maReplace);
  if (second_name)
    vsapi->mapSetNode(args, second_name, b, maReplace);
  for (const auto& value : values)
    vsapi->mapSetInt(args, value.first.c_str(), value.second, maReplace);
  VSMap* result = vsapi->invoke(vsapi->getPluginByNamespace("removegrainhd", core), filter, args);
  vsapi->freeMap(args);
  const char* text = vsapi->mapGetError(result);
  error = text ? text : "";
  VSNode* node = text ? nullptr : vsapi->mapGetNode(result, "clip", 0, nullptr);
  vsapi->freeMap(result);
  return node;
}

// All frames of a clip, requested at the same time: the filter runs in many threads
struct AllFrames {
  std::vector<const VSFrame*> frames;
  std::string error;
  int missing;
  std::mutex mutex;
  std::condition_variable done;

  explicit AllFrames(VSNode* node) : frames(vsapi->getVideoInfo(node)->numFrames), missing((int)frames.size()) {
    for (int n = 0; n < (int)frames.size(); ++n)
      vsapi->getFrameAsync(n, node, finished, this);
    std::unique_lock<std::mutex> lock(mutex);
    done.wait(lock, [this] { return missing == 0; });
  }
  ~AllFrames() {
    for (const VSFrame* frame : frames)
      vsapi->freeFrame(frame);
  }

  static void VS_CC finished(void* data, const VSFrame* frame, int n, VSNode*, const char* message) {
    AllFrames& all = *static_cast<AllFrames*>(data);
    const std::lock_guard<std::mutex> lock(all.mutex);
    all.frames[n] = frame;
    if (!frame)
      all.error = message ? message : "";
    if (--all.missing == 0)
      all.done.notify_one();
  }
};

int bad = 0;

void report(const std::string& what, const std::string& call) {
  if (++bad <= 10)
    printf("  %s: %s\n", what.c_str(), call.c_str());
}

Values random_values(const char* rank_name, bool urank, bool weight) {
  Values v;
  if (random_int(0, 3))
    v.emplace_back("radius", random_int(1, 6));
  if (rank_name && random_int(0, 2) == 0)
    v.emplace_back(rank_name, random_int(1, 60));
  for (const char* suffix : { "_y", "_u", "_v" }) {
    if (random_int(0, 2) == 0)
      v.emplace_back(std::string("radius") + suffix, random_int(-1, 5));
    if (random_int(0, 3) == 0)
      v.emplace_back(std::string("yradius") + suffix, random_int(-1, 5));
    if (rank_name && random_int(0, 2) == 0)
      v.emplace_back(std::string(rank_name) + suffix, random_int(-3, 60));
    if (urank && random_int(0, 2) == 0)
      v.emplace_back(std::string("urank") + suffix, random_int(1, 60));
  }
  if (weight && random_int(0, 1))
    v.emplace_back("weight", random_int(0, 5));
  return v;
}

int value_of(const Values& values, const std::string& name, int default_value) {
  for (const auto& value : values)
    if (value.first == name)
      return value.second;
  return default_value;
}

void test_filters(int rounds) {
  const char* const names[] = { "Quantile", "RemoveGrainHD", "SmartMedian", "TemporalRemoveGrainHD", "TemporalSmartMedian",
    "SmartMedian2", "RankRepair" };
  int outputs[std::size(names)] = {}, processed = 0, undefined = 0, halves = 0;
  const int format_count = (int)std::size(formats) - (avs.has_at_least_v15 ? 0 : HALF_FORMATS);

  for (int round = 0; round < rounds; ++round) {
    const Format& format = formats[random_int(0, format_count - 1)];
    Source a{ format, random_int(4, 60) * 4, random_int(8, 60) * 2, FRAMES, (uint32_t)(rng() % 1000) };
    Source b = a;
    b.seed += 1000;
    b.frames -= random_int(0, 1); // the output is as long as the shorter clip

    const int filter = random_int(0, (int)std::size(names) - 1);
    const bool rank_limit = filter == 1 || filter == 3, temporal = filter == 3 || filter == 4;
    const char* const second = filter >= 5 ? "clip2" : rank_limit && random_int(0, 1) ? "repair" : nullptr;
    Values values = random_values(filter == 0 || rank_limit ? "rank" : filter == 6 ? nullptr : "pixels", rank_limit, temporal || filter == 5);
    const bool restore_chroma = filter == 6 && random_int(0, 1);

    // AviSynth
    std::string call = std::string(names[filter]) + "(a";
    if (second)
      call += filter >= 5 ? ", b" : ", repair=b";
    for (const auto& value : values)
      call += ", " + value.first + "=" + std::to_string(value.second);
    if (restore_chroma)
      call += ", restore_chroma=true";
    call += ")";
    if (restore_chroma)
      values.emplace_back("restore_chroma", 1);
    const std::string text = std::string(format.name) + " " + std::to_string(a.width) + "x" + std::to_string(a.height) + " " + call;
    avs_set_source("a", a);
    avs_set_source("b", b);
    AVS_Value value = avs_eval(call);
    if (!avs.avs_val_is_clip(value)) {
      report("AviSynth error", text);
      continue;
    }
    AVS_Clip* clip = avs.avs_take_clip(value, env);

    // 16 bit float: the same values and the same filter in 32 bits
    AVS_Clip* float_clip = nullptr;
    Source float_a = a;
    if (format.as_float) {
      float_a.format.name = format.as_float;
      float_a.format.bits = 32;
      float_a.half_values = true;
      Source float_b = float_a;
      float_b.seed = b.seed;
      float_b.frames = b.frames;
      avs_set_source("a", float_a);
      avs_set_source("b", float_b);
      AVS_Value float_value = avs_eval(call);
      if (avs.avs_val_is_clip(float_value))
        float_clip = avs.avs_take_clip(float_value, env);
      else
        report("AviSynth error, 32 bit float", text);
      avs.avs_release_value(float_value);
    }

    // VapourSynth
    VSNode* node_a = vs_source(a);
    VSNode* node_b = vs_source(b);
    std::string error;
    VSNode* node = vs_call(names[filter], node_a, second, node_b, values, error);
    if (!node)
      report(error, text);
    else {
      const int frames = vsapi->getVideoInfo(node)->numFrames;
      if (frames != avs.avs_get_video_info(clip)->num_frames)
        report("another number of frames", text);
      const AllFrames all(node);
      for (int n = 0; n < frames; ++n) {
        const VSFrame* frame = all.frames[n];
        AVS_VideoFrame* expected = avs.avs_get_frame(clip, n);
        AVS_VideoFrame* float_frame = float_clip ? avs.avs_get_frame(float_clip, n) : nullptr;
        if (!frame || !expected)
          report("no frame " + all.error, text);
        else {
          const int seed = (int)(rank_limit && second ? b.seed : a.seed);
          if (vsapi->mapGetInt(vsapi->getFramePropertiesRO(frame), "_Test", 0, nullptr) != seed * 100 + n)
            report("wrong frame properties", text);
          for (int i = 0; i < a.planes(); ++i) {
            const std::string suffix = i == 0 ? "_y" : i == 1 ? "_u" : "_v";
            const int xradius = value_of(values, "radius" + suffix, value_of(values, "radius", 2));
            const int yradius = value_of(values, "yradius" + suffix, xradius);
            const bool chroma_copy = restore_chroma && i > 0 && format.family != cfRGB;
            if ((xradius < 0 || yradius < 0) && !rank_limit && !chroma_copy && !(temporal && (n == 0 || n == frames - 1))) {
              ++undefined; // intentional
              continue;
            }
            const int vp = vs_plane(a, i), ap = avs_plane(a, i);
            const Bytes output = plane_bytes(a, i, vsapi->getReadPtr(frame, vp), vsapi->getStride(frame, vp));
            if (output != plane_bytes(a, i, avs.avs_get_read_ptr_p(expected, ap), avs.avs_get_pitch_p(expected, ap)))
              report("frame " + std::to_string(n) + " plane " + std::to_string(i) + " differs", text);
            if (format.as_float) {
              ++halves;
              if (!float_frame || output != to_half(plane_bytes(float_a, i, avs.avs_get_read_ptr_p(float_frame, ap), avs.avs_get_pitch_p(float_frame, ap))))
                report("frame " + std::to_string(n) + " plane " + std::to_string(i) + " differs from 32 bit float", text);
            }
            ++processed;
          }
          ++outputs[filter];
        }
        if (expected)
          avs.avs_release_video_frame(expected);
        if (float_frame)
          avs.avs_release_video_frame(float_frame);
      }
    }
    vsapi->freeNode(node);
    vsapi->freeNode(node_b);
    vsapi->freeNode(node_a);
    if (float_clip)
      avs.avs_release_clip(float_clip);
    avs.avs_release_clip(clip);
    avs.avs_release_value(value);
  }
  for (size_t i = 0; i < std::size(names); ++i)
    printf("%-22s %d frames\n", names[i], outputs[i]);
  printf("%d planes compared to AviSynth, %d undefined ones (negative radius) left out\n", processed, undefined);
  printf("%d of them 16 bit float, compared to 32 bit float\n", halves);
}

void test_errors() {
  const Format gray8 = { "", cfGray, 8, 0, 0 }, gray16 = { "", cfGray, 16, 0, 0 }, gray24 = { "", cfGray, 24, 0, 0 };
  const auto node = [](const Format& format, int frames) { return vs_source(Source{ format, 64, 48, frames, 1 }); };
  VSNode* a = node(gray8, FRAMES);
  VSNode* b16 = node(gray16, FRAMES);
  VSNode* b24 = node(gray24, FRAMES);
  VSNode* short_clip = node(gray8, 2);
  struct Call { const char* filter; VSNode* clip; const char* second; VSNode* clip2; Values values; };
  const Call calls[] = {
    { "Quantile", a, nullptr, nullptr, { { "opt", 7 } } }, { "Quantile", a, nullptr, nullptr, { { "opt", -1 } } },
    { "RankRepair", a, "clip2", b16, {} }, { "SmartMedian", b24, nullptr, nullptr, {} },
    { "TemporalSmartMedian", short_clip, nullptr, nullptr, {} }, { "RankRepair", a, nullptr, nullptr, {} },
    { "Quantile", a, nullptr, nullptr, { { "planar", 1 } } }, { "SmartMedian", a, nullptr, nullptr, { { "yradius_y", 32768 } } },
  };
  int caught = 0;
  for (const Call& call : calls) {
    std::string error;
    VSNode* result = vs_call(call.filter, call.clip, call.second, call.clip2, call.values, error);
    if (result || error.empty())
      report("no error", call.filter);
    else {
      ++caught;
      printf("  %s\n", error.c_str());
    }
    vsapi->freeNode(result);
  }
  for (VSNode* n : { a, b16, b24, short_clip })
    vsapi->freeNode(n);
  printf("%d of %d errors caught\n", caught, (int)std::size(calls));
}

VSGetVapourSynthAPI load_vapoursynth() {
#ifdef _WIN32
  // on the PATH. The Python package of the newer versions has another name (seen in R83)
  HMODULE library = LoadLibraryA("libvapoursynth.dll");
  if (!library)
    library = LoadLibraryA("VapourSynth.dll");
  if (!library)
    return nullptr;
  FARPROC address = GetProcAddress(library, "getVapourSynthAPI");
  if (!address)
    address = GetProcAddress(library, "_getVapourSynthAPI@4");
  return reinterpret_cast<VSGetVapourSynthAPI>(reinterpret_cast<void*>(address));
#else
#ifdef __APPLE__
  void* library = dlopen("libvapoursynth.dylib", RTLD_NOW);
#else
  void* library = dlopen("libvapoursynth.so", RTLD_NOW);
#endif
  return library ? reinterpret_cast<VSGetVapourSynthAPI>(dlsym(library, "getVapourSynthAPI")) : nullptr;
#endif
}

} // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    printf("usage: vs_test <plugin file, full path> [rounds]\n");
    return 2;
  }
  setvbuf(stdout, nullptr, _IONBF, 0); // everything is visible if it crashes

  if (!avs.load() || !(env = avs.create_script_environment())) {
    printf("AviSynth+ not found: %s\n", avs.error());
    return 2;
  }
  avs_eval("ClearAutoloadDirs()");
  AVS_Value loaded = avs_eval(std::string("LoadPlugin(\"") + argv[1] + "\")");
  if (avs.avs_val_is_error(loaded)) {
    printf("AviSynth: %s\n", avs.avs_get_as_error(loaded));
    return 1;
  }

  const VSGetVapourSynthAPI get_api = load_vapoursynth();
  vsapi = get_api ? get_api(VAPOURSYNTH_API_VERSION) : nullptr;
  core = vsapi ? vsapi->createCore(ccfDisableAutoLoading) : nullptr;
  if (!core) {
    printf("VapourSynth with API 4 not found\n");
    return 2;
  }
  VSCoreInfo info;
  vsapi->getCoreInfo(core, &info);
  printf("VapourSynth R%d, AviSynth interface %d.%d\n", info.core, avs.interface_version, avs.interface_bugfix);
  VSMap* args = vsapi->createMap();
  vsapi->mapSetData(args, "path", argv[1], -1, dtUtf8, maReplace);
  VSMap* result = vsapi->invoke(vsapi->getPluginByID("com.vapoursynth.std", core), "LoadPlugin", args);
  if (const char* error = vsapi->mapGetError(result)) {
    printf("VapourSynth: %s\n", error);
    return 1;
  }
  vsapi->freeMap(result);
  vsapi->freeMap(args);

  VSPlugin* plugin = vsapi->getPluginByNamespace("removegrainhd", core);
  for (VSPluginFunction* f = vsapi->getNextPluginFunction(nullptr, plugin); f; f = vsapi->getNextPluginFunction(f, plugin))
    printf("%s(%s)\n", vsapi->getPluginFunctionName(f), vsapi->getPluginFunctionArguments(f));

  test_filters(argc > 2 ? atoi(argv[2]) : 500);
  test_errors();
  vsapi->freeCore(core); // tells about frames and nodes which were not released
  printf(bad ? "FAILED (%d)\n" : "OK\n", bad);
  fflush(stdout);
  _Exit(bad ? 1 : 0);
}
