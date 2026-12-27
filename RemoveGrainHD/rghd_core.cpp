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
#include <cstring>
#include <type_traits>
#include <vector>
#ifdef _MSC_VER
#include <intrin.h>
#endif

namespace rghd {

namespace {

// The tricks of the histograms:
// - The window slides: one column comes in, one goes out, so the time grows with the radius, not with the window size.
// - The result of the pixel before is the starting point (the "level"): neighbours are similar, the next one is near.
//   The number of values up to the level is kept up to date, so nothing has to be counted from zero.
// - 9 to 16 bits: 65536 counters, nearly all of them 0. Sums of 32 and 1024 counters skip over the empty ranges, or
//   one bit for each value and for each group of 32 values tells which is the next present one.
// - Float has no countable values. Those in the rows of the window are numbered by their order, the histogram counts
//   the numbers. The rows are kept in sorted order: only the new row is sorted, then it is merged.
//   This is no gain for integers: they are numbers already, the sorting would only cost time.
// - Quantile and RemoveGrainHD with a small radius do not need a histogram at all: see rghd_simd.cpp.

// Weight 1 as a type: the usual case has its own, faster inner loop
using One = std::integral_constant<int, 1>;

// Pointer to the same column in the next row; pitch in bytes
template<typename T>
const T* next_row(const T* p, ptrdiff_t pitch) {
  return reinterpret_cast<const T*>(reinterpret_cast<const uint8_t*>(p) + pitch);
}

// A source plane with its sample type
template<typename T>
struct Plane {
  const uint8_t* ptr = nullptr;
  ptrdiff_t pitch = 0;

  const T* at(int x, int y) const { return reinterpret_cast<const T*>(ptr + y * pitch) + x; }
};

// ------------------------------------------------------------
// Histograms
// ------------------------------------------------------------

constexpr int MAX_VALUE = 255; // of the 8 bit histograms

// 8 bits: histogram of the window with a moving level:
// below = number of values <= level
class RankHistogram {
  int count[MAX_VALUE + 1] = {};
  int level = 0;
  int below = 0;

public:
  explicit RankHistogram(int) {}

  void add_column(const uint8_t* p, ptrdiff_t pitch, int rows, int weight) {
    const int current = level;
    int n = below;
    for (int i = 0; i < rows; ++i, p = next_row(p, pitch)) {
      const int v = *p;
      count[v] += weight;
      n += v <= current ? weight : 0;
    }
    below = n;
  }

  void remove_column(const uint8_t* p, ptrdiff_t pitch, int rows, int weight) {
    const int current = level;
    int n = below;
    for (int i = 0; i < rows; ++i, p = next_row(p, pitch)) {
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
    for (int i = 0; i < rows; ++i, in = next_row(in, pitch), out = next_row(out, pitch)) {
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

// 8 bits: histogram for intervals around a center; they can reach over the value range on both sides
class IntervalHistogram {
  int table[3 * MAX_VALUE + 1] = {};

public:
  explicit IntervalHistogram(int) {}

  void add_column(const uint8_t* p, ptrdiff_t pitch, int rows, int weight) {
    for (int i = 0; i < rows; ++i, p = next_row(p, pitch))
      table[MAX_VALUE + *p] += weight;
  }

  void remove_column(const uint8_t* p, ptrdiff_t pitch, int rows, int weight) {
    for (int i = 0; i < rows; ++i, p = next_row(p, pitch))
      table[MAX_VALUE + *p] -= weight;
  }

  template<typename Weight>
  void slide(const uint8_t* in, const uint8_t* out, ptrdiff_t pitch, int rows, Weight weight) {
    for (int i = 0; i < rows; ++i, in = next_row(in, pitch), out = next_row(out, pitch)) {
      table[MAX_VALUE + *in] += weight;
      table[MAX_VALUE + *out] -= weight;
    }
  }

  // The smallest interval center-d .. center+d with at least 'pixels' values, then its median: if one side
  // (with the center) has less than half of 'pixels', it is the value on the other side where the half is reached.
  template<typename Value>
  int nearest_median(int center, int pixels, Value) const {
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

int lowest_bit(uint32_t bits) {
#ifdef _MSC_VER
  unsigned long i;
  _BitScanForward(&i, bits);
  return (int)i;
#else
  return __builtin_ctz(bits);
#endif
}

int highest_bit(uint32_t bits) {
#ifdef _MSC_VER
  unsigned long i;
  _BitScanReverse(&i, bits);
  return (int)i;
#else
  return 31 - __builtin_clz(bits);
#endif
}

// The values which are present in the window: one bit for each, and one bit for each group of 32
class UsedValues {
  std::vector<uint32_t> bits, groups;

public:
  static constexpr int NONE = -1;

  explicit UsedValues(int size) : bits((size_t)size / 32 + 1), groups(bits.size() / 32 + 1) {}

  void set(int v) {
    bits[v >> 5] |= 1u << (v & 31);
    groups[v >> 10] |= 1u << ((v >> 5) & 31);
  }

  void clear_if(int v, bool unused) {
    uint32_t& word = bits[v >> 5];
    word &= ~((uint32_t)unused << (v & 31));
    groups[v >> 10] &= ~((uint32_t)(word == 0) << ((v >> 5) & 31));
  }

  // The first one above v, or NONE
  int next(int v) const {
    ++v;
    int i = v >> 5;
    if (const uint32_t word = bits[i] & (~0u << (v & 31)))
      return i * 32 + lowest_bit(word);
    ++i;
    size_t g = (size_t)i >> 5;
    if (g >= groups.size())
      return NONE;
    uint32_t group = groups[g] & (~0u << (i & 31));
    while (group == 0) {
      if (++g == groups.size())
        return NONE;
      group = groups[g];
    }
    i = (int)g * 32 + lowest_bit(group);
    return i * 32 + lowest_bit(bits[i]);
  }

  // The first one below v, or NONE
  int previous(int v) const {
    if (v == 0)
      return NONE;
    --v;
    int i = v >> 5;
    if (const uint32_t word = bits[i] & (~0u >> (31 - (v & 31))))
      return i * 32 + highest_bit(word);
    if (i == 0)
      return NONE;
    --i;
    int g = i >> 5;
    uint32_t group = groups[g] & (~0u >> (31 - (i & 31)));
    while (group == 0) {
      if (--g < 0)
        return NONE;
      group = groups[g];
    }
    i = g * 32 + highest_bit(group);
    return i * 32 + highest_bit(bits[i]);
  }
};

// Many possible values: as RankHistogram, with the sums of blocks of 32 and 1024 values, to skip most of them.
// Only the block of 1024 is tracked.
class BlockHistogram {
  std::vector<int> count, count32, count1024;
  int block = 0;
  int before = 0; // number of values under the block

  static int sum(const int* p, int n) {
    int result = 0;
    for (int i = 0; i < n; ++i)
      result += p[i];
    return result;
  }

  // number of values < v
  int count_below(int v) {
    const int target = v >> 10;
    while (block < target)
      before += count1024[block++];
    while (block > target)
      before -= count1024[--block];
    return before + sum(&count32[(size_t)block * 32], (v >> 5) & 31) + sum(&count[(size_t)(v >> 5) * 32], v & 31);
  }

public:
  // size: number of possible values
  explicit BlockHistogram(int size)
    : count(((size_t)size / 1024 + 1) * 1024), count32(count.size() / 32), count1024(count.size() / 1024) {}

  template<typename T, typename Weight>
  void add_column(const T* p, ptrdiff_t pitch, int rows, Weight weight) {
    const int current = block;
    int n = before;
    for (int i = 0; i < rows; ++i, p = next_row(p, pitch)) {
      const int v = *p;
      count[v] += weight;
      count32[v >> 5] += weight;
      count1024[v >> 10] += weight;
      n += (v >> 10) < current ? weight : 0;
    }
    before = n;
  }

  template<typename T, typename Weight>
  void remove_column(const T* p, ptrdiff_t pitch, int rows, Weight weight) {
    const int current = block;
    int n = before;
    for (int i = 0; i < rows; ++i, p = next_row(p, pitch)) {
      const int v = *p;
      count[v] -= weight;
      count32[v >> 5] -= weight;
      count1024[v >> 10] -= weight;
      n -= (v >> 10) < current ? weight : 0;
    }
    before = n;
  }

  template<typename T, typename Weight>
  void slide(const T* in, const T* out, ptrdiff_t pitch, int rows, Weight weight) {
    add_column(in, pitch, rows, weight);
    remove_column(out, pitch, rows, weight);
  }

  int seek_rank(int rank) {
    int b = block, n = before;
    while (n >= rank)
      n -= count1024[--b];
    while (n + count1024[b] < rank)
      n += count1024[b++];
    block = b;
    before = n;
    int v = b * 32;
    while (n + count32[v] < rank)
      n += count32[v++];
    v *= 32;
    while (n + count[v] < rank)
      n += count[v++];
    return v;
  }

  int limit(int v, int lo, int hi) {
    const int below = count_below(v);
    if (below + count[v] < lo)
      return seek_rank(lo);
    if (below >= hi)
      return seek_rank(hi);
    return v;
  }

  int rank_of(int v) { return count_below(v) + count[v]; }

  int count_of(int v) const { return count[v]; }
};

// Many possible values, few of them present: as IntervalHistogram, but it steps from one present value to the next one
class SparseHistogram {
  std::vector<int> count;
  UsedValues used;

public:
  // size: number of possible values
  explicit SparseHistogram(int size) : count(size), used(size) {}

  template<typename T, typename Weight>
  void add_column(const T* p, ptrdiff_t pitch, int rows, Weight weight) {
    for (int i = 0; i < rows; ++i, p = next_row(p, pitch)) {
      count[*p] += weight;
      used.set(*p);
    }
  }

  template<typename T, typename Weight>
  void remove_column(const T* p, ptrdiff_t pitch, int rows, Weight weight) {
    for (int i = 0; i < rows; ++i, p = next_row(p, pitch)) {
      const int left = count[*p] -= weight;
      used.clear_if(*p, left == 0);
    }
  }

  template<typename T, typename Weight>
  void slide(const T* in, const T* out, ptrdiff_t pitch, int rows, Weight weight) {
    add_column(in, pitch, rows, weight);
    remove_column(out, pitch, rows, weight);
  }

  // value(v) tells the distances
  template<typename Value>
  int nearest_median(int center, int pixels, Value value) const {
    const int at_center = count[center];
    if (at_center >= pixels)
      return center;

    int lower = at_center; // number of values from the lower end of the interval to center
    int upper = at_center; // number of values from center to the upper end
    int down = used.previous(center);
    int up = used.next(center);
    const auto center_value = value(center);
    do {
      // the nearer one, or both
      const bool has_down = down != UsedValues::NONE, has_up = up != UsedValues::NONE;
      const auto down_distance = has_down ? center_value - value(down) : 0;
      const auto up_distance = has_up ? value(up) - center_value : 0;
      const bool take_down = has_down && !(has_up && up_distance < down_distance);
      const bool take_up = has_up && !(has_down && down_distance < up_distance);
      if (take_down) {
        lower += count[down];
        down = used.previous(down);
      }
      if (take_up) {
        upper += count[up];
        up = used.next(up);
      }
    } while (lower + upper - at_center < pixels);

    const int half = pixels - pixels / 2;
    int v = center;
    if (lower < half) {
      do {
        v = used.next(v);
        lower += count[v];
      } while (lower < half);
    }
    else if (upper < half) {
      do {
        v = used.previous(v);
        upper += count[v];
      } while (upper < half);
    }
    return v;
  }
};

template<typename T> struct Histograms { using Rank = BlockHistogram; using Interval = SparseHistogram; };
template<> struct Histograms<uint8_t> { using Rank = RankHistogram; using Interval = IntervalHistogram; };

// ------------------------------------------------------------
// Rows: where the samples come from and where the result goes
// ------------------------------------------------------------

// Integer samples: the planes themselves
template<typename T>
class IntegerRows {
  const DstPlane dst;

public:
  explicit IntegerRows(const DstPlane& _dst) : dst(_dst) {}

  // Row 'top' of the window has this index in the planes
  int prepare(int top, int) { return top; }

  void store(int x, int y, int v) {
    reinterpret_cast<T*>(static_cast<uint8_t*>(dst.ptr) + y * dst.pitch)[x] = (T)v;
  }
};

// Float samples: the values within the rows of the window are numbered in their order, equal ones have the same
// number. The filters work on these numbers, the result is exact.
class FloatRows {
  struct Entry {
    int32_t key;  // sorts as the float value
    int32_t row;
    int32_t pos;  // column, + index of the plane * width
  };

  const DstPlane dst;
  const int width;
  const int max_rows;
  std::vector<Plane<float>> sources;  // different planes
  std::vector<Plane<int32_t>> planes; // the numbers for each input plane: max_rows rows
  std::vector<int32_t> numbers;
  std::vector<float> values;          // value of each number
  std::vector<Entry> entries, incoming, merged;
  int first_row = 0, end_row = 0;     // rows in entries

  // The bits of a float, as an integer, sort like the value if the negative ones are inverted
  static int32_t invert_negative(int32_t bits) { return bits < 0 ? bits ^ 0x7fffffff : bits; }

  static int32_t to_key(float value) {
    int32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return invert_negative(bits);
  }

  static float to_value(int32_t key) {
    const int32_t bits = invert_negative(key);
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
  }

public:
  FloatRows(const DstPlane& _dst, const SrcPlane* src, int count, int _width, int _max_rows)
    : dst(_dst), width(_width), max_rows(_max_rows)
  {
    std::vector<int> index;
    for (int i = 0; i < count; ++i) {
      const auto same = [&](const Plane<float>& p) { return p.ptr == src[i].ptr && p.pitch == src[i].pitch; };
      const auto found = std::find_if(sources.begin(), sources.end(), same);
      index.push_back((int)(found - sources.begin()));
      if (found == sources.end())
        sources.push_back({ static_cast<const uint8_t*>(src[i].ptr), src[i].pitch });
    }

    const size_t plane_size = (size_t)width * max_rows;
    numbers.resize(plane_size * sources.size());
    values.resize(numbers.size());
    entries.reserve(numbers.size());
    merged.reserve(numbers.size());
    for (const int i : index)
      planes.push_back({ reinterpret_cast<const uint8_t*>(&numbers[i * plane_size]), width * (ptrdiff_t)sizeof(int32_t) });
  }

  const std::vector<Plane<int32_t>>& number_planes() const { return planes; }
  const float* number_values() const { return values.data(); }
  int max_numbers() const { return (int)values.size(); }

  // Rows top .. top+rows-1 are numbered, they are row 0 .. rows-1 in the planes
  int prepare(int top, int rows) {
    if (top == first_row && top + rows == end_row)
      return 0;

    incoming.clear();
    for (int y = end_row; y < top + rows; ++y)
      for (size_t i = 0; i < sources.size(); ++i) {
        const float* src = sources[i].at(0, y);
        for (int x = 0; x < width; ++x)
          incoming.push_back({ to_key(src[x]), y, (int32_t)i * width + x });
      }
    std::sort(incoming.begin(), incoming.end(), [](const Entry& a, const Entry& b) { return a.key < b.key; });
    first_row = top;
    end_row = top + rows;

    merged.clear();
    int number = -1;
    int32_t last_key = 0;
    const auto append = [&](const Entry& e) {
      if (number < 0 || e.key != last_key) {
        last_key = e.key;
        values[++number] = to_value(e.key);
      }
      const int plane = e.pos / width;
      numbers[((size_t)plane * max_rows + (e.row - top)) * width + (e.pos - plane * width)] = number;
      merged.push_back(e);
    };
    auto next = incoming.begin();
    for (const Entry& e : entries) {
      if (e.row < top)
        continue;
      for (; next != incoming.end() && next->key < e.key; ++next)
        append(*next);
      append(e);
    }
    for (; next != incoming.end(); ++next)
      append(*next);
    entries.swap(merged);
    return 0;
  }

  void store(int x, int y, int number) {
    reinterpret_cast<float*>(static_cast<uint8_t*>(dst.ptr) + y * dst.pitch)[x] = values[number];
  }
};

// Value of a sample or a number, for the distances
struct IntegerValue {
  int operator()(int v) const { return v; }
};

struct FloatValue {
  const float* values;
  double operator()(int number) const { return values[number]; }
};

// ------------------------------------------------------------
// The window
// ------------------------------------------------------------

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

// Moves the window over the plane, row by row. y is a row index of 'Rows'. The filter gets
//   start_rows(rows, max_cols)  the height of the window has changed
//   add(x, y, rows)             the window gets column x, from row y
//   remove(x, y, rows)          the window loses column x
//   slide(in, out, y, rows)     both: it gets column in, loses column out
//   pixel(x, y, cols)           the window is at its place around x, y: returns the result
template<typename Filter, typename Rows>
void walk(Filter& filter, Rows& source, int width, int height, const Window& window) {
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
    const int first = source.prepare(top, rows);

    int right = 0; // columns left .. right-1 are in the window
    for (; right < xradius; ++right)
      filter.add(right, first, rows);

    int left = 0;
    for (int x = 0; x < width; ++x) {
      const bool grow = right < width;
      const bool shrink = left < x - xradius;
      if (grow && shrink)
        filter.slide(right++, left++, first, rows);
      else if (grow)
        filter.add(right++, first, rows);
      else if (shrink)
        filter.remove(left++, first, rows);
      source.store(x, y, filter.pixel(x, first + (y - top), right - left));
    }

    // the window is empty again at the end of the row
    for (; left < right; ++left)
      filter.remove(left, first, rows);
  }
}

// ------------------------------------------------------------
// Filters
// ------------------------------------------------------------

// The histogram of 1 to 3 planes; the pixels of the first one have a weight
template<typename T, typename Histogram>
class SourceFilter {
protected:
  Histogram histogram;
  const std::vector<Plane<T>> planes;
  const int weight;

  SourceFilter(std::vector<Plane<T>> _planes, int _weight, int size)
    : histogram(size), planes(std::move(_planes)), weight(_weight) {}

public:
  void add(int x, int y, int rows) {
    for (size_t i = weight == 0; i < planes.size(); ++i)
      histogram.add_column(planes[i].at(x, y), planes[i].pitch, rows, i == 0 ? weight : 1);
  }

  void remove(int x, int y, int rows) {
    for (size_t i = weight == 0; i < planes.size(); ++i)
      histogram.remove_column(planes[i].at(x, y), planes[i].pitch, rows, i == 0 ? weight : 1);
  }

  void slide(int in, int out, int y, int rows) {
    if (weight == 1)
      slide(planes[0], in, out, y, rows, One{});
    else if (weight != 0)
      slide(planes[0], in, out, y, rows, weight);
    for (size_t i = 1; i < planes.size(); ++i)
      slide(planes[i], in, out, y, rows, One{});
  }

private:
  template<typename Weight>
  void slide(const Plane<T>& p, int in, int out, int y, int rows, Weight w) {
    histogram.slide(p.at(in, y), p.at(out, y), p.pitch, rows, w);
  }
};

template<typename T>
class QuantileFilter : public SourceFilter<T, typename Histograms<T>::Rank> {
  const int rank;
  const int64_t full_size;
  std::vector<int> ranks;

public:
  QuantileFilter(const std::vector<Plane<T>>& src, int size, const Window& window, int _rank)
    : QuantileFilter::SourceFilter(src, 1, size), rank(_rank), full_size(window_size(window)) {}

  void start_rows(int rows, int max_cols) {
    ranks.resize(max_cols + 1);
    // the median remains the median
    const bool median = rank == (full_size + 1) / 2;
    fill_ranks(ranks, rows, [&](int64_t size) {
      return median ? (int)((size + 1) / 2) : scale_rank(size, rank, full_size);
    });
  }

  int pixel(int, int, int cols) { return this->histogram.seek_rank(ranks[cols]); }
};

template<typename T>
class RankLimitFilter : public SourceFilter<T, typename Histograms<T>::Rank> {
  const Plane<T> center;
  const int factor;
  const int rank, urank;
  const int64_t full_size;
  std::vector<int> lower, upper;

public:
  RankLimitFilter(const Plane<T>& _center, const std::vector<Plane<T>>& src, int weight, int size, const Window& window, int _rank, int _urank)
    : RankLimitFilter::SourceFilter(src, weight, size), center(_center), factor(weight + (int)src.size() - 1),
    rank(_rank), urank(_urank), full_size(window_size(window)) {}

  void start_rows(int rows, int max_cols) {
    lower.resize(max_cols + 1);
    upper.resize(max_cols + 1);
    fill_ranks(lower, rows, [&](int64_t size) {
      return scale_rank(size, rank, full_size);
    });
    // both from below; not under the lower limit
    fill_ranks(upper, rows, [&](int64_t size) {
      const int k = (int)(size * factor - scale_rank(size, urank, full_size) + 1);
      return std::max({ k, scale_rank(size, rank, full_size), 1 });
    });
  }

  int pixel(int x, int y, int cols) { return this->histogram.limit(*center.at(x, y), lower[cols], upper[cols]); }
};

template<typename T, typename Value>
class SmartMedianFilter : public SourceFilter<T, typename Histograms<T>::Interval> {
  const Value value;
  const int pixels;
  const int64_t full_size;
  std::vector<int> limits;

public:
  SmartMedianFilter(const std::vector<Plane<T>>& src, int weight, int size, Value _value, const Window& window, int _pixels)
    : SmartMedianFilter::SourceFilter(src, weight, size), value(_value), pixels(_pixels), full_size(window_size(window)) {}

  void start_rows(int rows, int max_cols) {
    limits.resize(max_cols + 1);
    fill_ranks(limits, rows, [&](int64_t size) { return scale_rank(size, pixels, full_size); });
  }

  int pixel(int x, int y, int cols) {
    return this->histogram.nearest_median(*this->planes[0].at(x, y), limits[cols], value);
  }
};

template<typename T>
class RankRepairFilter {
  typename Histograms<T>::Rank src_histogram, ref_histogram;
  const Plane<T> src, ref;

public:
  RankRepairFilter(const Plane<T>& _src, const Plane<T>& _ref, int size)
    : src_histogram(size), ref_histogram(size), src(_src), ref(_ref) {}

  void start_rows(int, int) {}

  void add(int x, int y, int rows) {
    src_histogram.add_column(src.at(x, y), src.pitch, rows, 1);
    ref_histogram.add_column(ref.at(x, y), ref.pitch, rows, 1);
  }

  void remove(int x, int y, int rows) {
    src_histogram.remove_column(src.at(x, y), src.pitch, rows, 1);
    ref_histogram.remove_column(ref.at(x, y), ref.pitch, rows, 1);
  }

  void slide(int in, int out, int y, int rows) {
    src_histogram.slide(src.at(in, y), src.at(out, y), src.pitch, rows, One{});
    ref_histogram.slide(ref.at(in, y), ref.at(out, y), ref.pitch, rows, One{});
  }

  int pixel(int x, int y, int) {
    const int s = *src.at(x, y);
    const int r = *ref.at(x, y);
    // the value in the window of src which has the rank of r in the window of ref
    const int rank = ref_histogram.rank_of(r);
    if (s >= r) // the highest rank of r is the upper limit, but not below r
      return std::min(s, std::max(r, src_histogram.seek_rank(rank)));
    // the lowest rank of r is the lower limit, but not above r
    return std::max(s, std::min(r, src_histogram.seek_rank(rank - ref_histogram.count_of(r) + 1)));
  }
};

// Runs a filter with the sample type of the format.
// make_filter(planes, size, value): planes with the samples or their numbers, number of possible samples
template<typename T, typename MakeFilter>
void process_integer(const DstPlane& dst, const SrcPlane* src, int count, const Format& format, const Window& window, MakeFilter make_filter) {
  std::vector<Plane<T>> planes;
  for (int i = 0; i < count; ++i)
    planes.push_back({ static_cast<const uint8_t*>(src[i].ptr), src[i].pitch });
  // the whole range of the type: samples of 9 to 14 bits can be over their maximum
  auto filter = make_filter(planes, 1 << (8 * sizeof(T)), IntegerValue{});
  IntegerRows<T> rows(dst);
  walk(filter, rows, format.width, format.height, window);
}

template<typename MakeFilter>
void process(const DstPlane& dst, const SrcPlane* src, int count, const Format& format, const Window& window, MakeFilter make_filter) {
  if (format.bits == 8)
    process_integer<uint8_t>(dst, src, count, format, window, make_filter);
  else if (format.bits <= 16)
    process_integer<uint16_t>(dst, src, count, format, window, make_filter);
  else {
    const int max_rows = (int)std::min<int64_t>(2 * (int64_t)window.yradius + 1, format.height);
    FloatRows rows(dst, src, count, format.width, max_rows);
    auto filter = make_filter(rows.number_planes(), rows.max_numbers(), FloatValue{ rows.number_values() });
    walk(filter, rows, format.width, format.height, window);
  }
}

} // namespace

int scale_rank(int64_t size, int rank, int64_t full_size) {
  const int k = (int)((size * rank + (full_size + 1) / 2) / full_size);
  return k == 0 ? 1 : k;
}

void quantile(const DstPlane& dst, const SrcPlane& src, const Format& format, const Window& window, int rank) {
  process(dst, &src, 1, format, window, [&](const auto& planes, int size, auto) {
    return QuantileFilter(planes, size, window, rank);
  });
}

void rank_limit(const DstPlane& dst, const SrcPlane& center, const Sources& src, const Format& format,
  const Window& window, int rank, int urank) {
  const SrcPlane inputs[] = { center, src.plane[0], src.plane[1], src.plane[2] };
  process(dst, inputs, 1 + src.count, format, window, [&](const auto& planes, int size, auto) {
    return RankLimitFilter(planes[0], { planes.begin() + 1, planes.end() }, src.weight, size, window, rank, urank);
  });
}

void smart_median(const DstPlane& dst, const Sources& src, const Format& format, const Window& window, int pixels) {
  process(dst, src.plane, src.count, format, window, [&](const auto& planes, int size, auto value) {
    return SmartMedianFilter(planes, src.weight, size, value, window, pixels);
  });
}

void rank_repair(const DstPlane& dst, const SrcPlane& src, const SrcPlane& ref, const Format& format,
  const Window& window) {
  const SrcPlane inputs[] = { src, ref };
  process(dst, inputs, 2, format, window, [&](const auto& planes, int size, auto) {
    return RankRepairFilter(planes[0], planes[1], size);
  });
}

} // namespace rghd
