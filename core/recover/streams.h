// Pictures and sound that bring their own times, so that nothing has to be worked out: they are copied as they are.
#pragma once
#include "probe.h"
#include "work.h"
#include <map>

namespace uncorrupt {

struct Streams {
    std::string container, looks;               // the finding about it
    std::string picture, sound;                 // FFmpeg's names, empty: there is none
    int width = 0, height = 0, rate = 0, channels = 0;
    std::vector<Report::Audio> more;            // the other sound tracks, as far as that is known now
    struct Piece { uint64_t begin, end; int64_t ms; };
    struct Row { int rate, channels; std::vector<Piece> frames; };
    std::vector<Row> aac;                       // every AAC track with its single frames, only if units
    std::vector<Piece> shown;                   // the pictures of units
    double units = 0;                           // not 0: there is also H.264 or HEVC with so many pictures per second, which has to be solved the other way
    size_t first = 0;                           // pictures left out in front of the first keyframe, if that is known

    std::function<media::Copied(media::Sink &to, const char *format, bool pictures, bool sound)> write;
};

std::optional<Streams> find_matroska(Work &w, std::vector<std::string> &notes);
std::optional<Streams> find_stream(Work &w, const Sign &sign);      // what FFmpeg reads without further ado
std::string title(const std::string &codec);    // the name for people

}
