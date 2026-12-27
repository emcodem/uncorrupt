// Find NAL units in arbitrary bytes: start codes, or length-prefixed units mixed with other data.
#pragma once
#include "source.h"
#include <array>
#include <functional>
#include <optional>
#include <span>

namespace uncorrupt {

struct Unit {
    uint64_t pos, end;                          // including the start code or length in front, and any padding
    uint64_t size;                              // of the NAL unit itself, without zeros at its end
    uint8_t prefix;                             // 3 after a start code, 4 after a length
    uint64_t data() const { return pos + prefix; }
};

// What stays the same between units of one stream.
struct Signature {
    uint8_t header = 0;                         // first byte
    uint8_t kind = 0;                           // H.264: slice type. HEVC: second byte
    uint16_t pps = 0;
    bool starts = false;                        // slices: first of its picture
    bool operator==(const Signature &) const = default;
};

struct Codec {
    std::array<bool, 256> header_ok;
    std::optional<std::array<bool, 256>> second_ok;      // for codecs with two header bytes
    unsigned aud;                               // length of a delimiter including its prefix
    std::optional<Signature> (*sig)(std::span<const uint8_t>);      // gets at most 40 bytes, nothing if illegal
    bool (*vcl)(uint8_t);
    bool (*key)(uint8_t);
    bool (*delimiter)(uint8_t);
};
extern const Codec AVC, HEVC;

struct SliceStart { uint32_t first_mb, type, pps; };
std::optional<SliceStart> slice_start(std::span<const uint8_t> unit);      // H.264; the first 24 bytes are enough

std::vector<Unit> annexb(Source &src);

// Best non-overlapping set of [u32 length][NAL] units. drop: called with up to 1024 bytes of a unit, true to rule it out.
std::vector<Unit> length_prefixed(Source &src, const Codec &codec = AVC, uint32_t max_size = 8 << 20,
                                  const std::function<bool(std::span<const uint8_t>)> &drop = {});

// Second look at the space between known units: take whatever the finished settings can read.
std::vector<Unit> fill(Source &src, std::span<const Unit> units, const Codec &codec, const std::function<bool(const Unit &)> &accept);

// Whether [from, to) is free of 00 00 00 / 00 00 01 / 00 00 02, which never occur inside a unit.
bool escaped(Source &src, uint64_t from, uint64_t to);

}
