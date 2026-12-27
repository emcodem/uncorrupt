// Settings the decoder cannot check (chroma QP, CAVLC base QP), judged by eye.
// Wrong values drift away over a group of pictures, then jump back at the next keyframe.
// Right values make each keyframe look like the picture before it.
#pragma once
#include "work.h"
#include <array>

namespace uncorrupt {

struct Ranked { double score; int value; };
struct Settled { std::string field; std::vector<Ranked> by; };      // best first
struct Look {
    Config cfg;
    std::vector<Settled> info;                  // empty: nothing could be compared
    const Settled *find(const std::string &field) const { for (const Settled &s : info) if (s.field == field) return &s; return nullptr; }
};

// Nothing: the brightness values fit both ranges. whiter: this make goes beyond white in the narrow range too, so only the dark end proves anything.
std::optional<bool> full_range(Work &w, const Index &ix, const Config &cfg, bool whiter = false);
bool unbroken(const Index &ix, const Config &cfg, std::span<const Picture> run);      // the frame counter shows no missing reference picture
std::vector<Loaded> runs(Work &w, const Index &ix, const Config &cfg);      // up to three groups of pictures from one keyframe to the next that decode cleanly, shortest first
Look settle(Work &w, const Index &ix, Config cfg, const std::vector<int> &nrefs);
// First guess of the QP base when there is nothing to compare.
std::optional<int> contrast(Work &w, const Index &ix, const Config &cfg);
Rgba thumbnail(const media::Image &im, bool full_range);

// ---- the parts that do not depend on the codec ----

using Histogram = std::array<uint64_t, 256>;    // of brightness, on the scale of 8 bits
void count(Histogram &h, const media::Image &im);
bool alike(const media::Image &a, const media::Image &b);      // same size and layout, so their samples can be compared
std::optional<bool> full_range(const Histogram &h, bool whiter = false);
// Difference between a keyframe and the picture before it, compared to the difference between that and the one before, relative
// to the contrast. Of the planes from ... to - 1 taken together.
// Pictures of another size, as damage in the middle of the file can bring them, count as very different.
double jump(const media::Image &key, const media::Image &before, const media::Image &earlier, int from, int to);
// Values best first. f gives the jump at the end of a group of pictures; the median of all groups counts, plus the prior.
std::vector<Ranked> rank(const Work &w, const std::vector<int> &values, size_t groups, const std::function<double(int value, size_t group)> &f, const std::function<double(int)> &prior, unsigned most);
double median(std::vector<double> v);
double rounded(double x);                       // to three decimals like Python does, so that ties come out the same

}
