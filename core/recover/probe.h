// Quick evidence for formats that name themselves, from a look at part of the file.
#pragma once
#include "../analysis/source.h"
#include <span>
#include <string>

namespace uncorrupt {

struct Sign {
    double share;                               // of the bytes looked at that this format explains
    std::string name;                           // for people
    const char *demuxer = nullptr;              // FFmpeg's name, if that can read it without further ado
    uint64_t from = 0, to = 0;                  // where it lies in the file
};
std::vector<Sign> probe(Source &src);           // best first
std::vector<uint64_t> flac_frames(std::span<const uint8_t> d);      // each header has a checksum of its own, so these are certain

}
