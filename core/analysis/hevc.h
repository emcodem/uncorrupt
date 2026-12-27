// HEVC without parameter sets: slice headers, synthetic parameter sets, and the search for the settings.
// The symbol parser (hevc_parse.cpp) is the judge: with the right settings a slice ends exactly on its stop bit.
#pragma once
#include "../uncorrupt.h"
#include "nal.h"
#include <array>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace uncorrupt::hevc {

constexpr bool idr(int kind) { return kind == 19 || kind == 20; }
constexpr bool irap(int kind) { return kind >= 16 && kind < 24; }      // can be shown without earlier pictures
constexpr bool leading(int kind) { return kind >= 6 && kind <= 9; }    // shown before the keyframe it follows

struct Rbsp {                                   // a unit without emulation prevention
    Rbsp() = default;
    explicit Rbsp(std::span<const uint8_t> unit);
    std::vector<uint8_t> b;
    std::vector<uint32_t> cuts;                 // where the removed bytes were in the unit
    size_t size = 0;                            // of all of it, in case b is only the beginning
    int kind() const { return b[0] >> 1 & 63; }
    bool starts() const { return b[2] >> 7; }   // begins a picture
};
using Slices = std::vector<Rbsp>;               // of one picture

struct Layout {                                 // what slice headers consist of
    int extra = 0, output = 0, poc = 8, nsets = 0, rps_bits = 0, lt = 0, tmvp = 0, sao = 1, lists_mod = 0, cabac_init = 0, wp = 0, wb = 0,
        n0 = 1, n1 = 1, chroma_off = 0, deblock_override = 0, lf = 1, wpp = 0, addr = 0, dependent = 0, lt_sps = 0;      // lt_sps: long-term pictures listed in the SPS, only known from stored parameter sets
    std::array<uint8_t, 64> held{};             // pictures each named reference list holds, 0: unknown
};

struct Header {
    struct Ref { int16_t distance; bool used; };
    bool unsure = false;                        // refers to a list that is lost: only poc and type are known
    bool over = false, listed = false;     // over: brings its own reference counts; listed: and its own list
    uint8_t type = 2;                           // B P I
    int addr = 0, poc = -1, set = -1, predicted = -1, curr = 0;      // -1: not in there
    int n0 = 1, n1 = 1, sao_luma = 0, sao_chroma = 0, cabac_init = 0, mvd0 = 0, merge = 5, delta = 0;
    uint32_t entries = 0, row = 0;              // separately coded rows, size of the first
    uint32_t rps_at = 0, rps_end = 0, end = 0;  // bits
    uint32_t start = 0;                         // first byte of the slice data
    uint8_t nrefs = 0;
    std::array<Ref, 16> refs{};
};
// Nothing if it is not legal. Lists kept in the lost SPS leave two unknowns: held, how many pictures the named list holds, and
// npred, the length of the list this one is predicted from. Without npred such headers are unsure.
std::optional<Header> header(const Rbsp &b, const Layout &l, int held = 0, int npred = -1);

struct Settings : vr_hevc_params {
    Settings();
    int dependent = -1;                         // slices may depend on earlier ones, -1: unknown
    int init_qp = 26, n0 = 1, n1 = 1;
};

struct Solution { Settings f; Layout h; std::string inter, keys; };      // inter, keys: slices that end on their last bit

// Everything a decoder needs to know.
struct Config {
    Config() = default;
    Config(const Settings &f, const Layout &h);
    Settings f;
    Layout h;
    int width = 0, height = 0, bit_depth = 8, max_refs = 15;
    int crop_right = 0, crop_bottom = 0, full_range = 0, chroma_qp = 0, chroma_cr = 0, hdr = 0, scaling = 0, deblock_off = 0, reorder = 0;
    int strong_intra = 0, merge_level = 2, sublayers = 1, pps_id = 0;
    bool depth_open = false;                    // another bit depth reads equally well
    bool tiles = false;                         // which our own parser cannot read; only known from stored parameter sets
    std::vector<uint8_t> ready;                 // stored parameter sets (headers.h) with start codes. Everything else here then only describes them
    // Header style of Apple's hardware encoder, seen in every iPhone and iPad so far. A hint for what no decoder can check.
    bool apple() const { return h.poc == 11 && h.wpp && !h.lf && !h.nsets && !f.sign_hiding && !f.transform_skip; }
    std::vector<uint8_t> headers() const;       // VPS, SPS and PPS with start codes
};

struct Reading { std::optional<Header> head; float share = 0; };      // share of the slice's own bits that read correctly, 1: exact
Reading read(const Rbsp &b, const Config &c);

// How the search does many things at once: f(0) ... f(n - 1) in any order, on any number of threads. May throw to stop everything.
struct Runner {
    std::function<void(size_t n, const std::function<void(size_t)> &f)> each;
    std::function<void(double share)> progress;      // of the effort allowed, called on the calling thread. Optional
    std::function<void(const std::string &)> note;   // for whoever wants to follow. Optional
};

constexpr size_t LOOK = 60;                     // pictures solve() makes use of
std::vector<Solution> solve(const Runner &run, std::span<const Slices> pics);      // the first ones, best settings first

// Settles what the test slices left open. many: some pictures of several slices, if there are any. look: the first keyframes, then the largest others.
struct Refined { Config cfg; std::string exact; };
Refined refine(const Runner &run, std::span<const Solution> sols, std::span<const Slices> many, std::span<const Rbsp> look);

// Presentation index per picture. kinds, layers: first two header bytes decoded; pocs: -1 if the picture has none.
struct Stamp { int kind, layer, poc; };
std::vector<int64_t> order(std::span<const Stamp> pics, int log2_poc);

struct Lists { std::vector<Header::Ref> neg, pos; };      // distances as positive numbers, nearest first
std::vector<uint8_t> insert(const Rbsp &b, const Header &h, const Lists &l);      // the unit with this reference list written into it

}
