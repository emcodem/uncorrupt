// Video whose pictures say themselves what they are, or nearly so: ProRes, Motion JPEG, MPEG-4 Part 2 and H.263.
// Each kind has a file of its own that finds the pictures; what follows is the same for all of them.
#pragma once
#include "hevc.h"
#include "../analysis/window.h"

namespace uncorrupt {

struct Clip {
    struct Shot { uint64_t begin, end; bool key = true; size_t number = 0; };      // number: index into clock
    std::string codec, title;                   // FFmpeg's name; the name for people
    std::string container, looks;               // the finding about it
    int width = 0, height = 0;
    std::vector<Shot> shots;                    // those that can be shown, in file order
    size_t every = 0, first = 0;                // pictures found, and how many of them are left out in front
    std::vector<uint8_t> headers;
    bool mov = false;                           // goes into a MOV, because Matroska has no good place for it
    double fps = 0;                             // as stored, 0: not there
    std::vector<double> clock;                  // when every picture found is shown, in seconds, or empty
    std::vector<std::pair<uint64_t, uint64_t>> gaps;      // what may be sound
    std::vector<size_t> at;                     // pictures before each gap
    // Only MPEG-4, whose settings had to be worked out
    int full_width = 0, full_height = 0;        // in whole blocks, 0: the size is certain
    std::string setting;                        // the one that may be a close call, as named in Hints::set
    int value = 0;
    bool sure = true;
    std::vector<std::pair<std::string, int64_t>> config;      // the others, for the report
    std::function<std::vector<uint8_t>(int width, int height, int value)> make;      // the headers

    void gap(uint64_t from, uint64_t to, size_t before) { if (to > from) gaps.push_back({from, to}), at.push_back(before); }
    void report(Work &w, Report &rep, const Hints &h, const Talk &talk);
    // clock: as above or put right; pace: how much slower than that
    Film film(Work &w, const std::vector<double> &clock, double pace) const;
};

std::optional<Clip> find_prores(Work &w);
std::optional<Clip> find_jpeg(Work &w);         // pictures lying between other things, as in MOV files
std::optional<Clip> find_avi(Work &w);          // JPEG pictures in AVI chunks, which name their own type
std::optional<Clip> find_mpeg4(Work &w);
std::optional<Clip> find_h263(Work &w);

}
