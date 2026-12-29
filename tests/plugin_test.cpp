// RemoveGrainHD plugin test: the built plugin in a real AviSynth+, on any platform.
//
//   plugin_test <plugin file> [rounds]
//
// The program is a small AviSynth host. It loads AviSynth+ (AviSynth.dll, libavisynth.so, libavisynth.dylib) at
// run time and gives its own noise clips to the filters. Checked with random formats and parameters:
// - Quantile, RemoveGrainHD: every "opt" has the output of the C version (opt=1)
// - all filters: the same output in Prefetch(4)
// - wrong parameters end in an AviSynth error which arrives here, no crash
// The hash of all outputs is printed: it must be the same on every platform.
// Exit code: 0 if everything is right.
//
// The compiler must have the C++ ABI of the AviSynth+ and plugin binaries (Windows ARM64: llvm-mingw).

#include <avisynth.h>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <algorithm>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <random>
#include <string>
#include <vector>

const AVS_Linkage* AVS_linkage = nullptr;

namespace {

std::mt19937 rng(12345); // its sequence is given by the standard, the distributions are not

// One call per statement or initializer: the order of calls inside an expression is up to the compiler
int random_int(int min, int max) { return min + (int)(rng() % (uint32_t)(max - min + 1)); }

struct Format {
  const char* name;
  int pixel_type;
  int width_unit; // the width is a multiple of this
};

const Format formats[] = {
  { "Y8", VideoInfo::CS_Y8, 1 }, { "YV12", VideoInfo::CS_YV12, 2 }, { "YV411", VideoInfo::CS_YV411, 4 },
  { "YV16", VideoInfo::CS_YV16, 2 }, { "YV24", VideoInfo::CS_YV24, 1 }, { "RGBP8", VideoInfo::CS_RGBP8, 1 },
  { "YUVA420", VideoInfo::CS_YUVA420, 2 }, { "Y10", VideoInfo::CS_Y10, 1 }, { "YUV420P10", VideoInfo::CS_YUV420P10, 2 },
  { "YUV422P12", VideoInfo::CS_YUV422P12, 2 }, { "RGBP14", VideoInfo::CS_RGBP14, 1 }, { "YUV420P16", VideoInfo::CS_YUV420P16, 2 },
  { "RGBAP16", VideoInfo::CS_RGBAP16, 1 }, { "Y32", VideoInfo::CS_Y32, 1 }, { "YUV420PS", VideoInfo::CS_YUV420PS, 2 },
  { "YUV444PS", VideoInfo::CS_YUV444PS, 1 }, { "RGBPS", VideoInfo::CS_RGBPS, 1 },
};

std::vector<int> planes_of(const VideoInfo& vi) {
  std::vector<int> planes = vi.IsRGB() ? std::vector<int>{ PLANAR_G, PLANAR_B, PLANAR_R }
    : vi.IsY() ? std::vector<int>{ PLANAR_Y } : std::vector<int>{ PLANAR_Y, PLANAR_U, PLANAR_V };
  if (vi.IsYUVA() || vi.IsPlanarRGBA())
    planes.push_back(PLANAR_A);
  return planes;
}

// Every frame depends only on the seed and the frame number, so the filters may ask for them in any order.
class NoiseClip : public IClip {
  VideoInfo vi{};
  uint32_t seed;

public:
  NoiseClip(const Format& format, int width, int height, uint32_t _seed) : seed(_seed) {
    vi.width = width;
    vi.height = height;
    vi.pixel_type = format.pixel_type;
    vi.num_frames = 8;
    vi.SetFPS(25, 1);
  }

  PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override {
    PVideoFrame frame = env->NewVideoFrame(vi);
    std::mt19937 noise(seed * 1000 + (uint32_t)std::clamp(n, 0, vi.num_frames - 1));
    const int bits = vi.BitsPerComponent();
    for (const int plane : planes_of(vi)) {
      uint8_t* row = frame->GetWritePtr(plane);
      const int width = frame->GetRowSize(plane) / vi.ComponentSize();
      for (int y = 0; y < frame->GetHeight(plane); ++y, row += frame->GetPitch(plane))
        for (int x = 0; x < width; ++x) {
          // a gradient with noise and some outliers, 0 .. 65535
          const uint32_t r = noise();
          const int v = r % 16 == 0 ? (int)(r >> 16) : std::clamp(x * 600 + y * 400 + (int)(r >> 16) % 12000, 0, 65535);
          if (bits == 8)
            row[x] = (uint8_t)(v >> 8);
          else if (bits <= 16)
            reinterpret_cast<uint16_t*>(row)[x] = (uint16_t)(v >> (16 - bits));
          else // -0.5 .. 1.5
            reinterpret_cast<float*>(row)[x] = (float)(v - 16384) / 32768.0f;
        }
    }
    return frame;
  }

  bool __stdcall GetParity(int) override { return false; }
  void __stdcall GetAudio(void*, int64_t, int64_t, IScriptEnvironment*) override {}
  int __stdcall SetCacheHints(int hint, int) override { return hint == CACHE_GET_MTMODE ? MT_NICE_FILTER : 0; }
  const VideoInfo& __stdcall GetVideoInfo() override { return vi; }
};

using Bytes = std::vector<uint8_t>; // the visible pixels of the planes

Bytes frame_bytes(PClip clip, int n, IScriptEnvironment* env) {
  Bytes bytes;
  const PVideoFrame frame = clip->GetFrame(n, env);
  for (const int plane : planes_of(clip->GetVideoInfo())) {
    const uint8_t* row = frame->GetReadPtr(plane);
    for (int y = 0; y < frame->GetHeight(plane); ++y, row += frame->GetPitch(plane))
      bytes.insert(bytes.end(), row, row + frame->GetRowSize(plane));
  }
  return bytes;
}

PClip eval_clip(const std::string& script, IScriptEnvironment* env) {
  return env->Invoke("Eval", AVSValue(env->SaveString(script.c_str()))).AsClip();
}

IScriptEnvironment* create_environment() {
  using CreateFunction = IScriptEnvironment* (__stdcall*)(int);
#ifdef _WIN32
  const HMODULE library = LoadLibraryA("AviSynth.dll");
  if (!library)
    return nullptr;
  FARPROC address = GetProcAddress(library, "CreateScriptEnvironment");
  if (!address)
    address = GetProcAddress(library, "_CreateScriptEnvironment@4"); // 32 bit
  const CreateFunction create = reinterpret_cast<CreateFunction>(reinterpret_cast<void*>(address));
#else
#ifdef __APPLE__
  const char* const names[] = { "libavisynth.dylib", "/usr/local/lib/libavisynth.dylib" };
#else
  const char* const names[] = { "libavisynth.so", "/usr/local/lib/libavisynth.so" };
#endif
  void* library = nullptr;
  for (const char* name : names)
    if (!library)
      library = dlopen(name, RTLD_NOW);
  if (!library)
    return nullptr;
  const CreateFunction create = reinterpret_cast<CreateFunction>(dlsym(library, "CreateScriptEnvironment"));
#endif
  return create ? create(8) : nullptr;
}

int bad = 0;

void report(const char* what, const std::string& call) {
  if (++bad <= 10)
    printf("  %s: %s\n", what, call.c_str());
}

// parameter list with a random radius for luma and sometimes for chroma, and random ranks
std::string random_parameters(const char* rank_name) {
  std::string p = ", radius=" + std::to_string(random_int(1, 6));
  if (random_int(0, 1)) {
    p += ", radius_y=" + std::to_string(random_int(0, 5));
    p += ", yradius_y=" + std::to_string(random_int(1, 5));
  }
  if (rank_name && random_int(0, 1))
    p += std::string(", ") + rank_name + "=" + std::to_string(random_int(1, 60));
  return p;
}

void test_filters(int rounds, IScriptEnvironment* env) {
  const char* const names[] = { "Quantile", "RemoveGrainHD", "SmartMedian", "TemporalRemoveGrainHD", "TemporalSmartMedian",
    "SmartMedian2", "RankRepair" };
  int outputs[std::size(names)] = {};
  int simd_outputs = 0, prefetch_outputs = 0;
  uint64_t hash = 14695981039346656037ull;

  for (int round = 0; round < rounds; ++round) {
    const Format& format = formats[random_int(0, (int)std::size(formats) - 1)];
    const int unit = std::max(format.width_unit, 2);
    const int width = random_int(8, 100) * unit, height = random_int(8, 40) * 2;
    env->SetVar("a", AVSValue(new NoiseClip(format, width, height, rng() % 1000)));
    env->SetVar("b", AVSValue(new NoiseClip(format, width, height, rng() % 1000)));

    // the first two are the ones with SIMD code
    const int filter = round % 2 ? random_int(0, 1) : random_int(0, (int)std::size(names) - 1);
    const bool simd = filter <= 1;
    std::string call = std::string(names[filter]) + "(a";
    if (filter >= 5)
      call += ", b";
    else if ((filter == 1 || filter == 3) && random_int(0, 1))
      call += ", repair=b";
    call += random_parameters(filter == 0 || filter == 1 || filter == 3 ? "rank" : filter == 6 ? nullptr : "pixels");
    if (filter == 1 && random_int(0, 3) == 0) {
      call += ", rank_y=" + std::to_string(random_int(-3, 30));
      call += ", urank_y=" + std::to_string(random_int(1, 60));
    }
    const std::string text = std::string(format.name) + " " + std::to_string(width) + "x" + std::to_string(height) + " " + call + ")";
    const int n = random_int(0, 7);

    try {
      const Bytes reference = frame_bytes(eval_clip(call + (simd ? ", opt=1)" : ")"), env), n, env);
      for (const uint8_t byte : reference)
        hash = (hash ^ byte) * 1099511628211ull;
      ++outputs[filter];

      if (simd)
        for (const int opt : { 0, 2, 5, 6 }) {
          ++simd_outputs;
          if (frame_bytes(eval_clip(call + ", opt=" + std::to_string(opt) + ")", env), n, env) != reference)
            report(("opt=" + std::to_string(opt) + " differs from C").c_str(), text);
        }

      if (round % 8 == 0) {
        const PClip threads = eval_clip(call + ").Prefetch(4)", env);
        for (int i = 0; i < 8; ++i) // all frames, to have the threads at work
          if (frame_bytes(threads, i, env) != reference && i == n)
            report("Prefetch differs", text);
        ++prefetch_outputs;
      }
    }
    catch (const AvisynthError& e) {
      report(e.msg, text);
    }
  }

  for (size_t i = 0; i < std::size(names); ++i)
    printf("%-22s %d outputs\n", names[i], outputs[i]);
  printf("%d outputs with opt=0, 2, 5, 6 compared to C, %d clips with Prefetch(4)\n", simd_outputs, prefetch_outputs);
  printf("hash of all outputs, %d rounds: %016" PRIx64 "\n", rounds, hash);
}

// The error is thrown by the core when the plugin calls ThrowError, goes through the plugin and arrives here:
// three modules. On macOS it is only recognized if the type information of AvisynthError is visible in all of them.
void test_errors(IScriptEnvironment* env) {
  env->SetVar("a", AVSValue(new NoiseClip(formats[0], 64, 48, 1)));
  int caught = 0;
  const char* const calls[] = { "Quantile(a, opt=-1)", "Quantile(a, opt=7)", "Quantile(a, radius=32768)", "RankRepair(a, a.ConvertBits(16))",
    "BlankClip(pixel_type=\"RGB32\").Quantile()", "BlankClip(pixel_type=\"YUY2\").SmartMedian()" };
  for (const char* call : calls) {
    try {
      eval_clip(call, env);
      report("no error", call);
    }
    catch (const AvisynthError& e) {
      ++caught;
      if (!e.msg || !*e.msg)
        report("error without a message", call);
      else if (caught == 1)
        printf("error message: %.*s\n", (int)strcspn(e.msg, "\r\n"), e.msg);
    }
    catch (...) {
      report("the error is not an AvisynthError here", call);
    }
  }
  printf("%d of %d errors caught\n", caught, (int)std::size(calls));
}

} // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    printf("usage: plugin_test <plugin file> [rounds]\n");
    return 2;
  }
  setvbuf(stdout, nullptr, _IONBF, 0); // everything is visible if it crashes
  IScriptEnvironment* env = create_environment();
  if (!env) {
    printf("AviSynth+ not found\n");
    return 2;
  }
  AVS_linkage = env->GetAVSLinkage();
  try {
    printf("%s, CPU flags %08x\n", env->Invoke("VersionString", AVSValue(nullptr, 0)).AsString(""), (unsigned)env->GetCPUFlags());
    env->Invoke("ClearAutoloadDirs", AVSValue(nullptr, 0)); // only the given plugin
    env->Invoke("LoadPlugin", AVSValue(argv[1]));
    test_filters(argc > 2 ? atoi(argv[2]) : 1000, env);
    test_errors(env);
  }
  catch (const AvisynthError& e) {
    printf("AviSynth error: %s\n", e.msg);
    bad++;
  }
  printf(bad ? "FAILED (%d)\n" : "OK\n", bad);
  fflush(stdout);
  // No clean-up of the environment and its threads: only the filters are tested
  _Exit(bad ? 1 : 0);
}
