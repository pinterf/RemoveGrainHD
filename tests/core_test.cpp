// RemoveGrainHD core test: the filter cores without a host (no AviSynth).
//
// Every core on random planes (8, 10, 16 bits, 32 bit float) from 1x1 pixel, also smaller than the window, compared to a simple reference which
// sorts the values of each window. The planes are allocated exactly (no padding after the last row), so an
// AddressSanitizer build finds reads and writes outside the frame.
// The hash of all outputs is printed: it must be the same on every platform.
// Exit code: 0 if all outputs equal the reference.
// AddressSanitizer / UBSan run: configure with -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer".

#include "rghd_core.h"
#include "rghd_half.h"
#include "rghd_simd.h"

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <memory>
#include <random>
#include <vector>

using namespace rghd;

namespace {

std::mt19937 rng(12345); // its sequence is given by the standard; the distributions are not, so they are not used

int random_int(int min, int max) { return min + (int)(rng() % (uint32_t)(max - min + 1)); }

struct Plane {
  int width, height, bits, sample_size, pitch;
  std::unique_ptr<uint8_t[]> data;

  Plane(int w, int h, int _bits) : width(w), height(h), bits(_bits), sample_size(bits == 8 ? 1 : bits <= 16 ? 2 : 4),
    pitch((w + random_int(0, 5)) * sample_size), data(new uint8_t[(size_t)pitch * (h - 1) + (size_t)w * sample_size]) {}

  SrcPlane src() const { return { data.get(), pitch }; }
  DstPlane dst() { return { data.get(), pitch }; }

  uint8_t* address(int x, int y) const { return data.get() + (size_t)y * pitch + (size_t)x * sample_size; }

  // float and all integers are exact in double
  double at(int x, int y) const {
    if (bits == 8)
      return *address(x, y);
    if (bits <= 16) {
      uint16_t v;
      memcpy(&v, address(x, y), sizeof(v));
      return v;
    }
    float v;
    memcpy(&v, address(x, y), sizeof(v));
    return v;
  }

  // v: 0 .. 65535
  void set(int x, int y, int v) {
    if (bits == 8)
      *address(x, y) = (uint8_t)(v >> 8);
    else if (bits <= 16) {
      const uint16_t sample = (uint16_t)(v >> (16 - bits));
      memcpy(address(x, y), &sample, sizeof(sample));
    }
    else { // -0.5 .. 1.5
      const float sample = (float)(v - 16384) / 32768.0f;
      memcpy(address(x, y), &sample, sizeof(sample));
    }
  }
};

// noise: 0 all values, 1 few values and the two ends of the range, 2 gradient with some noise,
// 3 neighbouring values
Plane random_plane(int width, int height, int bits, int noise) {
  Plane p(width, height, bits);
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x) {
      int v = random_int(0, 65535);
      if (noise == 1)
        v = v < 20000 ? 0 : v > 45000 ? 65535 : 25600 + v % 4 * 256;
      else if (noise == 2)
        v = std::clamp(x * 1300 + y * 700 + v % 8192 - 2000, 0, 65535);
      else if (noise == 3)
        v = 30000 + v % 60;
      p.set(x, y, v);
    }
  return p;
}

int window_positions(const Plane& p, int x, int y, const Window& w) {
  const int cols = std::min(x + w.xradius, p.width - 1) - std::max(x - w.xradius, 0) + 1;
  const int rows = std::min(y + w.yradius, p.height - 1) - std::max(y - w.yradius, 0) + 1;
  return cols * rows;
}

void append_window(std::vector<double>& values, const Plane& p, int x, int y, const Window& w, int weight) {
  for (int j = std::max(y - w.yradius, 0); j <= std::min(y + w.yradius, p.height - 1); ++j)
    for (int i = std::max(x - w.xradius, 0); i <= std::min(x + w.xradius, p.width - 1); ++i)
      values.insert(values.end(), weight, p.at(i, j));
}

int full_size(const Window& w) { return (2 * w.xradius + 1) * (2 * w.yradius + 1); }

int scaled_rank(int positions, int rank, const Window& w) {
  const int64_t full = full_size(w);
  const int k = (int)(((int64_t)positions * rank + (full + 1) / 2) / full);
  return k == 0 ? 1 : k;
}

double ref_quantile(std::vector<double>& values, int positions, const Window& w, int rank) {
  std::sort(values.begin(), values.end());
  const int k = rank == (full_size(w) + 1) / 2 ? (positions + 1) / 2 : scaled_rank(positions, rank, w);
  return values[k - 1];
}

double ref_rank_limit(std::vector<double>& values, double center, int positions, const Window& w, int rank, int urank) {
  std::sort(values.begin(), values.end());
  const int lower = scaled_rank(positions, rank, w);
  const int upper = (int)values.size() - scaled_rank(positions, urank, w) + 1; // from below as well
  const auto value = [&](int k) { return k < 1 ? -1e9 : values[k - 1]; };
  const double lower_value = value(lower);
  const double upper_value = value(std::max({ lower, upper, 1 }));
  return std::clamp(center, lower_value, upper_value);
}

double ref_smart_median(std::vector<double>& values, double center, int pixels) {
  std::sort(values.begin(), values.end());
  std::vector<double> distances;
  for (const double v : values)
    distances.push_back(std::abs(v - center));
  std::nth_element(distances.begin(), distances.begin() + (pixels - 1), distances.end());
  const double d = distances[pixels - 1];

  std::vector<double> nearest;
  std::copy_if(values.begin(), values.end(), std::back_inserter(nearest), [&](double v) { return std::abs(v - center) <= d; });
  const size_t half = (size_t)(pixels + 1) / 2;
  const auto count = [&](auto condition) { return (size_t)std::count_if(nearest.begin(), nearest.end(), condition); };
  if (count([&](double v) { return v <= center; }) < half)
    return nearest[half - 1];
  if (count([&](double v) { return v >= center; }) < half)
    return nearest[nearest.size() - half];
  return center;
}

double ref_rank_repair(std::vector<double>& src, std::vector<double>& ref, double s, double r) {
  std::sort(src.begin(), src.end());
  std::sort(ref.begin(), ref.end());
  if (s >= r) {
    const int highest_rank = (int)(std::upper_bound(ref.begin(), ref.end(), r) - ref.begin());
    return std::min(s, std::max(r, src[highest_rank - 1]));
  }
  const int lowest_rank = (int)(std::lower_bound(ref.begin(), ref.end(), r) - ref.begin()) + 1;
  return std::max(s, std::min(r, src[lowest_rank - 1]));
}

struct Result {
  const char* name;
  int outputs = 0;
  int bad = 0;
  uint64_t hash = 14695981039346656037ull;

  template<typename Reference>
  void check(const Plane& out, Reference reference) {
    int differ = 0;
    for (int y = 0; y < out.height; ++y)
      for (int x = 0; x < out.width; ++x) {
        const double v = out.at(x, y);
        for (int i = 0; i < out.sample_size; ++i)
          hash = (hash ^ out.address(x, y)[i]) * 1099511628211ull;
        differ += v != reference(x, y);
      }
    ++outputs;
    if (differ && ++bad <= 5)
      printf("  %s: %d of %d pixels differ, %dx%d, %d bits\n", name, differ, out.width * out.height, out.width, out.height, out.bits);
  }
};

// The SIMD versions have the same output as the C version, bit by bit
struct SimdResult {
  const char* name;
  Cpu cpu;
  int outputs = 0;
  int bad = 0;

  void check(const Plane& out, const Plane& reference, const Window& window) {
    bool same = true;
    for (int y = 0; y < out.height; ++y)
      same = same && memcmp(out.address(0, y), reference.address(0, y), (size_t)out.width * out.sample_size) == 0;
    ++outputs;
    if (!same && ++bad <= 5)
      printf("  %s: differs from C, %dx%d, %d bits, radius %d %d\n", name, out.width, out.height, out.bits, window.xradius, window.yradius);
  }
};

bool has_cpu(Cpu cpu) {
#ifdef INTEL_INTRINSICS
#ifdef INTEL_INTRINSICS_AVX512
  if (cpu == Cpu::AVX512)
    return __builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512cd") && __builtin_cpu_supports("avx512bw")
      && __builtin_cpu_supports("avx512dq") && __builtin_cpu_supports("avx512vl");
#endif
  return cpu == Cpu::AVX2 ? __builtin_cpu_supports("avx2") : cpu == Cpu::SSE2 && __builtin_cpu_supports("sse2");
#elif defined(NEON_INTRINSICS)
  return cpu == Cpu::NEON;
#else
  (void)cpu;
  return false;
#endif
}

void test_simd(SimdResult& result, int rounds) {
  if (!has_cpu(result.cpu))
    return;
  for (int round = 0; round < rounds; ++round) {
    const int width = random_int(1, 200), height = random_int(1, 20);
    const int bits = std::array<int, 4>{ 8, 10, 16, 32 }[round / 4 % 4];
    const Format format{ width, height, bits };
    const int max_radius = round % 32 < 31 ? 4 : 6; // the large networks take a while to make
    const Window window{ random_int(1, max_radius), random_int(1, max_radius) };
    Plane src = random_plane(width, height, bits, round % 4);
    Plane center = random_plane(width, height, bits, round % 4);
    if (bits == 32 && random_int(0, 1)) // any bits: NaN, infinity, -0 and denormals as well
      for (Plane* p : { &src, &center })
        for (int i = 0; i < width * height / 4; ++i) {
          const uint32_t special[] = { 0x80000000u, 0, 0x7f800000u, 0xff800000u, 0x7fc00000u, 0xffc00001u, 1, (uint32_t)random_int(0, 65535) * 65537u };
          memcpy(p->address(random_int(0, width - 1), random_int(0, height - 1)), &special[random_int(0, 7)], 4);
        }
    Plane out(width, height, bits), reference(width, height, bits);

    const int size = full_size(window);
    const int rank = random_int(0, 3) ? random_int(1, size) : (size + 1) / 2;
    if (const auto filter = SimdRankFilter::create_quantile(window, bits, rank, result.cpu)) {
      filter->process(out.dst(), src.src(), src.src(), format);
      quantile(reference.dst(), src.src(), format, window, rank);
      result.check(out, reference, window);
    }

    const int lower = random_int(0, 5) ? random_int(1, size) : -random_int(0, 5);
    const int upper = random_int(0, 1) ? std::max(lower, 1) : random_int(1, size + 5);
    if (const auto filter = SimdRankFilter::create_rank_limit(window, bits, lower, upper, result.cpu)) {
      filter->process(out.dst(), center.src(), src.src(), format);
      rank_limit(reference.dst(), center.src(), Sources{ { src.src() }, 1, 1 }, format, window, lower, upper);
      result.check(out, reference, window);
    }
  }
}

} // namespace

// 16 bit float: all values, and the rounding between them
int test_half() {
  int bad = 0;
  double previous = -1;
  for (int h = 0; h <= 0x7c00; ++h) { // 0 to infinity
    const int exponent = h >> 10, mantissa = h & 0x3ff;
    // infinity counts as the next value, 65536: the limit of the rounding is 65520
    const double value = exponent == 0 ? std::ldexp(mantissa, -24) : std::ldexp(1024 + mantissa, exponent - 25);
    for (const int sign : { 0, 0x8000 }) {
      const float f = half_to_float((uint16_t)(h | sign));
      const bool good = h == 0x7c00 ? std::isinf(f) : std::fabs(f) == value;
      bad += !good || std::signbit(f) != (sign != 0) || float_to_half(f) != (h | sign);
      if (h == 0)
        continue;
      const float middle = (float)((previous + value) / 2); // exact; a tie goes to the even one
      const auto rounded = [&](float v) { return float_to_half(sign ? -v : v); };
      bad += rounded(middle) != ((h % 2 ? h - 1 : h) | sign);
      bad += rounded(std::nextafter(middle, 0.0f)) != ((h - 1) | sign);
      bad += rounded(std::nextafter(middle, 1e9f)) != (h | sign);
    }
    previous = value;
  }
  for (int h = 0x7c01; h <= 0x7fff; ++h) // NaN: stays the same, but a quiet one
    for (const int sign : { 0, 0x8000 }) {
      const float f = half_to_float((uint16_t)(h | sign));
      bad += !std::isnan(f) || float_to_half(f) != (h | 0x200 | sign);
    }
  bad += float_to_half(1e30f) != 0x7c00 || float_to_half(-1e30f) != 0xfc00 || float_to_half(1e-30f) != 0;
  return bad;
}

int main(int argc, char** argv) {
  const int rounds = argc > 1 ? atoi(argv[1]) : 4000;
  if (argc > 2)
    rng.seed((uint32_t)atoi(argv[2]));
  Result results[] = { { "quantile" }, { "rank_limit" }, { "smart_median" }, { "rank_repair" } };

  for (int round = 0; round < rounds; ++round) {
    const int width = random_int(1, 24), height = random_int(1, 18), noise = round % 4;
    const int bits = std::array<int, 4>{ 8, 10, 16, 32 }[round / 4 % 4];
    const Format format{ width, height, bits };
    const Window window{ random_int(1, 7), random_int(1, 6) };
    const Plane a = random_plane(width, height, bits, noise);
    const Plane b = random_plane(width, height, bits, noise);
    const Plane c = random_plane(width, height, bits, noise);
    const Plane center = random_plane(width, height, bits, noise);
    Plane out(width, height, bits);
    std::vector<double> values, values2;

    // the median often, else any rank
    const int size = full_size(window);
    const int rank = random_int(0, 3) ? random_int(1, size) : (size + 1) / 2;
    quantile(out.dst(), a.src(), format, window, rank);
    results[0].check(out, [&](int x, int y) {
      values.clear();
      append_window(values, a, x, y, window, 1);
      return ref_quantile(values, window_positions(a, x, y, window), window, rank);
    });

    // 1 to 3 planes, the first one with weight
    Sources sources{ { a.src(), b.src(), c.src() }, random_int(1, 3), 1 };
    if (sources.count > 1)
      sources.weight = random_int(0, 4);
    const auto get_values = [&](int x, int y) {
      values.clear();
      append_window(values, a, x, y, window, sources.weight);
      if (sources.count > 1)
        append_window(values, b, x, y, window, 1);
      if (sources.count > 2)
        append_window(values, c, x, y, window, 1);
    };
    const int max_rank = size * sources.factor();

    const int lower = random_int(-3, 3) < -2 ? -random_int(2, 5) : random_int(1, max_rank);
    const int upper = random_int(1, max_rank + 5);
    rank_limit(out.dst(), center.src(), sources, format, window, lower, upper);
    results[1].check(out, [&](int x, int y) {
      get_values(x, y);
      return ref_rank_limit(values, center.at(x, y), window_positions(a, x, y, window), window, lower, upper);
    });

    const int pixels = random_int(1, max_rank);
    smart_median(out.dst(), sources, format, window, pixels);
    results[2].check(out, [&](int x, int y) {
      get_values(x, y);
      return ref_smart_median(values, a.at(x, y), scaled_rank(window_positions(a, x, y, window), pixels, window));
    });

    rank_repair(out.dst(), a.src(), b.src(), format, window);
    results[3].check(out, [&](int x, int y) {
      values.clear();
      values2.clear();
      append_window(values, a, x, y, window, 1);
      append_window(values2, b, x, y, window, 1);
      return ref_rank_repair(values, values2, a.at(x, y), b.at(x, y));
    });
  }

  SimdResult simd_results[] = { { "SSE2", Cpu::SSE2 }, { "AVX2", Cpu::AVX2 }, { "AVX-512", Cpu::AVX512 }, { "NEON", Cpu::NEON } };
  for (SimdResult& r : simd_results)
    test_simd(r, rounds);

  int bad = 0;
  for (const SimdResult& r : simd_results) {
    printf("%-14s %d outputs, %d differ from C%s\n", r.name, r.outputs, r.bad, r.outputs ? "" : " (not available)");
    bad += r.bad;
  }
  for (const Result& r : results) {
    printf("%-14s %d outputs, %d differ from the reference, hash %016" PRIx64 "\n", r.name, r.outputs, r.bad, r.hash);
    bad += r.bad;
  }
  const int bad_half = test_half();
  printf("16 bit float   %d conversions are wrong\n", bad_half);
  bad += bad_half;
  printf(bad ? "FAILED\n" : "OK\n");
  return bad ? 1 : 0;
}
