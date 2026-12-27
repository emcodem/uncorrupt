// Find what slice headers cannot tell (size, QP base, 8x8 transform, reference count) by decoding.
#pragma once
#include "work.h"

namespace uncorrupt {

struct Solution { Config cfg; Report::Evidence ev; };
// Ranked. width: a width in macroblocks to try first, or 0.
std::vector<Solution> solve(Work &w, const Index &ix, int width = 0);
// The reference counts that do no harm over a longer stretch, of those that decoded the test pictures.
std::vector<int> references(Work &w, const Index &ix, const Config &cfg, const std::vector<int> &clean);
Config display_crop(Config cfg);                // common sizes are cut from the next multiple of 16

}
