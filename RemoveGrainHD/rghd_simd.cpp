// RemoveGrainHD: SIMD version of quantile and rank_limit with sorting networks, no AviSynth dependency.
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

// How the networks are used, and the tricks:
// - Whole rows: every step is done on many neighbouring pixels at once. There are no branches which depend on the
//   pixels, so the speed does not depend on the content.
// - Rows are cut into blocks of 512 bytes: the temporary operands remain in the L1 cache.
// - Few copies: the first operands of a network are the source rows themselves, and the operands which are results are
//   written to their place at once.
// - Neighbouring columns come from the same line, read at x + offset. This is an unaligned load, instead of a shuffle.
// - The last block of a row overlaps the one before: no scalar loop for the rest of the row.
// - Float is compared as integers, see FloatKey in the kernels: the order is the same as in the C version for
//   NaN and -0 as well. A row is converted only once, then it is kept until it leaves the window. Its place in the window
//   does not matter for sorting, so the new row overwrites the oldest one.
// - Quantile is a limit with lower = upper = center, so one last kernel is enough.
// - At the edges the window is cut, each size would need its own network. These few pixels are done by the C version.

#include "rghd_simd.h"

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

namespace rghd {

namespace {

constexpr int ALIGNMENT = 64;
constexpr int BLOCK_SIZE = 512; // bytes of an operand which are processed together

int sample_size(int bits) { return bits == 8 ? 1 : bits <= 16 ? 2 : 4; }

const SimdKernels* get_kernels(int bits, Cpu cpu) {
#ifdef INTEL_INTRINSICS_AVX512
  if (cpu == Cpu::AVX512)
    return &get_kernels_avx512b(bits);
#endif
#ifdef INTEL_INTRINSICS
  if (cpu == Cpu::AVX2)
    return &get_kernels_avx2(bits);
  if (cpu == Cpu::SSE2)
    return &get_kernels_sse2(bits);
#endif
#ifdef NEON_INTRINSICS
  if (cpu == Cpu::NEON)
    return &get_kernels_neon(bits);
#endif
  (void)bits;
  (void)cpu;
  return nullptr;
}

// Limits, from speed measurements (1920x1080, ClangCL; Raspberry Pi 5, GCC). The size of a network grows faster than the window,
// the time of the histogram grows only with the radius.
constexpr int MAX_RADIUS = 6;
// SSE2 and NEON: the 8 bit histogram is faster than a larger network; about radius 5
constexpr int MAX_STEPS_128_BIT_8 = 500;

bool has_network(const Window& window) {
  return std::max(window.xradius, window.yradius) <= MAX_RADIUS;
}

int window_size(const Window& window) { return (2 * window.xradius + 1) * (2 * window.yradius + 1); }

// The wanted ranks, from below: (lower, upper) or only one of them
std::vector<int> network_ranks(const Window& window, bool is_quantile, int rank, int urank) {
  if (is_quantile)
    return { rank };
  const int size = window_size(window);
  const int lower = scale_rank(size, rank, size); // as the C version, also for rank < 1
  const int upper = std::max({ size - urank + 1, lower, 1 });
  if (lower < 1 || lower == upper)
    return { upper };
  return { lower, upper };
}

SrcPlane offset(const SrcPlane& p, ptrdiff_t x_bytes, int y) {
  return { static_cast<const uint8_t*>(p.ptr) + y * p.pitch + x_bytes, p.pitch };
}

// Calls process(position, size) for blocks which cover 0 .. size-1, the last one can overlap. size >= vector_size
template<typename Process>
void for_each_block(int size, int vector_size, Process process) {
  int x = 0;
  for (; size - x >= vector_size; ) {
    const int n = std::min(BLOCK_SIZE, (size - x) / vector_size * vector_size);
    process(x, n);
    x += n;
  }
  if (x < size)
    process(size - vector_size, vector_size);
}

} // namespace

SimdRankFilter::SimdRankFilter(const Window& _window, int _bits, bool _is_quantile, int _rank, int _urank, const SimdKernels& _kernels)
  : window(_window), bits(_bits), is_quantile(_is_quantile), rank(_rank), urank(_urank), kernels(_kernels),
  network(2 * window.xradius + 1, 2 * window.yradius + 1, network_ranks(window, is_quantile, rank, urank)) {}

bool SimdRankFilter::is_faster() const {
  return kernels.vector_size != 16 || bits != 8 || network.step_count() <= MAX_STEPS_128_BIT_8;
}

std::unique_ptr<SimdRankFilter> SimdRankFilter::create_quantile(const Window& window, int bits, int rank, Cpu cpu) {
  const SimdKernels* const kernels = get_kernels(bits, cpu);
  if (!kernels || !has_network(window))
    return nullptr;
  std::unique_ptr<SimdRankFilter> filter(new SimdRankFilter(window, bits, true, rank, 0, *kernels));
  return filter->is_faster() ? std::move(filter) : nullptr;
}

std::unique_ptr<SimdRankFilter> SimdRankFilter::create_rank_limit(const Window& window, int bits, int rank, int urank, Cpu cpu) {
  const SimdKernels* const kernels = get_kernels(bits, cpu);
  if (!kernels || !has_network(window))
    return nullptr;
  std::unique_ptr<SimdRankFilter> filter(new SimdRankFilter(window, bits, false, rank, urank, *kernels));
  return filter->is_faster() ? std::move(filter) : nullptr;
}

void SimdRankFilter::process(const DstPlane& dst, const SrcPlane& center, const SrcPlane& src, const Format& format) const {
  // positions of the whole window
  const int columns = format.width - 2 * window.xradius;
  const int rows = format.height - 2 * window.yradius;
  if (rows < 1 || columns < 1 || columns * sample_size(bits) < kernels.vector_size) {
    process_core(dst, center, src, format);
    return;
  }
  process_borders(dst, center, src, format);
  process_inside(dst, center, src, format);
}

void SimdRankFilter::process_core(const DstPlane& dst, const SrcPlane& center, const SrcPlane& src, const Format& format) const {
  if (is_quantile)
    quantile(dst, src, format, window, rank);
  else
    rank_limit(dst, center, Sources{ { src }, 1, 1 }, format, window, rank, urank);
}

// The pixels whose window is cut at the edge. The C version works on the part of the plane which has their windows.
void SimdRankFilter::process_borders(const DstPlane& dst, const SrcPlane& center, const SrcPlane& src, const Format& format) const {
  const int size = sample_size(bits);
  const int xradius = window.xradius, yradius = window.yradius;
  const int width = format.width, height = format.height;
  std::vector<uint8_t> buffer;

  // Processes the part with this position and size, copies the pixels with this position and size
  const auto part = [&](int part_x, int part_y, int part_width, int part_height, int x, int y, int copy_width, int copy_height) {
    const ptrdiff_t pitch = (ptrdiff_t)part_width * size;
    buffer.resize((size_t)pitch * part_height);
    const ptrdiff_t part_offset = (ptrdiff_t)part_x * size;
    process_core({ buffer.data(), pitch }, is_quantile ? center : offset(center, part_offset, part_y), offset(src, part_offset, part_y),
      { part_width, part_height, bits });
    for (int i = y; i < y + copy_height; ++i)
      memcpy(static_cast<uint8_t*>(dst.ptr) + i * dst.pitch + (ptrdiff_t)x * size,
        &buffer[(size_t)(i - part_y) * pitch + (size_t)(x - part_x) * size], (size_t)copy_width * size);
  };
  const int rows = height - 2 * yradius;
  part(0, 0, width, 2 * yradius, 0, 0, width, yradius);
  part(0, height - 2 * yradius, width, 2 * yradius, 0, height - yradius, width, yradius);
  part(0, 0, 2 * xradius, height, 0, yradius, xradius, rows);
  part(width - 2 * xradius, 0, 2 * xradius, height, width - xradius, yradius, xradius, rows);
}

// The pixels with a whole window
void SimdRankFilter::process_inside(const DstPlane& dst, const SrcPlane& center, const SrcPlane& src, const Format& format) const {
  const int size = sample_size(bits);
  const int source_rows = 2 * window.yradius + 1;
  const int row_size = format.width * size;
  const int inside_size = (format.width - 2 * window.xradius) * size;
  const bool convert = kernels.load != nullptr;

  // Work area: the lines of the network (the source rows only if they are converted), the converted center, temporary operands
  size_t max_operands = 0;
  int max_temporaries = 0;
  for (const Network::Stage& stage : network.stages) {
    max_operands = std::max(max_operands, stage.inputs.size() + stage.temporaries);
    max_temporaries = std::max(max_temporaries, stage.temporaries);
  }
  const size_t line_size = ((size_t)row_size + ALIGNMENT - 1) / ALIGNMENT * ALIGNMENT;
  const std::unique_ptr<uint8_t[]> memory(new uint8_t[line_size * ((size_t)network.lines + 1) + (size_t)max_temporaries * BLOCK_SIZE + ALIGNMENT]);
  uint8_t* const area = memory.get() + (ALIGNMENT - reinterpret_cast<uintptr_t>(memory.get()) % ALIGNMENT) % ALIGNMENT;
  uint8_t* const center_line = area + line_size * network.lines;
  uint8_t* const temporaries = center_line + line_size;
  std::vector<uint8_t*> lines(network.lines);
  for (int i = 0; i < network.lines; ++i)
    lines[i] = area + line_size * i;
  std::vector<uint8_t*> base(max_operands), operands(max_operands);

  const auto source_row = [&](int y) { return static_cast<const uint8_t*>(src.ptr) + y * src.pitch; };
  const auto load = [&](uint8_t* line, const uint8_t* from, int bytes) {
    for_each_block(bytes, kernels.vector_size, [&](int x, int n) { kernels.load(line + x, from + x, n); });
  };
  // the converted rows remain in their line until they are out of the window: the order of the source rows does not matter
  if (convert)
    for (int y = 0; y < source_rows - 1; ++y)
      load(lines[y], source_row(y), row_size);

  for (int y = window.yradius; y < format.height - window.yradius; ++y) {
    const int last = y + window.yradius;
    if (convert)
      load(lines[last % source_rows], source_row(last), row_size);
    else // they are only read
      for (int i = 0; i < source_rows; ++i)
        lines[i] = const_cast<uint8_t*>(source_row(y - window.yradius + i));

    for (const Network::Stage& stage : network.stages) {
      const int input_count = (int)stage.inputs.size();
      const int operand_count = input_count + stage.temporaries;
      for (int i = 0; i < input_count; ++i)
        base[i] = lines[stage.inputs[i].line] + (ptrdiff_t)stage.inputs[i].offset * size;
      for_each_block(row_size - (stage.columns - 1) * size, kernels.vector_size, [&](int x, int n) {
        for (int i = 0; i < input_count; ++i)
          operands[i] = base[i] + x;
        for (int i = input_count; i < operand_count; ++i)
          operands[i] = temporaries + (size_t)(i - input_count) * BLOCK_SIZE;
        // a temporary operand with a result is in its line from the beginning
        for (const Network::Output& output : stage.outputs)
          if (output.operand >= input_count)
            operands[output.operand] = lines[output.line] + x;
        kernels.run(stage.steps.data(), (int)stage.steps.size(), operands.data(), n);
        for (const Network::Output& output : stage.outputs)
          if (output.operand < input_count)
            memcpy(lines[output.line] + x, operands[output.operand], n);
      });
    }

    uint8_t* const to = static_cast<uint8_t*>(dst.ptr) + y * dst.pitch + (ptrdiff_t)window.xradius * size;
    const uint8_t* const upper = lines[network.results.back()];
    const uint8_t* lower = lines[network.results.front()];
    const uint8_t* middle = upper;
    if (!is_quantile) {
      middle = static_cast<const uint8_t*>(center.ptr) + y * center.pitch + (ptrdiff_t)window.xradius * size;
      if (convert) {
        load(center_line, middle, inside_size);
        middle = center_line;
      }
      if (rank < -1) // no lower limit
        lower = middle;
    }
    for_each_block(inside_size, kernels.vector_size, [&](int x, int n) {
      kernels.limit(to + x, middle + x, lower + x, upper + x, n);
    });
  }
}

} // namespace rghd
