// RemoveGrainHD: sorting networks for the values with given ranks in a window, no AviSynth dependency.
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

// The tricks which make the networks short (radius 2, median: 57 compares instead of 113 for sorting 25 values;
// radius 3: 171 instead of 319):
// - Neighbouring windows share the sorted columns and the sorted blocks of 2, 4, 8 columns, see rghd_network.h.
// - A window with an odd number of columns is put together from the largest blocks, e.g. 5 = 4 + 1.
// - The 0-1 principle: a network which is right for all inputs of zeros and ones is right for any values. A sorted list of
//   n values has only n + 1 such inputs, so a merge is tried on all of them: a compare which never changes anything is left
//   out, one which always swaps becomes a renaming. 64 inputs are tried at once, one bit each: min is 'and', max is 'or'.
// - Lists with a size other than a power of 2 are filled up with "always under" or "always over" values, which cost
//   nothing. Both places are tried, the shorter network is used.
// - Before each merge of the last stage, the values which cannot have the wanted rank are left out.
//   E.g. the smallest value of a sorted column cannot be the median if too many others are over it.
// - At the end everything is left out, backwards from the results, which is not needed: whole compares, or their min or max.

#include "rghd_network.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>

namespace rghd {

namespace {

// Values are numbered within a stage; a list has its values in ascending order
using List = std::vector<int>;

struct Compare {
  int a, b;     // values
  int min, max; // the new values
};

struct Builder {
  std::vector<Compare> compares;
  int values = 0;

  // Merges two sorted lists: Batcher's odd-even merge on 2 * half wires, half is a power of 2.
  // The free wires are filled with a value under or over all others.
  // It is tried on every possible input, by the 0-1 principle: na zeros in a and nb zeros in b, any na and nb.
  // The compares which never change anything, or which always swap, are left out.
  void merge(const List& a, const List& b, int half, bool a_at_end, bool b_at_end, List& result) {
    constexpr int LOW = -1, HIGH = -2;
    const size_t states = (a.size() + 1) * (b.size() + 1);
    const size_t words = (states + 63) / 64;
    struct Wire {
      int value;
      std::vector<uint64_t> ones; // one bit for each state
    };
    std::vector<Wire> wires((size_t)half * 2);
    const auto place = [&](const List& list, int start, bool at_end, bool is_a) {
      const int free = half - (int)list.size();
      for (int i = 0; i < half; ++i) {
        const int k = at_end ? i - free : i; // index in the list
        Wire& wire = wires[(size_t)start + i];
        wire.value = k < 0 ? LOW : k >= (int)list.size() ? HIGH : list[k];
        wire.ones.resize(words);
        for (size_t s = 0; s < states; ++s) {
          const int zeros = (int)(is_a ? s / (b.size() + 1) : s % (b.size() + 1));
          const bool one = wire.value == LOW ? false : wire.value == HIGH ? true : k >= zeros;
          wire.ones[s / 64] |= (uint64_t)one << (s % 64);
        }
      }
    };
    place(a, 0, a_at_end, true);
    place(b, half, b_at_end, false);

    const auto compare = [&](Wire& x, Wire& y) {
      bool ordered = true, reversed = true;
      for (size_t i = 0; i < words && (ordered || reversed); ++i) {
        ordered = ordered && (x.ones[i] & ~y.ones[i]) == 0;
        reversed = reversed && (y.ones[i] & ~x.ones[i]) == 0;
      }
      if (ordered)
        return;
      if (reversed) {
        std::swap(x, y);
        return;
      }
      compares.push_back({ x.value, y.value, values, values + 1 });
      x.value = values++;
      y.value = values++;
      for (size_t i = 0; i < words; ++i) {
        const uint64_t one_x = x.ones[i], one_y = y.ones[i];
        x.ones[i] = one_x & one_y;
        y.ones[i] = one_x | one_y;
      }
    };
    for (int distance = half; distance >= 1; distance /= 2)
      for (int start = distance % half; start + distance < 2 * half; start += 2 * distance)
        for (int i = 0; i < distance; ++i)
          compare(wires[(size_t)start + i], wires[(size_t)start + i + distance]);

    result.clear();
    for (const Wire& wire : wires)
      if (wire.value >= 0)
        result.push_back(wire.value);
  }

  // Merges with the best place of the free wires
  List merge(const List& a, const List& b) {
    if (a.empty() || b.empty())
      return a.empty() ? b : a;
    int half = 1;
    while (half < (int)std::max(a.size(), b.size()))
      half *= 2;

    const Builder start = *this;
    Builder best;
    List best_result;
    for (int variant = 0; variant < 4; ++variant) {
      Builder builder = start;
      List result;
      builder.merge(a, b, half, (variant & 1) != 0, (variant & 2) != 0, result);
      if (variant == 0 || builder.compares.size() < best.compares.size()) {
        best = builder;
        best_result = result;
      }
    }
    *this = best;
    return best_result;
  }

  List sort(const List& list) {
    if (list.size() <= 1)
      return list;
    int half = 1;
    while (half * 2 < (int)list.size())
      half *= 2;
    const List a = sort(List(list.begin(), list.begin() + half));
    const List b = sort(List(list.begin() + half, list.end()));
    return merge(a, b);
  }

  // The values with ranks first .. last (from 1) of all lists, in ascending order
  List select(std::vector<List> lists, int first, int last) {
    for (;;) {
      // leave out the ones which are always under or over
      int total = 0;
      for (const List& list : lists)
        total += (int)list.size();
      int under = 0;
      for (List& list : lists) {
        const int size = (int)list.size();
        // value i has a rank from i + 1 to i + 1 + total - size
        const int low = std::clamp(first - 1 - (total - size), 0, size);
        const int high = std::clamp(last, low, size);
        list = List(list.begin() + low, list.begin() + high);
        under += low;
      }
      first -= under;
      last -= under;

      lists.erase(std::remove_if(lists.begin(), lists.end(), [](const List& list) { return list.empty(); }), lists.end());
      if (lists.size() == 1)
        return List(lists[0].begin() + (first - 1), lists[0].begin() + last);

      // the two smallest ones
      std::sort(lists.begin(), lists.end(), [](const List& a, const List& b) { return a.size() < b.size(); });
      const List merged = merge(lists[0], lists[1]);
      lists.erase(lists.begin(), lists.begin() + 2);
      lists.push_back(merged);
    }
  }
};

// A stage while it is built: inputs are the values 0 .. inputs.size()-1
struct Draft {
  int columns = 0;
  Builder builder;
  std::vector<Network::Input> inputs;
  std::vector<std::pair<int, int>> outputs; // value, line

  List add_inputs(const std::vector<int>& lines, int offset) {
    List list;
    for (const int line : lines) {
      inputs.push_back({ line, offset });
      list.push_back(builder.values++);
    }
    return list;
  }

  // Leaves out everything which is not used by the needed lines, marks its inputs as needed
  void prune(std::vector<char>& needed_lines) {
    std::vector<char> needed(builder.values);
    outputs.erase(std::remove_if(outputs.begin(), outputs.end(), [&](const auto& o) { return !needed_lines[o.second]; }), outputs.end());
    for (const auto& output : outputs)
      needed[output.first] = 1;
    for (auto c = builder.compares.rbegin(); c != builder.compares.rend(); ++c) {
      if (!needed[c->min])
        c->min = -1;
      if (!needed[c->max])
        c->max = -1;
      if (c->min >= 0 || c->max >= 0)
        needed[c->a] = needed[c->b] = 1;
    }
    builder.compares.erase(std::remove_if(builder.compares.begin(), builder.compares.end(),
      [](const Compare& c) { return c.min < 0 && c.max < 0; }), builder.compares.end());
    for (size_t i = 0; i < inputs.size(); ++i)
      if (needed[i])
        needed_lines[inputs[i].line] = 1;
  }

  // Assigns the operands: a temporary one is used again after its last use
  Network::Stage finish() const {
    Network::Stage stage;
    stage.columns = columns;
    stage.temporaries = 0;
    std::map<int, int> last_use, operand; // of the values
    for (int i = 0; i < (int)builder.compares.size(); ++i)
      last_use[builder.compares[i].a] = last_use[builder.compares[i].b] = i;
    for (const auto& output : outputs)
      last_use[output.first] = (int)builder.compares.size();

    for (int i = 0; i < (int)inputs.size(); ++i)
      if (last_use.count(i)) {
        operand[i] = (int)stage.inputs.size();
        stage.inputs.push_back(inputs[i]);
      }

    std::vector<int> unused;
    const auto new_operand = [&](int value) {
      if (value < 0)
        return -1;
      if (unused.empty())
        unused.push_back((int)stage.inputs.size() + stage.temporaries++);
      operand[value] = unused.back();
      unused.pop_back();
      return operand[value];
    };
    for (int i = 0; i < (int)builder.compares.size(); ++i) {
      const Compare& c = builder.compares[i];
      const int a = operand[c.a], b = operand[c.b];
      // both sources are read before the results are written
      for (const int value : { c.a, c.b })
        if (last_use[value] == i && operand[value] >= (int)stage.inputs.size())
          unused.push_back(operand[value]);
      const int min = new_operand(c.min);
      const int max = new_operand(c.max);
      stage.steps.push_back({ a, b, min, max });
    }
    for (const auto& output : outputs)
      stage.outputs.push_back({ operand[output.first], output.second });
    return stage;
  }
};

} // namespace

Network::Network(int columns, int rows, const std::vector<int>& ranks) {
  std::vector<Draft> drafts;
  const auto add_outputs = [&](Draft& draft, const List& list) {
    std::vector<int> result;
    for (const int value : list) {
      draft.outputs.push_back({ value, lines });
      result.push_back(lines++);
    }
    return result;
  };

  // blocks[i]: the lines of the sorted block of 2^i columns
  std::vector<std::vector<int>> blocks;
  std::vector<int> source;
  while (lines < rows)
    source.push_back(lines++);
  Draft column;
  column.columns = 1;
  blocks.push_back(add_outputs(column, column.builder.sort(column.add_inputs(source, 0))));
  drafts.push_back(column);
  for (int width = 1; width * 2 <= columns; width *= 2) {
    Draft draft;
    draft.columns = width * 2;
    const List a = draft.add_inputs(blocks.back(), 0);
    const List b = draft.add_inputs(blocks.back(), width);
    blocks.push_back(add_outputs(draft, draft.builder.merge(a, b)));
    drafts.push_back(draft);
  }

  // The window from the largest blocks
  Draft base;
  base.columns = columns;
  std::vector<List> lists;
  int offset = 0;
  for (int i = (int)blocks.size() - 1; i >= 0; --i)
    if (columns & (1 << i)) {
      lists.push_back(base.add_inputs(blocks[i], offset));
      offset += 1 << i;
    }

  // All ranks from one selection, or one selection for each: what is shorter
  const int all_lines = lines;
  std::vector<Draft> best;
  for (const bool separate : { false, true }) {
    lines = all_lines;
    results.clear();
    std::vector<Draft> variant = drafts;
    Draft last = base;
    List selected;
    if (separate)
      for (const int rank : ranks)
        selected.push_back(last.builder.select(lists, rank, rank)[0]);
    else {
      const List range = last.builder.select(lists, ranks.front(), ranks.back());
      for (const int rank : ranks)
        selected.push_back(range[(size_t)rank - ranks.front()]);
    }
    results = add_outputs(last, selected);
    variant.push_back(last);

    std::vector<char> needed(lines);
    for (const int line : results)
      needed[line] = 1;
    size_t steps = 0, best_steps = 0;
    for (auto draft = variant.rbegin(); draft != variant.rend(); ++draft) {
      draft->prune(needed);
      steps += draft->builder.compares.size();
    }
    for (const Draft& draft : best)
      best_steps += draft.builder.compares.size();
    if (best.empty() || steps < best_steps)
      best = variant;
  }

  for (const Draft& draft : best)
    if (!draft.outputs.empty())
      stages.push_back(draft.finish());
}

int Network::step_count() const {
  int count = 0;
  for (const Stage& stage : stages)
    count += (int)stage.steps.size();
  return count;
}

} // namespace rghd
