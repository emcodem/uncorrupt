#include "nal.h"
#include "bits.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <queue>
#include <unordered_map>

namespace uncorrupt {
namespace {

bool avc_vcl(uint8_t h) { return (h & 31) == 1 || (h & 31) == 5; }

constexpr std::array<bool, 256> avc_headers()
{
    std::array<bool, 256> ok{};
    for (int h = 0; h < 128; ++h) {
        const int type = h & 31, ref = h >> 5;
        if (type == 1) ok[size_t(h)] = true;
        if (type == 5 || type == 7 || type == 8) ok[size_t(h)] = ref != 0;
        if (type == 6 || (type >= 9 && type <= 12)) ok[size_t(h)] = ref == 0;
    }
    return ok;
}

std::optional<Signature> avc_signature(std::span<const uint8_t> b)
{
    if (!avc_vcl(b[0])) return Signature{b[0]};
    const auto s = slice_start(b);
    if (!s) return {};
    return Signature{b[0], uint8_t(s->type), uint16_t(s->pps), s->first_mb == 0};
}

constexpr std::array<bool, 256> hevc_headers()
{
    std::array<bool, 256> ok{};
    for (int h = 0; h < 128; h += 2) { const int t = h >> 1; ok[size_t(h)] = t < 10 || (t >= 16 && t < 22) || (t >= 32 && t < 41); }
    return ok;
}

constexpr std::array<bool, 256> hevc_layers()   // base layer, any temporal one
{
    std::array<bool, 256> ok{};
    for (size_t h = 1; h < 8; ++h) ok[h] = true;
    return ok;
}

std::optional<Signature> hevc_signature(std::span<const uint8_t> b)
{
    if (b.size() < 2) return {};
    const int type = b[0] >> 1;
    if (type >= 32) return Signature{b[0], b[1]};
    Bits r(b.subspan(2, std::min<size_t>(b.size() - 2, 14)));
    const bool first = r.u(1);
    if (type >= 16 && type < 24) r.u(1);
    const uint32_t pps = r.ue();
    if (r.over || pps > 63) return {};
    return Signature{b[0], b[1], uint16_t(pps), first};
}

// Calls f(i, b, have) for zero bytes i in [from, to) - everything looked for here starts with one. b points at it and
// has at least `look` readable bytes, fewer only at the end of the input. f returns where to go on.
template <class F> void zeros(Source &src, uint64_t from, uint64_t to, size_t look, F f)
{
    if (from >= to) return;
    std::vector<uint8_t> buf(size_t(std::max<uint64_t>(look, std::min<uint64_t>(src.chunk(), to - from + look))));
    while (from < to) {
        const size_t len = src.read(from, buf.data(), buf.size());
        if (!len) return;
        const bool last = len < buf.size() || from + len >= src.size();
        const uint64_t stop = std::min<uint64_t>(last ? len : len - look + 1, to - from);
        uint64_t i = 0;
        while (i < stop) {
            const uint8_t *b = buf.data() + size_t(i);
            if (*b) {
                b = static_cast<const uint8_t *>(std::memchr(b, 0, size_t(stop - i)));
                if (!b) { i = stop; break; }
                i = uint64_t(b - buf.data());
            }
            i = f(from + i, b, len - size_t(i)) - from;
        }
        from += i;
    }
}

// How many positions from b on can be passed at once because only zeros follow. Nothing but zeros is no unit in any codec.
size_t idle(const uint8_t *b, size_t have)
{
    size_t k = 0;
    for (uint64_t w; k + 8 <= have; k += 8) { std::memcpy(&w, b + k, 8); if (w) break; }
    return k ? k - 5 : 0;
}

uint32_t length24(const uint8_t *b) { return uint32_t(b[1]) << 16 | uint32_t(b[2]) << 8 | b[3]; }

bool header_ok(const Codec &c, const uint8_t *b, size_t have)
{
    return have > 4 && c.header_ok[b[4]] && (!c.second_ok || (have > 5 && (*c.second_ok)[b[5]]));
}

struct Candidate {
    uint64_t pos;
    uint32_t size;
    uint32_t sig;                               // index into the signatures seen
    uint8_t padding;                            // zeros at the end, 65 for more than 64
    bool legal, follows;
    uint64_t end() const { return pos + 4 + size; }
};
constexpr uint32_t NONE = ~uint32_t(0);

struct SigHash {
    size_t operator()(const Signature &s) const { return std::hash<uint32_t>()(uint32_t(s.header) | uint32_t(s.kind) << 8 | uint32_t(s.pps) << 16 | uint32_t(s.starts) << 31); }
};

// Everything that has a plausible length and header and is legal inside.
std::vector<Candidate> candidates(Source &src, const Codec &codec, uint32_t max_size, std::vector<Signature> &sigs)
{
    const uint64_t n = src.size();
    std::vector<Candidate> c;
    std::unordered_map<Signature, uint32_t, SigHash> index;
    using Ending = std::pair<uint64_t, uint32_t>;
    std::priority_queue<Ending, std::vector<Ending>, std::greater<>> open;      // candidates by where they end
    // the run of zeros last seen, the last illegal sequence, and the last one that ended before that run
    int64_t run = -1, zero = -2, bad = -1, bad_before = -1;
    auto close = [&](uint64_t upto) {
        for (; !open.empty() && open.top().first <= upto; open.pop()) {
            Candidate &x = c[open.top().second];
            const int64_t end = int64_t(open.top().first), pad = zero >= end - 1 ? end - run : 0;
            x.padding = uint8_t(std::min<int64_t>(pad, 65));
            x.legal = (pad ? bad_before : bad) < int64_t(x.pos) + 4;
        }
    };
    zeros(src, 0, n, 40, [&](uint64_t i, const uint8_t *b, size_t have) {
        close(i);
        if (int64_t(i) != zero + 1) { run = int64_t(i); bad_before = bad; }
        if (const size_t k = idle(b, have)) { zero = bad = int64_t(i + k) - 1; return i + k; }
        zero = int64_t(i);
        if (have > 2 && !b[1] && b[2] < 3) bad = zero;
        if (header_ok(codec, b, have)) {
            const uint32_t size = length24(b);
            if (size >= 2 && size <= max_size && size <= n - i - 4) {
                const auto s = codec.sig({b + 4, std::min<size_t>({size, have - 4, 36})});
                uint32_t id = NONE;
                if (s) { const auto r = index.try_emplace(*s, uint32_t(sigs.size())); if (r.second) sigs.push_back(*s); id = r.first->second; }
                open.push({i + 4 + size, uint32_t(c.size())});
                c.push_back({i, size, id, 0, false, false});
            }
        }
        return i + 1;
    });
    close(n);
    auto at = [&](uint64_t p) { const auto k = std::lower_bound(c.begin(), c.end(), p, [](const Candidate &x, uint64_t v) { return x.pos < v; }); return k != c.end() && k->pos == p ? &*k : nullptr; };
    for (Candidate &x : c) if (Candidate *y = at(x.end())) x.follows = y->follows = true;
    std::erase_if(c, [&](const Candidate &x) {
        // some cameras pad with zeros, but padding only counts next to other units
        if (x.padding && (x.padding > 64 || x.size - x.padding <= 2 || !(x.follows || x.end() == n))) return true;
        return !x.legal || x.sig == NONE || (codec.delimiter(sigs[x.sig].header) && x.size + 4 != codec.aud);
    });
    return c;
}

}

const Codec AVC = {avc_headers(), {}, 6, avc_signature, avc_vcl,
                   [](uint8_t h) { return (h & 31) == 5; }, [](uint8_t h) { return (h & 31) == 9; }};

const Codec HEVC = {hevc_headers(), hevc_layers(), 7, hevc_signature, [](uint8_t h) { return h >> 1 < 32; },
                    [](uint8_t h) { return h >> 1 >= 16 && h >> 1 < 24; }, [](uint8_t h) { return h >> 1 == 35; }};

std::optional<SliceStart> slice_start(std::span<const uint8_t> b)
{
    Bits r(b.subspan(1, std::min<size_t>(b.size() - 1, 23)));
    const uint32_t mb = r.ue(), type = r.ue(), pps = r.ue();
    if (r.over || mb > 36864 || type > 9 || pps > 255) return {};
    if ((b[0] & 31) == 5 && type % 5 != 2 && type % 5 != 4) return {};
    return SliceStart{mb, type, pps};
}

std::vector<Unit> annexb(Source &src)
{
    const uint64_t n = src.size();
    std::vector<Unit> out;
    uint64_t run = 0, next = 0, start = 0;      // current run of zeros is [run, next)
    bool any = false;
    auto finish = [&](uint64_t end, uint64_t last) { if (any && last > start + 3) out.push_back({start, end, last - start - 3, 3}); };
    zeros(src, 0, n, 4, [&](uint64_t i, const uint8_t *b, size_t have) {
        if (i != next) run = i;
        next = i + std::max<size_t>(idle(b, have), 1);
        if (have > 3 && !b[1] && b[2] == 1) { finish(i, run); start = i; any = true; }
        return next;
    });
    finish(n, n && next == n ? run : n);
    return out;
}

std::vector<Unit> length_prefixed(Source &src, const Codec &codec, uint32_t max_size, const std::function<bool(std::span<const uint8_t>)> &drop)
{
    if (src.size() < 8) return {};
    std::vector<Signature> sigs;
    std::vector<Candidate> c = candidates(src, codec, max_size, sigs);
    if (drop) {
        std::vector<uint8_t> b(1024);
        std::erase_if(c, [&](const Candidate &x) { return drop({b.data(), src.read(x.pos + 4, b.data(), std::min<size_t>(x.size, b.size()))}); });
    }
    if (c.empty()) return {};

    // Dynamic programming from the back: the best score of everything from candidate i on, and whether i is part of it.
    const size_t n = c.size();
    std::vector<uint32_t> after(n), common(sigs.size()), chained(sigs.size()), taken;
    std::vector<bool> joined(n), behind(n), take(n), inside(n);
    std::vector<double> best(n + 1);
    for (size_t i = 0; i < n; ++i) {
        const auto k = std::lower_bound(c.begin() + ptrdiff_t(i), c.end(), c[i].end(), [](const Candidate &x, uint64_t v) { return x.pos < v; });
        after[i] = uint32_t(k - c.begin());
        joined[i] = k != c.end() && k->pos == c[i].end();
        if (joined[i]) behind[after[i]] = true;
        ++common[c[i].sig];
        if (joined[i]) ++chained[c[i].sig];
    }
    std::vector<uint32_t> seen = common;
    std::optional<uint16_t> pps;
    for (int round = 0; round < 2; ++round) {
        uint64_t total = 1;
        for (uint32_t k : chained) total += k;
        auto rarity = [&](uint32_t s) { return std::min(14.0, 2 * std::log2(seen[s] ? double(seen[s]) : 0.5)); };
        // Within a large picture chance finds several units, legal like everything in there. Together they must not outweigh it.
        uint64_t reach = 0;
        for (size_t i = 0; pps && i < n; ++i) {
            const Signature &g = sigs[c[i].sig];
            const bool familiar = codec.vcl(g.header) && g.starts && g.pps == *pps && (codec.key(g.header) || seen[c[i].sig] > 2);
            inside[i] = !familiar && c[i].end() <= reach;
            if (familiar) reach = std::max(reach, c[i].end());
        }
        for (size_t i = n; i--;) {
            const uint32_t s = c[i].sig;
            const Signature &g = sigs[s];
            const bool vcl = codec.vcl(g.header), key = codec.key(g.header);
            double w = (joined[i] ? 2 : -8) + 14 * std::min(1.0, double(4 * uint64_t(chained[s])) / double(total)) + rarity(s);
            w += std::min(joined[i] ? 400.0 : inside[i] ? 16.0 : 40.0, double(c[i].size + 4) / 4096);      // skipping it would leave that much unexplained
            // the last slice of a picture, right behind the one before it, is no chance match, however few there are
            if (vcl && !g.starts) w += behind[i] && !joined[i] ? 8 : -4;
            // a keyframe using the stream's own pps: rare signature, but ~1 in 2M by chance
            if (pps && key && g.starts && g.pps == *pps) w += 8 + std::max(0.0, std::min(14.0, 2 * std::log2(double(common[s]))) - rarity(s));
            // rare picture types of a known stream
            if (pps && vcl && !key && g.starts && g.pps == *pps && common[s] >= 4) w += 5 + 2 * std::log2(double(common[s])) - rarity(s);
            if (!vcl && !joined[i]) w -= 12;
            const double t = w + best[after[i]];
            take[i] = t > best[i + 1];
            best[i] = take[i] ? t : best[i + 1];
        }
        taken.clear();
        for (size_t i = 0; i < n;) if (take[i]) { taken.push_back(uint32_t(i)); i = after[i]; } else ++i;
        // second round: learned signatures, and the pps most slices use (the first one seen among equals)
        std::fill(chained.begin(), chained.end(), 0);
        std::vector<std::pair<uint16_t, uint32_t>> use;
        for (uint32_t i : taken) {
            const Signature &g = sigs[c[i].sig];
            ++chained[c[i].sig];
            if (!codec.vcl(g.header)) continue;
            const auto k = std::find_if(use.begin(), use.end(), [&](const auto &x) { return x.first == g.pps; });
            if (k == use.end()) use.push_back({g.pps, 1}); else ++k->second;
        }
        seen = chained;
        pps.reset();
        if (!use.empty()) pps = std::max_element(use.begin(), use.end(), [](const auto &a, const auto &b) { return a.second < b.second; })->first;
    }
    std::vector<Unit> out;
    out.reserve(taken.size());
    for (uint32_t i : taken) out.push_back({c[i].pos, c[i].end(), c[i].size - c[i].padding, 4});
    return out;
}

std::vector<Unit> fill(Source &src, std::span<const Unit> units, const Codec &codec, const std::function<bool(const Unit &)> &accept)
{
    const uint64_t n = src.size();
    std::vector<Unit> out(units.begin(), units.end());
    uint64_t p = 0, zlo = 0, zhi = 0;           // [zlo, zhi): zeros found by the last trim, so that long padding is read once
    auto trim = [&](uint64_t from, uint64_t to) {
        uint8_t b[256];
        const uint64_t known = zlo, border = zhi;
        zhi = to;
        while (to > from) {
            if (to > known && to <= border) { zhi = std::max(zhi, border); return zlo = known; }
            size_t k = size_t(std::min<uint64_t>(sizeof b, to - from));
            k = src.read(to - k, b, k);
            const size_t all = k;
            while (k && !b[k - 1]) --k;
            to -= all - k;
            if (k || !all) break;
        }
        return zlo = to;
    };
    auto gap = [&](uint64_t s) {
        if (n < 6) return;
        zeros(src, p, std::min(s, n - 5), 44, [&](uint64_t i, const uint8_t *b, size_t have) {
            if (const size_t k = idle(b, have)) return i + k;
            const uint64_t size = length24(b), r = i + 4 + size;
            if (!header_ok(codec, b, have) || !codec.vcl(b[4]) || size <= 2 || r > s || r > n) return i + 1;
            if (!codec.sig({b + 4, size_t(std::min<uint64_t>({size, have - 4, 40}))})) return i + 1;
            const Unit u{i, r, trim(i + 4, r) - i - 4, 4};
            if (u.size <= 2 || (u.size < 40 && !codec.sig({b + 4, size_t(u.size)})) || !accept(u)) return i + 1;
            out.push_back(u);
            return p = r;
        });
    };
    for (const Unit &u : units) { gap(u.pos); p = std::max(p, u.end); }
    gap(n);
    std::stable_sort(out.begin(), out.end(), [](const Unit &a, const Unit &b) { return a.pos < b.pos; });
    return out;
}

bool escaped(Source &src, uint64_t from, uint64_t to)
{
    bool ok = true;
    zeros(src, from, to, 3, [&](uint64_t i, const uint8_t *b, size_t have) {
        if (have > 2 && i + 2 < to && !b[1] && b[2] < 3) { ok = false; return to; }
        return i + 1;
    });
    return ok;
}

}
