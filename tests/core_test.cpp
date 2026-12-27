// RemoveGrainHD core test: the filter cores without a host (no AviSynth).
//
// Every core on random planes from 1x1 pixel, also smaller than the window, compared to a simple reference which
// sorts the values of each window. The planes are allocated exactly (no padding after the last row), so an
// AddressSanitizer build finds reads and writes outside the frame.
// The hash of all outputs is printed: it must be the same on every platform.
// Exit code: 0 if all outputs equal the reference.
// AddressSanitizer / UBSan run: configure with -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer".

#include "rghd_core.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
#include <vector>

using namespace rghd;

namespace {

std::mt19937 rng(12345); // its sequence is given by the standard; the distributions are not, so they are not used

int random_int(int min, int max) { return min + (int)(rng() % (uint32_t)(max - min + 1)); }

struct Plane {
  int width, height, pitch;
  std::unique_ptr<uint8_t[]> data;

  Plane(int w, int h) : width(w), height(h), pitch(w + random_int(0, 5)),
    data(new uint8_t[(size_t)pitch * (h - 1) + w]) {}

  SrcPlane src() const { return { data.get(), pitch }; }
  DstPlane dst() { return { data.get(), pitch }; }
  int at(int x, int y) const { return data[(size_t)y * pitch + x]; }
};

// noise: 0 all values, 1 few values and the two ends of the range, 2 gradient with some noise
Plane random_plane(int width, int height, int noise) {
  Plane p(width, height);
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x) {
      int v = random_int(0, 255);
      if (noise == 1)
        v = v < 80 ? 0 : v > 175 ? 255 : 100 + v % 4;
      else if (noise == 2)
        v = std::clamp(x * 5 + y * 3 + v % 32 - 8, 0, 255);
      p.data[(size_t)y * p.pitch + x] = (uint8_t)v;
    }
  return p;
}

int window_positions(const Plane& p, int x, int y, const Window& w) {
  const int cols = std::min(x + w.xradius, p.width - 1) - std::max(x - w.xradius, 0) + 1;
  const int rows = std::min(y + w.yradius, p.height - 1) - std::max(y - w.yradius, 0) + 1;
  return cols * rows;
}

void append_window(std::vector<int>& values, const Plane& p, int x, int y, const Window& w, int weight) {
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

int ref_quantile(std::vector<int>& values, int positions, const Window& w, int rank) {
  std::sort(values.begin(), values.end());
  const int k = rank == (full_size(w) + 1) / 2 ? (positions + 1) / 2 : scaled_rank(positions, rank, w);
  return values[k - 1];
}

int ref_rank_limit(std::vector<int>& values, int center, int positions, const Window& w, int rank, int urank) {
  std::sort(values.begin(), values.end());
  const int lower = scaled_rank(positions, rank, w);
  const int upper = (int)values.size() - scaled_rank(positions, urank, w) + 1; // from below as well
  const auto value = [&](int k) { return k < 1 ? 0 : values[k - 1]; };
  const int lower_value = value(lower);
  const int upper_value = value(std::max({ lower, upper, 1 }));
  return std::clamp(center, lower_value, upper_value);
}

int ref_smart_median(const std::vector<int>& values, int center, int pixels) {
  const auto count = [&](int from, int to) {
    return (int)std::count_if(values.begin(), values.end(), [=](int v) { return v >= from && v <= to; });
  };
  int d = 0;
  while (count(center - d, center + d) < pixels)
    ++d;
  const int half = (pixels + 1) / 2;
  int v = center;
  if (d == 0)
    return v;
  if (count(center - d, center) < half)
    while (count(center - d, v) < half)
      ++v;
  else
    while (count(v, center + d) < half)
      --v;
  return v;
}

int ref_rank_repair(std::vector<int>& src, std::vector<int>& ref, int s, int r) {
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
        const int v = out.at(x, y);
        hash = (hash ^ (uint64_t)v) * 1099511628211ull;
        differ += v != reference(x, y);
      }
    ++outputs;
    if (differ && ++bad <= 5)
      printf("  %s: %d of %d pixels differ, %dx%d\n", name, differ, out.width * out.height, out.width, out.height);
  }
};

} // namespace

int main(int argc, char** argv) {
  const int rounds = argc > 1 ? atoi(argv[1]) : 1500;
  Result results[] = { { "quantile" }, { "rank_limit" }, { "smart_median" }, { "rank_repair" } };

  for (int round = 0; round < rounds; ++round) {
    const int width = random_int(1, 24), height = random_int(1, 18), noise = round % 3;
    const Window window{ random_int(1, 7), random_int(1, 6) };
    const Plane a = random_plane(width, height, noise);
    const Plane b = random_plane(width, height, noise);
    const Plane c = random_plane(width, height, noise);
    const Plane center = random_plane(width, height, noise);
    Plane out(width, height);
    std::vector<int> values, values2;

    // the median often, else any rank
    const int size = full_size(window);
    const int rank = random_int(0, 3) ? random_int(1, size) : (size + 1) / 2;
    quantile(out.dst(), a.src(), width, height, window, rank);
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
    rank_limit(out.dst(), center.src(), sources, width, height, window, lower, upper);
    results[1].check(out, [&](int x, int y) {
      get_values(x, y);
      return ref_rank_limit(values, center.at(x, y), window_positions(a, x, y, window), window, lower, upper);
    });

    const int pixels = random_int(1, max_rank);
    smart_median(out.dst(), sources, width, height, window, pixels);
    results[2].check(out, [&](int x, int y) {
      get_values(x, y);
      return ref_smart_median(values, a.at(x, y), scaled_rank(window_positions(a, x, y, window), pixels, window));
    });

    rank_repair(out.dst(), a.src(), b.src(), width, height, window);
    results[3].check(out, [&](int x, int y) {
      values.clear();
      values2.clear();
      append_window(values, a, x, y, window, 1);
      append_window(values2, b, x, y, window, 1);
      return ref_rank_repair(values, values2, a.at(x, y), b.at(x, y));
    });
  }

  int bad = 0;
  for (const Result& r : results) {
    printf("%-14s %d outputs, %d differ from the reference, hash %016" PRIx64 "\n", r.name, r.outputs, r.bad, r.hash);
    bad += r.bad;
  }
  printf(bad ? "FAILED\n" : "OK\n");
  return bad ? 1 : 0;
}
