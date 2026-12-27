// Work out the H.264 parameter-set fields that shape slice headers, from the slice headers alone.
// Every hypothesis is scored in bits: how much better does it predict the header bits than chance?
#pragma once
#include "bits.h"
#include "h264.h"
#include "nal.h"

namespace uncorrupt {

struct Slice {
    static constexpr size_t HEAD = 96;          // bytes of a unit looked at
    explicit Slice(std::span<const uint8_t> unit);      // whole unit or its first HEAD bytes, at least one
    Bits reader() const { return Bits(bits.data(), n, pos); }      // stands behind the pps id
    uint8_t header, ref;
    bool idr, starts;                           // starts: begins a picture
    char type;                                  // P B I, p i for the switching types
    uint32_t first_mb, pps;
    uint16_t pos, n;
    std::array<uint8_t, HEAD> bits{};           // without emulation prevention
};
Slice read_slice(Source &src, const Unit &u);

struct Picture { size_t first, count; };        // range in a list of slices
std::vector<Picture> pictures(std::span<const Slice> slices);

struct Guess {
    double score;
    Config cfg;
};
// Ranked settings with everything the headers can tell. Up to keep, plus up to 2 with the other POC type.
std::vector<Guess> infer(std::span<const Slice> slices, size_t keep = 6);

// The functions below take the first slice of each picture.
// Pictures to keep when chance matches are dropped: illegal headers, or odd pictures without which the counters run more smoothly.
std::vector<size_t> consistent(std::span<const Slice> pics, const Config &cfg);
// Presentation index per picture, from its order count within each group.
std::vector<size_t> order(std::span<const Slice> pics, const Config &cfg);

// Could this be a slice of the solved stream? For units the scanner was not sure about.
bool readable(Source &src, const Unit &u, const Config &cfg);
// The units without chance matches in the sound: those that touch no other one and that the stream around them has no place
// for. vcl: those of them that are slices, read into slices.
std::vector<Unit> fitting(std::span<const Unit> units, std::span<const Unit> vcl, std::span<const Slice> slices, const Config &cfg);
// Of the units added in a second look, keep those that close a jump in the frame counter.
std::vector<Unit> missing(Source &src, std::span<const Unit> before, std::span<const Unit> after, const Config &cfg);

}
