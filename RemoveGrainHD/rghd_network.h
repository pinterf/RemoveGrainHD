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

#ifndef RGHD_NETWORK_H
#define RGHD_NETWORK_H

#include <vector>

namespace rghd {

// Neighbouring windows have most of their columns in common, so the work is shared between them:
//   stage 0: each column of the window rows is sorted
//   stage 1: the sorted columns x and x+1 are merged
//   stage 2: the sorted pairs of columns x and x+2 are merged, and so on
//   last stage: the values with the wanted ranks are selected from the largest blocks which make up the window,
//               e.g. 7 columns: 4 + 2 + 1
// Each stage is a list of min/max steps which are the same for every x: they can be done on many pixels at once.
// Steps with no effect on the result are left out.
//
// The data is in lines of one row of pixels. The first 'rows' lines are the source rows, the next ones are written by
// the stages. The result lines have the pixels of the windows by their first column, not by their center.
struct Network {
  struct Input {
    int line;
    int offset; // it is read at x + offset
  };

  // Operands: 0 .. inputs.size()-1 are the inputs, followed by the temporary ones
  struct Step {
    int a, b;
    int min, max; // where the results go, -1: not needed
  };

  struct Output {
    int operand;
    int line;
  };

  struct Stage {
    int columns;  // the results are valid for this number of columns, from x
    std::vector<Input> inputs;
    std::vector<Step> steps;
    std::vector<Output> outputs;
    int temporaries;
  };

  std::vector<Stage> stages;
  int lines = 0;             // number of all lines
  std::vector<int> results;  // the line of each wanted rank

  // ranks: 1 .. columns * rows, in ascending order
  Network(int columns, int rows, const std::vector<int>& ranks);

  int step_count() const;
};

} // namespace rghd

#endif // RGHD_NETWORK_H
