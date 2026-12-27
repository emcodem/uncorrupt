// Matroska and WebM without their header: blocks say which track they belong to and when they are shown, but not what they are.
#include "streams.h"
#include "../analysis/bits.h"
#include "../analysis/window.h"
#include "play.h"
#include <bit>
#include <cmath>
#include <map>
#include <numeric>
#include <set>

namespace uncorrupt {
namespace {

struct Block { uint64_t begin, end; int64_t ms; bool key; int track; };
struct Found { media::Stream stream; std::vector<Block> blocks; };

struct Vint { uint64_t value = 0; unsigned size = 0; };      // size 0: none
Vint vint(std::span<const uint8_t> b)
{
    if (b.empty() || !b[0]) return {};
    const unsigned k = unsigned(std::countl_zero(b[0])) + 1;
    if (b.size() < k) return {};
    uint64_t v = b[0] & (0xffu >> k);
    for (unsigned i = 1; i < k; ++i) v = v << 8 | b[i];
    return {v, k};
}

template <class T> T median(std::vector<T> v) { std::nth_element(v.begin(), v.begin() + ptrdiff_t(v.size() / 2), v.end()); return v[v.size() / 2]; }

constexpr uint32_t CLUSTER = 0x1f43b675, CUES = 0x1c53bb6b, TAGS = 0x1254c367;

class Blocks {
public:
    explicit Blocks(Source &src) : d(src) {}
    std::vector<Block> all()
    {
        // tracks are learned from blocks with a valid successor; damage may hide a successor later
        std::map<int, size_t> count;
        size_t sum = 0;
        for (uint64_t p = 0; (p = next(p, d.size)) < d.size;) {
            const auto b = at(p);
            if (b && follows(b->end)) ++count[b->track], ++sum, p = b->end; else ++p;
        }
        for (const auto &[t, n] : count) if (n >= std::max<size_t>(3, sum / 200)) known.insert(t);
        std::vector<Block> out;
        std::optional<int64_t> base;
        size_t lead = 0;                        // blocks before the first cluster header
        for (uint64_t p = 0; (p = next(p, d.size)) < d.size;) {
            if (d.from(p, 1)[0] == 0x1f) {
                if (const auto t = cluster(p)) { if (!base) lead = out.size(); base = t; }
                continue;
            }
            const auto b = at(p);
            if (!b || !known.count(b->track) || (!follows(b->end) && (b->end - b->begin > 1 << 20 || hides(p + 1, b->end)))) { ++p; continue; }
            out.push_back(*b);
            out.back().ms += base.value_or(0);
            p = b->end;
        }
        if (!base) lead = out.size();
        // what looks like a block by chance has a time that fits none around it
        std::vector<Block> kept;
        int64_t late = INT64_MIN;
        size_t early = 0;
        for (size_t i = 0; i < out.size(); ++i) {
            bool near = false;
            for (size_t k = i - std::min<size_t>(3, i); k < std::min(out.size(), i + 4); ++k) near = near || (k != i && (k < lead) == (i < lead) && std::abs(out[k].ms - out[i].ms) < 3000);
            if (!near) continue;
            kept.push_back(out[i]);
            if (i < lead) late = std::max(late, out[i].ms), ++early;
        }
        if (base) for (size_t i = 0; i < early; ++i) kept[i].ms += first - late - 1;      // these only know their relative time
        return kept;
    }
private:
    Window d;
    std::set<int> known;
    int64_t first = 0;                          // time of the first cluster
    bool any = false;

    uint64_t next(uint64_t p, uint64_t to)      // the next place that could be a block or a cluster
    {
        while (p + 4 <= to) {
            const auto b = d.from(p, 4);
            const size_t n = size_t(std::min<uint64_t>(b.size(), to - p));
            for (size_t i = 0; i + 4 <= n; ++i) if (((b[i] == 0xa3 || b[i] == 0xa1) && b[i + 1] >= 0x10) || (b[i] == 0x1f && big32(&b[i]) == CLUSTER)) return p + i;
            p += n - 3;
        }
        return to;
    }
    std::optional<Block> at(uint64_t p)
    {
        const auto b = d.from(p, 16);
        if (b.size() < 8 || (b[0] != 0xa3 && b[0] != 0xa1)) return {};
        const Vint n = vint(b.subspan(1));
        const size_t s = 1 + n.size;
        if (!n.size || n.value < 5 || p + s + n.value > d.size || s + 4 > b.size() || b[s] <= 0x80 || b[s] > 0x90 || b[s + 3] & 6) return {};
        return Block{p + s + 4, p + s + n.value, int16_t(b[s + 1] << 8 | b[s + 2]), (b[s + 3] & 0x80) != 0 || b[0] == 0xa1, b[s] & 0x7f};
    }
    bool follows(uint64_t p, bool deep = true)
    {
        for (int i = 0; i < 2; ++i) {           // a group can say how long its block lasts and what it builds on
            const auto b = d.from(p, 3);
            if (b.size() < 3 || (b[0] != 0x9b && b[0] != 0xfb) || b[1] < 0x81 || b[1] > 0x88) break;
            p += 2 + (b[1] & 15);
        }
        if (p >= d.size) return p == d.size;
        if (const auto b = at(p)) return !deep || follows(b->end, false);
        const auto b = d.from(p, 12);
        if (b.size() >= 4 && (big32(b.data()) == CLUSTER || big32(b.data()) == CUES || big32(b.data()) == TAGS)) return true;
        if (b[0] != 0xa0) return false;         // a group with a block in it
        const Vint n = vint(b.subspan(1));
        return n.size && at(p + 1 + n.size);
    }
    bool hides(uint64_t p, uint64_t to)         // a good block inside what looks like one
    {
        for (; (p = next(p, to)) < to; ++p) if (const auto b = at(p); b && known.count(b->track) && follows(b->end)) return true;
        return false;
    }
    std::optional<int64_t> cluster(uint64_t &p)      // its time; moves on to what is in it
    {
        std::optional<int64_t> time;
        uint64_t q = p + 4 + vint(d.from(p + 4, 8)).size;
        p += 4;
        for (;;) {
            const auto b = d.from(q, 80);
            if (b.empty() || !std::strchr("\xe7\xab\xa7\xec\xbf", b[0]) || !b[0]) break;
            const Vint n = vint(b.subspan(1));
            if (!n.size || n.value > 64 || 1 + n.size + n.value > b.size()) break;
            if (b[0] == 0xe7) { int64_t t = 0; for (size_t i = 0; i < n.value; ++i) t = t << 8 | b[1 + n.size + i]; time = t; }
            p = q += 1 + n.size + n.value;
        }
        if (time && !any) first = *time, any = true;
        return time;
    }
};

// ---- what is in them ----

// AV1 is recognised by its structure alone, because not every build has a decoder for it. Returns the sequence header,
// which is all that the new file needs, and the size it names.
std::optional<media::Stream> av1(std::span<const uint8_t> b)
{
    media::Stream s;
    for (size_t p = 0; p < b.size();) {         // units that each name their size have to end where the packet does
        const uint8_t h = b[p];
        const int type = h >> 3 & 15;
        if (h & 0x81 || !(h & 2) || !type || (type > 8 && type != 15)) return {};
        size_t q = p + 1 + (h >> 2 & 1), n = 0;
        for (int i = 0;; ++i, ++q) { if (i > 4 || q >= b.size()) return {}; n |= size_t(b[q] & 127) << 7 * i; if (b[q] < 128) break; }
        if (n > b.size() - ++q) return {};      // n can have 35 bits
        if (type == 1 && s.config.empty()) {
            s.config.assign(b.begin() + ptrdiff_t(p), b.begin() + ptrdiff_t(q + n));
            Bits r(b.subspan(q, n));
            r.u(4);                             // profile; whether it is a single picture
            if (r.u(1)) r.u(5);
            else {
                if (r.u(1)) return {};          // timing details: no recorder seen so far writes them
                const bool delay = r.u(1);
                const uint32_t points = r.u(5) + 1;
                for (uint32_t i = 0; i < points; ++i) { r.u(12); if (r.u(5) > 7) r.u(1); if (delay && r.u(1)) r.u(4); }
            }
            const uint32_t x = r.u(4) + 1, y = r.u(4) + 1;
            s.width = int(r.u(x)) + 1; s.height = int(r.u(y)) + 1;
            if (r.over || s.width < 16 || s.height < 16) return {};
        }
        p = q + n;
    }
    s.codec = "av1";
    return s.config.empty() ? std::nullopt : std::optional(s);
}

class Naming {
public:
    Naming(Work &w, const std::vector<Block> &b) : w(w), b(b) {}
    std::optional<media::Stream> run()
    {
        std::vector<size_t> keys;
        for (size_t i = 0; i < b.size() && keys.size() < 5; ++i) if (b[i].key) keys.push_back(i);
        if (keys.empty()) keys = {0};
        for (size_t k : keys) if (auto s = picture(k)) return s;      // one bad packet must not decide
        if (auto s = mp3()) return s;
        if (auto s = aac()) return s;
        return opus();                          // last, because it takes nearly anything
    }
    // H.264 or HEVC: every block is filled by units with their sizes in front.
    bool units()
    {
        size_t good = 0;
        const size_t n = std::min<size_t>(b.size(), 20);
        for (size_t i = 0; i < n; ++i) {
            uint64_t p = b[i].begin;
            for (uint8_t h[5]; p + 5 < b[i].end && w.src.read(p, h, 5) == 5 && !(h[4] & 0x80) && big32(h) > 1; ) p += 4 + uint64_t(big32(h));
            good += p == b[i].end;
        }
        return good * 10 > n * 9;
    }
private:
    Work &w;
    const std::vector<Block> &b;
    std::vector<uint8_t> load(size_t i) { return read(w.src, b[i].begin, b[i].end); }

    std::optional<media::Stream> picture(size_t key)
    {
        const std::vector<uint8_t> k = load(key);
        if (k.size() < 11) return {};
        const char *codec = k[0] >> 6 == 2 && ((k[1] == 0x49 && k[2] == 0x83 && k[3] == 0x42) || (k[2] == 0x49 && k[3] == 0x83 && k[4] == 0x42)) ? "vp9" : k[3] == 0x9d && k[4] == 1 && k[5] == 0x2a ? "vp8" : nullptr;
        if (!codec) return av1(k);
        media::Trial dec(codec);
        media::Stream s;
        size_t good = 0, n = 0;
        for (size_t i = key; i < std::min(b.size(), key + 30); ++i, ++n) {
            const auto got = dec.feed(load(i));
            good += !got.refused && got.said.empty();
            if (!s.width && !got.images.empty()) s.codec = codec, s.width = got.images[0].width(), s.height = got.images[0].height(), s.format = got.images[0].pixels();
        }
        return s.width && double(good) > .8 * double(n) ? std::optional(s) : std::nullopt;
    }

    // Opus packets carry no marker, but one stream keeps the same mode byte and always decodes.
    std::optional<media::Stream> opus()
    {
        std::map<int, size_t> modes;
        uint64_t bytes = 0;
        for (const Block &x : b) { uint8_t t; w.src.read(x.begin, &t, 1); ++modes[t & 0xfc]; bytes += x.end - x.begin; }
        const auto top = std::max_element(modes.begin(), modes.end(), [](const auto &a, const auto &b) { return a.second < b.second; });
        if (double(top->second) <= .5 * double(b.size()) || bytes / b.size() >= 2000) return {};
        media::Stream s{"opus", {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, uint8_t(top->first & 4 ? 2 : 1), 0x38, 1, 0x80, 0xbb, 0, 0, 0, 0, 0}, 0, 0, -1, 48000, top->first & 4 ? 2 : 1, 960};
        const int mode = top->first >> 3;       // the length of a frame
        s.samples = mode < 12 ? std::array{480, 960, 1920, 2880}[size_t(mode & 3)] : mode < 16 ? std::array{480, 960}[size_t(mode & 1)] : 120 << (mode & 3);
        return heard(s, .95);
    }

    std::optional<media::Stream> mp3()
    {
        const std::vector<uint8_t> k = load(b.size() / 2);
        if (k.size() < 24 || k[0] != 0xff || (k[1] != 0xfb && k[1] != 0xfa && k[1] != 0xf3)) return {};
        return heard({"mp3", {}, 0, 0, -1, 0, 0, k[1] == 0xf3 ? 576 : 1152}, .5);
    }

    std::optional<media::Stream> heard(media::Stream s, double enough)
    {
        media::Trial dec(s.codec, s.config);
        size_t good = 0, n = std::min<size_t>(60, b.size());
        for (size_t i = 0; i < n; ++i) {
            const auto got = dec.feed(load(i));
            good += !got.refused && got.said.empty() && (got.rate || i < 2);
            if (!s.rate && got.rate) s.rate = got.rate;
            if (!s.channels) s.channels = got.channels;
        }
        return s.rate && double(good) > enough * double(n) ? std::optional(s) : std::nullopt;
    }

    // Every block is a frame of 1024 samples, so the times tell the rate.
    std::optional<media::Stream> aac()
    {
        media::Gaps g;
        const size_t n = std::min<size_t>(300, b.size());
        std::vector<Block> test(b.begin(), b.begin() + ptrdiff_t(n));
        // silent frames are too small to tell anything: then the largest ones
        if (std::count_if(test.begin(), test.end(), [](const Block &x) { return x.end - x.begin < 16; }) * 2 > ptrdiff_t(n)) std::partial_sort_copy(b.begin(), b.end(), test.begin(), test.end(), [](const Block &x, const Block &y) { return x.end - x.begin > y.end - y.begin; });
        for (const Block &x : test) g.sizes.push_back(x.end - x.begin);
        g.read = [&](size_t i, uint64_t from, std::span<uint8_t> to) { if (w.src.read(test[i].begin + from, to.data(), to.size()) != to.size()) throw std::runtime_error("the input file became shorter"); };
        const auto t = media::find_aac(g);
        if (!t || t->clean < .8) return {};
        std::vector<double> step;
        for (size_t i = 0; i + 64 < b.size(); i += 32) step.push_back(double(b[i + 64].ms - b[i].ms) / 64);
        const double ms = step.empty() ? double(b.back().ms - b[0].ms) / double(b.size() - 1) : median(step);
        const int rate = *std::min_element(t->rates.begin(), t->rates.end(), [&](int x, int y) { return std::fabs(1024000. / x - ms) < std::fabs(1024000. / y - ms); });
        media::Stream s{"aac", std::vector<uint8_t>(2), 0, 0, -1, rate, t->channels, 1024};
        media::aac_config(rate, t->channels, s.config.data());
        return s;
    }
};

}

std::optional<Streams> find_matroska(Work &w, std::vector<std::string> &notes)
{
    w.src.stage = "scan";
    std::map<int, std::vector<Block>> tracks;
    for (const Block &b : Blocks(w.src).all()) tracks[b.track].push_back(b);
    w.src.stage = nullptr;
    w.stage("headers");
    Streams s;
    auto found = std::make_shared<std::vector<Found>>();
    for (auto &[number, blocks] : tracks) {
        if (blocks.size() < 8) continue;
        Naming naming(w, blocks);
        if (naming.units()) {
            std::vector<int64_t> t;
            s.shown.clear();
            for (const Block &x : blocks) t.push_back(x.ms), s.shown.push_back({x.begin, x.end, x.ms});
            std::sort(t.begin(), t.end());
            for (size_t i = t.size(); --i;) t[i] -= t[i - 1];
            t.erase(t.begin());
            const int64_t usual = median(t);
            std::erase_if(t, [&](int64_t x) { return 2 * x > 3 * usual || 2 * x < usual; });      // something is missing there
            s.units = 1000 * double(t.size()) / double(std::max<int64_t>(1, std::accumulate(t.begin(), t.end(), int64_t(0))));
            continue;
        }
        if (auto what = naming.run()) {
            if (what->width) {
                auto k = std::find_if(blocks.begin(), blocks.end(), [](const Block &b) { return b.key; });
                if (k == blocks.end()) (k = blocks.begin())->key = true;      // the mark is lost, but this is what the picture was read from
                s.first += size_t(k - blocks.begin()); blocks.erase(blocks.begin(), k);
            }
            found->push_back({*what, std::move(blocks)});
            continue;
        }
        size_t vp9 = 0;
        for (const Block &b : blocks) { uint8_t t; vp9 += w.src.read(b.begin, &t, 1) && t >> 6 == 2; }
        notes.push_back(text("track %d (%zu packets) ", number, blocks.size()) + (double(vp9) > .95 * double(blocks.size()) ? "looks like VP9, but no keyframe survived to start from" : "could not be identified"));
    }
    if (found->empty() && !s.units) return {};
    for (const Found &f : *found) {
        if (f.stream.width && s.picture.empty()) s.picture = f.stream.codec, s.width = f.stream.width, s.height = f.stream.height;
        if (f.stream.rate && !s.sound.empty()) s.more.push_back({f.stream.codec, f.stream.channels, f.stream.rate, 0, 1});
        if (f.stream.rate && s.sound.empty()) s.sound = f.stream.codec, s.rate = f.stream.rate, s.channels = f.stream.channels;
        if (s.units && f.stream.codec == "aac") {
            s.aac.push_back({f.stream.rate, f.stream.channels, {}});
            for (const Block &b : f.blocks) s.aac.back().frames.push_back({b.begin, b.end, b.ms});
        }
    }
    s.container = "Matroska"; s.looks = "It is a Matroska or WebM file whose header is lost.";
    s.write = [&w, found](media::Sink &to, const char *format, bool pictures, bool sound) {
        std::vector<media::Stream> streams;
        std::vector<std::pair<const Block *, size_t>> all;      // block, stream
        for (const Found &f : *found) if ((f.stream.width ? pictures : sound) && media::fits(format, f.stream.codec)) {
            for (const Block &b : f.blocks) all.push_back({&b, streams.size()});
            streams.push_back(f.stream);
        }
        std::stable_sort(all.begin(), all.end(), [](const auto &a, const auto &b) { return a.first->ms < b.first->ms; });
        size_t i = 0;
        std::vector<uint8_t> now;
        return media::copy(to, format, streams, [&](media::Packed &p) {
            if (i == all.size()) return false;
            const auto &[b, n] = all[i];
            if (i++ % 256 == 0) w.check(), w.progress("write", i, all.size());
            now = read(w.src, b->begin, b->end);
            p = {n, now, b->ms - all[0].first->ms, b->key || streams[n].rate};
            return true;
        });
    };
    return s;
}

}
