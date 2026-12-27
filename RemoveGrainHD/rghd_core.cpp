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

#include "rghd_core.h"

#include <algorithm>
#include <type_traits>
#include <vector>

namespace rghd {

namespace {

constexpr int MAX_VALUE = 255;

// Weight 1 as a type: the usual case has its own, faster inner loop
using One = std::integral_constant<int, 1>;

// Histogram of the window with a moving level:
// below = number of values <= level
class RankHistogram {
  int count[MAX_VALUE + 1] = {};
  int level = 0;
  int below = 0;

public:
  void add_column(const uint8_t* p, ptrdiff_t pitch, int rows, int weight) {
    const int current = level;
    int n = below;
    for (int i = 0; i < rows; ++i, p += pitch) {
      const int v = *p;
      count[v] += weight;
      n += v <= current ? weight : 0;
    }
    below = n;
  }

  void remove_column(const uint8_t* p, ptrdiff_t pitch, int rows, int weight) {
    const int current = level;
    int n = below;
    for (int i = 0; i < rows; ++i, p += pitch) {
      const int v = *p;
      count[v] -= weight;
      n -= v <= current ? weight : 0;
    }
    below = n;
  }

  // add_column and remove_column in one step
  template<typename Weight>
  void slide(const uint8_t* in, const uint8_t* out, ptrdiff_t pitch, int rows, Weight weight) {
    const int current = level;
    int n = below;
    for (int i = 0; i < rows; ++i, in += pitch, out += pitch) {
      const int v_in = *in, v_out = *out;
      count[v_in] += weight;
      count[v_out] -= weight;
      n += (v_in <= current ? weight : 0) - (v_out <= current ? weight : 0);
    }
    below = n;
  }

  // The rank is at least 1 and at most the number of values, for this and for the upper limit below:
  // so the level stays within the value range
  // Level and count are kept in local variables: much faster with MSVC

  // Returns the value with the given rank: the smallest one with below >= rank
  int seek_rank(int rank) {
    int v = level, n = below;
    while (n < rank)
      n += count[++v];
    while (n - count[v] >= rank)
      n -= count[v--];
    level = v;
    below = n;
    return v;
  }

  // Returns v, limited to the values with rank lo and hi (lo <= hi); lo < 1: no lower limit
  int limit(int v, int lo, int hi) {
    // the level goes between the two limits, then towards v
    int at = level, n = below;
    while (n < lo)
      n += count[++at];
    while (n - count[at] >= hi)
      n -= count[at--];
    while (at < v && n < hi)
      n += count[++at];
    while (at > v && n - count[at] >= lo)
      n -= count[at--];
    level = at;
    below = n;
    return at;
  }

  // Number of values <= v
  int rank_of(int v) {
    int at = level, n = below;
    while (at < v)
      n += count[++at];
    while (at > v)
      n -= count[at--];
    level = at;
    below = n;
    return n;
  }

  int count_of(int v) const { return count[v]; }
};

// Histogram for intervals around a center: they can reach over the value range on both sides
class IntervalHistogram {
  int table[3 * MAX_VALUE + 1] = {};

public:
  void add_column(const uint8_t* p, ptrdiff_t pitch, int rows, int weight) {
    for (int i = 0; i < rows; ++i, p += pitch)
      table[MAX_VALUE + *p] += weight;
  }

  void remove_column(const uint8_t* p, ptrdiff_t pitch, int rows, int weight) {
    for (int i = 0; i < rows; ++i, p += pitch)
      table[MAX_VALUE + *p] -= weight;
  }

  template<typename Weight>
  void slide(const uint8_t* in, const uint8_t* out, ptrdiff_t pitch, int rows, Weight weight) {
    for (int i = 0; i < rows; ++i, in += pitch, out += pitch) {
      table[MAX_VALUE + *in] += weight;
      table[MAX_VALUE + *out] -= weight;
    }
  }

  // The smallest interval center-d .. center+d with at least 'pixels' values, then its median: if one side
  // (with the center) has less than half of 'pixels', it is the value on the other side where the half is reached.
  int nearest_median(int center, int pixels) const {
    const int* count = table + MAX_VALUE;
    const int at_center = count[center];
    if (at_center >= pixels)
      return center;

    int d = 0;
    int lower = at_center; // number of values in center-d .. center
    int upper = at_center; // number of values in center .. center+d
    do {
      ++d;
      lower += count[center - d];
      upper += count[center + d];
    } while (lower + upper - at_center < pixels);

    const int half = pixels - pixels / 2;
    int v = center;
    if (lower < half) {
      do
        lower += count[++v];
      while (lower < half);
    }
    else if (upper < half) {
      do
        upper += count[--v];
      while (upper < half);
    }
    return v;
  }
};

// Ranks for each size of the window which is cut at the left and right border;
// the number of rows is fixed. Indexed by the number of columns.
template<typename Scale>
void fill_ranks(std::vector<int>& ranks, int rows, Scale scale) {
  for (int cols = 1; cols < (int)ranks.size(); ++cols)
    ranks[cols] = scale((int64_t)cols * rows);
}

int64_t window_size(const Window& window) {
  return (2 * (int64_t)window.xradius + 1) * (2 * (int64_t)window.yradius + 1);
}

// rank, scaled down to a window of 'size' positions; 0 is rounded up to 1
int scale_rank(int64_t size, int rank, int64_t full_size) {
  const int k = (int)((size * rank + (full_size + 1) / 2) / full_size);
  return k == 0 ? 1 : k;
}

// Moves the window over the plane, row by row. The filter gets
//   start_rows(rows, max_cols)  the height of the window has changed
//   add(x, y, rows)             the window gets column x, from row y
//   remove(x, y, rows)          the window loses column x
//   slide(in, out, y, rows)     both: it gets column in, loses column out
//   pixel(x, y, cols)           the window is at its place around x, y
template<typename Filter>
void walk(Filter& filter, int width, int height, const Window& window) {
  // the part outside the plane does not count
  const int xradius = std::min(window.xradius, width);
  const int yradius = std::min(window.yradius, height);
  const int max_cols = std::min(2 * xradius + 1, width);

  int last_rows = 0;
  for (int y = 0; y < height; ++y) {
    const int top = std::max(y - yradius, 0);
    const int rows = std::min(y + yradius, height - 1) - top + 1;
    if (rows != last_rows) {
      filter.start_rows(rows, max_cols);
      last_rows = rows;
    }

    int right = 0; // columns left .. right-1 are in the window
    for (; right < xradius; ++right)
      filter.add(right, top, rows);

    int left = 0;
    for (int x = 0; x < width; ++x) {
      const bool grow = right < width;
      const bool shrink = left < x - xradius;
      if (grow && shrink)
        filter.slide(right++, left++, top, rows);
      else if (grow)
        filter.add(right++, top, rows);
      else if (shrink)
        filter.remove(left++, top, rows);
      filter.pixel(x, y, right - left);
    }

    // the window is empty again at the end of the row
    for (; left < right; ++left)
      filter.remove(left, top, rows);
  }
}

const uint8_t* at(const SrcPlane& p, int x, int y) { return p.ptr + y * p.pitch + x; }
uint8_t* at(const DstPlane& p, int x, int y) { return p.ptr + y * p.pitch + x; }

// The histogram of 1 to 3 planes
template<typename Histogram>
class SourceFilter {
protected:
  Histogram histogram;
  const Sources src;

  explicit SourceFilter(const Sources& _src) : src(_src) {}

public:
  void add(int x, int y, int rows) {
    histogram.add_column(at(src.plane[0], x, y), src.plane[0].pitch, rows, src.weight);
    for (int i = 1; i < src.count; ++i)
      histogram.add_column(at(src.plane[i], x, y), src.plane[i].pitch, rows, 1);
  }

  void remove(int x, int y, int rows) {
    histogram.remove_column(at(src.plane[0], x, y), src.plane[0].pitch, rows, src.weight);
    for (int i = 1; i < src.count; ++i)
      histogram.remove_column(at(src.plane[i], x, y), src.plane[i].pitch, rows, 1);
  }

  void slide(int in, int out, int y, int rows) {
    if (src.weight == 1)
      slide(src.plane[0], in, out, y, rows, One{});
    else
      slide(src.plane[0], in, out, y, rows, src.weight);
    for (int i = 1; i < src.count; ++i)
      slide(src.plane[i], in, out, y, rows, One{});
  }

private:
  template<typename Weight>
  void slide(const SrcPlane& p, int in, int out, int y, int rows, Weight weight) {
    histogram.slide(at(p, in, y), at(p, out, y), p.pitch, rows, weight);
  }
};

class QuantileFilter : public SourceFilter<RankHistogram> {
  const DstPlane dst;
  const int rank;
  const int64_t full_size;
  std::vector<int> ranks;

public:
  QuantileFilter(const DstPlane& _dst, const SrcPlane& _src, const Window& window, int _rank)
    : SourceFilter({ { _src }, 1, 1 }), dst(_dst), rank(_rank), full_size(window_size(window)) {}

  void start_rows(int rows, int max_cols) {
    ranks.resize(max_cols + 1);
    // the median remains the median
    const bool median = rank == (full_size + 1) / 2;
    fill_ranks(ranks, rows, [&](int64_t size) {
      return median ? (int)((size + 1) / 2) : scale_rank(size, rank, full_size);
    });
  }

  void pixel(int x, int y, int cols) {
    *at(dst, x, y) = (uint8_t)histogram.seek_rank(ranks[cols]);
  }
};

class RankLimitFilter : public SourceFilter<RankHistogram> {
  const DstPlane dst;
  const SrcPlane center;
  const int rank, urank;
  const int64_t full_size;
  std::vector<int> lower, upper;

public:
  RankLimitFilter(const DstPlane& _dst, const SrcPlane& _center, const Sources& _src, const Window& window, int _rank, int _urank)
    : SourceFilter(_src), dst(_dst), center(_center), rank(_rank), urank(_urank), full_size(window_size(window)) {}

  void start_rows(int rows, int max_cols) {
    lower.resize(max_cols + 1);
    upper.resize(max_cols + 1);
    const int factor = src.factor();
    fill_ranks(lower, rows, [&](int64_t size) {
      return scale_rank(size, rank, full_size);
    });
    // both from below; not under the lower limit
    fill_ranks(upper, rows, [&](int64_t size) {
      const int k = (int)(size * factor - scale_rank(size, urank, full_size) + 1);
      return std::max({ k, scale_rank(size, rank, full_size), 1 });
    });
  }

  void pixel(int x, int y, int cols) {
    *at(dst, x, y) = (uint8_t)histogram.limit(*at(center, x, y), lower[cols], upper[cols]);
  }
};

class SmartMedianFilter : public SourceFilter<IntervalHistogram> {
  const DstPlane dst;
  const int pixels;
  const int64_t full_size;
  std::vector<int> limits;

public:
  SmartMedianFilter(const DstPlane& _dst, const Sources& _src, const Window& window, int _pixels)
    : SourceFilter(_src), dst(_dst), pixels(_pixels), full_size(window_size(window)) {}

  void start_rows(int rows, int max_cols) {
    limits.resize(max_cols + 1);
    fill_ranks(limits, rows, [&](int64_t size) { return scale_rank(size, pixels, full_size); });
  }

  void pixel(int x, int y, int cols) {
    *at(dst, x, y) = (uint8_t)histogram.nearest_median(*at(src.plane[0], x, y), limits[cols]);
  }
};

class RankRepairFilter {
  RankHistogram src_histogram, ref_histogram;
  const DstPlane dst;
  const SrcPlane src, ref;

public:
  RankRepairFilter(const DstPlane& _dst, const SrcPlane& _src, const SrcPlane& _ref) : dst(_dst), src(_src), ref(_ref) {}

  void start_rows(int, int) {}

  void add(int x, int y, int rows) {
    src_histogram.add_column(at(src, x, y), src.pitch, rows, 1);
    ref_histogram.add_column(at(ref, x, y), ref.pitch, rows, 1);
  }

  void remove(int x, int y, int rows) {
    src_histogram.remove_column(at(src, x, y), src.pitch, rows, 1);
    ref_histogram.remove_column(at(ref, x, y), ref.pitch, rows, 1);
  }

  void slide(int in, int out, int y, int rows) {
    src_histogram.slide(at(src, in, y), at(src, out, y), src.pitch, rows, One{});
    ref_histogram.slide(at(ref, in, y), at(ref, out, y), ref.pitch, rows, One{});
  }

  void pixel(int x, int y, int) {
    const int s = *at(src, x, y);
    const int r = *at(ref, x, y);
    // the value in the window of src which has the rank of r in the window of ref
    const int rank = ref_histogram.rank_of(r);
    int v;
    if (s >= r) // the highest rank of r is the upper limit, but not below r
      v = std::min(s, std::max(r, src_histogram.seek_rank(rank)));
    else // the lowest rank of r is the lower limit, but not above r
      v = std::max(s, std::min(r, src_histogram.seek_rank(rank - ref_histogram.count_of(r) + 1)));
    *at(dst, x, y) = (uint8_t)v;
  }
};

} // namespace

void quantile(const DstPlane& dst, const SrcPlane& src, int width, int height, const Window& window, int rank) {
  QuantileFilter filter(dst, src, window, rank);
  walk(filter, width, height, window);
}

void rank_limit(const DstPlane& dst, const SrcPlane& center, const Sources& src, int width, int height,
  const Window& window, int rank, int urank) {
  RankLimitFilter filter(dst, center, src, window, rank, urank);
  walk(filter, width, height, window);
}

void smart_median(const DstPlane& dst, const Sources& src, int width, int height, const Window& window, int pixels) {
  SmartMedianFilter filter(dst, src, window, pixels);
  walk(filter, width, height, window);
}

void rank_repair(const DstPlane& dst, const SrcPlane& src, const SrcPlane& ref, int width, int height,
  const Window& window) {
  RankRepairFilter filter(dst, src, ref);
  walk(filter, width, height, window);
}

} // namespace rghd
