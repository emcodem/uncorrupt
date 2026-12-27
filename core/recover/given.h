// Decoder settings that need no search: those still in the broken file, or those of a working file of the same kind.
// Either can belong to another recording. So they are used only if the pictures decode with them, and if no other value of the
// settings a decoder cannot check looks clearly better.
#pragma once
#include "camera.h"
#include "../analysis/headers.h"

namespace uncorrupt {

struct Given {
    std::vector<Nal> units;
    enum From { index, stream, reference } from;      // left over from a container, lying among the pictures, or from a working file
};
// Sets among the units and at the places found by marks(), the most frequent first.
std::vector<Given> leftovers(Source &src, const std::vector<Unit> &units, const std::vector<uint64_t> &records, bool hevc);

// How B pictures are weighted (weighted_bipred), as x264 tells in the text it puts in front of the first picture. Wrong weights
// leave no trace: no error, and the next keyframe follows as well as ever.
std::optional<int> told_weights(Source &src, const std::vector<Unit> &units);

struct Accepted { Config cfg; Given::From from; bool compared; };      // compared: there were two keyframes to look at
std::optional<Accepted> accept(Work &w, const Index &ix, const std::vector<Given> &all);

// Whether stored settings look right among similar ones. contrast: the QP base is among those a decoder cannot check.
// jump: how a keyframe follows the pictures before it when these units are used, in brightness (0) and in colours (1), for one of
// the groups of pictures.
bool looks_right(const Work &w, const std::vector<Nal> &units, bool hevc, bool contrast, size_t groups, unsigned most,
                 const std::function<std::array<double, 2>(const std::vector<Nal> &units, size_t group)> &jump);

}
