// Sound other than AAC between the pictures: Apple Lossless and the codecs of old phones. And one decoder for every kind.
#include "ffmpeg.h"
#include "view.h"
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <unordered_set>

namespace uncorrupt::media {

// ---- decoding ----

Decoder::Decoder(const std::string &codec, int rate, int channels, Bytes config) : c(decoder(codec.c_str(), config).release()), channels(size_t(channels)) {
    std::vector<std::string> said;
    LogScope scope(nullptr, said);
    c->sample_rate = rate;
    av_channel_layout_default(&c->ch_layout, channels);
    avcodec_open2(c, c->codec, nullptr);         // if this fails, nothing decodes
}
Decoder::~Decoder() { avcodec_free_context(&c); }

std::vector<int32_t> Decoder::feed(Bytes b, int bits) {
    std::vector<int32_t> out;
    std::vector<std::string> said;
    std::vector<FramePtr> frames;
    LogScope scope(c, said);
    if (!avcodec_is_open(c)) return out;
    if (decode(c, packet(b).get(), frames) < 0) { avcodec_flush_buffers(c); return out; }
    const int down = 32 - bits;
    const double top = double((int64_t(1) << (bits - 1)) - 1);
    for (const FramePtr &f : frames) {
        const auto format = AVSampleFormat(f->format);
        const bool planar = av_sample_fmt_is_planar(format);
        const size_t have = size_t(f->ch_layout.nb_channels), n = size_t(f->nb_samples), at = out.size();
        out.resize(at + n * channels);
        for (size_t k = 0; k < channels; k++) {
            const size_t from = have == channels ? k : 0;      // damaged frames can claim another channel count
            const uint8_t *d = f->extended_data[planar ? from : 0];
            const size_t step = planar ? 1 : have, first = planar ? 0 : from;
            for (size_t i = 0; i < n; i++) {
                const size_t x = first + i * step;
                int32_t v = 0;
                switch (av_get_packed_sample_fmt(format)) {
                    case AV_SAMPLE_FMT_S16: v = int32_t(reinterpret_cast<const int16_t *>(d)[x]) * 65536 >> down; break;
                    case AV_SAMPLE_FMT_S32: v = reinterpret_cast<const int32_t *>(d)[x] >> down; break;
                    case AV_SAMPLE_FMT_FLT: { const float s = reinterpret_cast<const float *>(d)[x]; v = std::isnan(s) ? 0 : int32_t(double(std::clamp(s, -1.f, 1.f)) * top); break; }
                    default: break;
                }
                out[at + i * channels + k] = v;
            }
        }
    }
    return out;
}

// ---- Apple Lossless ----

std::vector<uint8_t> alac_config(int rate, int channels, int bits) {
    std::vector<uint8_t> b = {0, 0, 0, 36, 'a', 'l', 'a', 'c', 0, 0, 0, 0, 0, 0, 16, 0, 0, uint8_t(bits), 40, 10, 14, uint8_t(channels), 0, 255};      // frames of 4096 samples, as everyone writes them
    b.resize(32);
    for (int k = 24; k >= 0; k -= 8) b.push_back(uint8_t(rate >> k));
    return b;
}

namespace {
constexpr size_t LONGEST = 1 << 17;              // no frame is longer

class Alac {
public:
    Alac(int channels, int bits) : first(channels == 2 ? 0x20 : 0), plain(size_t(channels * bits / 8)), c(decoder("alac", alac_config(48000, channels, bits))) {}
    const uint8_t first;                         // byte of every frame
    bool starts(Bytes b) const { return b.size() > 2 && b[0] == first && !b[1] && !(b[2] & 0xe0); }
    struct Frame { int samples = 0; size_t size = 0; };
    // The frame at the start of b. The decoder itself reports how much is left over.
    Frame frame(Bytes b) {
        std::vector<std::string> said;
        std::vector<FramePtr> out;
        LogScope scope(c.get(), said);
        if (decode(c.get(), packet(b).get(), out) < 0 || out.empty()) return {};
        long left = 0;
        for (const std::string &s : said) {
            const size_t k = s.find(" bits left");
            if (k == std::string::npos) return {};
            size_t a = k;
            while (a && (std::isdigit(static_cast<unsigned char>(s[a - 1])) || s[a - 1] == '-')) --a;
            left = std::strtol(s.c_str() + a, nullptr, 10);
        }
        const Frame f{out[0]->nb_samples, size_t(std::max<long>(0, long(b.size()) - left / 8))};
        return f.size <= size_t(f.samples) * plain + 64 ? f : Frame{};      // where nothing is gained, the sound is stored as it is
    }
    template <class F> void walk(View &d, uint64_t end, F found) {
        for (uint64_t p = 0; p + 16 < end;) {
            Bytes b = d.from(p, 3);
            if (starts(b)) {
                b = d.from(p, LONGEST);
                const Frame f = frame(b.first(size_t(std::min<uint64_t>({LONGEST, b.size(), end - p}))));
                if (f.samples && f.size > 16) { found(p, f); p += f.size; continue; }
            }
            for (++p; p + 16 < end; ++p) {       // to the next place that could be one
                b = d.from(p, 2);
                const auto *k = static_cast<const uint8_t *>(std::memchr(b.data(), first, b.size() - 1));
                if (!k) { p += b.size() - 2; continue; }
                p += uint64_t(k - b.data());
                if (!k[1]) break;
            }
        }
    }
private:
    const size_t plain;                          // bytes of one sample of all channels
    ContextPtr c;
};
}

std::optional<AlacKind> alac_kind(const Gaps &gaps) {
    std::vector<size_t> use, test;
    for (size_t g = 0; g < gaps.sizes.size(); g++) if (gaps.sizes[g] >= 64) use.push_back(g);
    for (size_t i = 0; i < use.size() && test.size() < 12; i += std::max<size_t>(1, use.size() / 12)) test.push_back(use[i]);
    std::optional<AlacKind> best;
    double top = .6;
    for (int channels : {2, 1}) {
        for (int bits : {16, 24}) {
            Alac dec(channels, bits);
            uint64_t all = 0, got = 0;
            for (size_t g : test) {
                View d(gaps, g);
                const uint64_t end = std::min<uint64_t>(d.n, LONGEST);
                all += end;
                dec.walk(d, end, [&](uint64_t, Alac::Frame f) { got += f.size; });
            }
            if (const double share = double(got) / double(std::max<uint64_t>(1, all)); share > top) top = share, best = AlacKind{channels, bits};
        }
        if (top > .95) break;
    }
    return best;
}

std::optional<Places> find_alac(const Gaps &gaps) {
    const auto kind = alac_kind(gaps);
    if (!kind) return {};
    Places t;
    t.codec = "alac"; t.channels = kind->channels; t.bits = kind->bits; t.rates = {48000, 44100, 96000, 32000};
    Alac dec(kind->channels, kind->bits);
    uint64_t all = 0, got = 0;
    for (size_t g = 0; g < gaps.sizes.size(); g++) {
        View d(gaps, g);
        int64_t samples = 0;
        dec.walk(d, d.n, [&](uint64_t p, Alac::Frame f) { t.runs.push_back({g, p, p + f.size, 1, f.samples}); samples += f.samples; got += f.size; });
        t.counts.push_back(double(samples) / 1024);
        all += d.n;
    }
    t.clean = double(got) / double(std::max<uint64_t>(1, all));
    return t;
}

bool alac_at(Bytes b, size_t p) {
    for (size_t k = 0; k < 4 && k <= p; k++) {
        const Bytes x = b.subspan(p - k);
        if (x.size() < 3 || (x[0] && x[0] != 0x20) || x[1] || x[2] & 0xe0) continue;
        for (int bits : {16, 24}) if (const auto f = Alac(x[0] ? 2 : 1, bits).frame(x.first(std::min<size_t>(x.size(), 1 << 16))); f.samples == 4096 && f.size > 64) return true;
    }
    return false;
}

// ---- phones ----

namespace {
template <size_t N> size_t amr(const uint8_t (&sizes)[N], uint8_t b) { return (b & 0x87) == 4 && size_t(b >> 3 & 15) < N ? sizes[b >> 3 & 15] : 0; }
size_t narrow(uint8_t b) { static const uint8_t s[] = {13, 14, 16, 18, 20, 21, 27, 32, 6}; return amr(s, b); }
size_t wide(uint8_t b) { static const uint8_t s[] = {18, 24, 33, 37, 41, 47, 51, 59, 61, 6}; return amr(s, b); }
size_t qcelp(uint8_t b) { switch (b) { case 0: case 14: return 1; case 1: return 4; case 2: return 8; case 3: return 17; case 4: return 35; default: return 0; } }

struct Phone { const char *codec; int rate, samples; size_t (*size)(uint8_t first); size_t least; };      // least: frames in a row that are no chance
const Phone PHONES[] = {{"amrnb", 8000, 160, narrow, 4}, {"amrwb", 16000, 320, wide, 4}, {"qcelp", 8000, 160, qcelp, 8}};
}

size_t phone_frame(const std::string &codec, uint8_t first) {
    for (const Phone &k : PHONES) if (codec == k.codec) return k.size(first);
    return 0;
}

// Every frame starts with a byte that names its size, and the frames chain.
std::optional<Places> find_phone(const Gaps &gaps) {
    std::vector<uint64_t> sizes;
    size_t seen[256] = {};
    int usual_first = 0;
    std::vector<uint8_t> firsts;
    for (size_t g = 0; g < gaps.sizes.size(); g++) if (gaps.sizes[g] >= 6) {
        uint8_t b;
        gaps.read(g, 0, {&b, 1});
        sizes.push_back(gaps.sizes[g]); firsts.push_back(b); ++seen[b];
    }
    if (sizes.empty()) return {};
    size_t top = 0;
    for (uint8_t b : firsts) if (seen[b] > top) top = seen[b], usual_first = b;      // the first of equals
    std::vector<uint64_t> sorted = sizes;
    std::sort(sorted.begin(), sorted.end());
    const size_t m = sorted.size();
    const uint64_t limit = 20 * (m % 2 ? sorted[m / 2] : (sorted[m / 2 - 1] + sorted[m / 2]) / 2);      // one cut-off picture can outweigh all of this sound
    uint64_t all = 0;
    for (uint64_t n : sizes) all += std::min(limit, n);
    std::optional<Places> best;
    for (const Phone &k : PHONES) {
        Places t;
        t.codec = k.codec; t.channels = 1; t.rates = {k.rate};
        uint64_t got = 0;
        int64_t frames = 0, kinds[256] = {}, fresh[256] = {};
        std::unordered_set<uint64_t> different;
        for (size_t g = 0; g < gaps.sizes.size(); g++) {
            View d(gaps, g);
            uint64_t p = 0, inside = 0;
            int64_t here = 0;
            while (p < d.n) {
                uint64_t q = p;
                int64_t run = 0;
                std::vector<uint64_t> hashes;
                std::fill(std::begin(fresh), std::end(fresh), 0);
                while (q < d.n) {
                    const Bytes b = d.from(q, 64);
                    const size_t z = k.size(b[0]);
                    if (!z || q + z > d.n) break;
                    uint64_t h = 14695981039346656037u;
                    for (size_t i = 0; i < z; i++) h = (h ^ b[i]) * 1099511628211u;
                    if (hashes.empty() || hashes.back() != h) hashes.push_back(h);
                    ++fresh[b[0]]; ++run; q += z;
                }
                const bool sure = run >= int64_t(k.least) && q - p > 2 * uint64_t(run);
                if (sure || (run && q == d.n && (p == 0 || d.from(p, 1)[0] == usual_first))) {
                    t.runs.push_back({g, p, q, run, run * k.samples});
                    for (int i = 0; i < 256; i++) kinds[i] += fresh[i];
                    different.insert(hashes.begin(), hashes.end());
                    here += run; inside += q - p;
                    p = q;
                } else p = run >= 8 ? q : p + 1;      // a long row of nothing, not sound
            }
            t.counts.push_back(double(here * k.samples) / 1024);
            frames += here; got += std::min(limit, inside);
        }
        t.clean = double(got) / double(all);
        // a stream keeps to few modes, chance chains use them all; and real sound does not repeat itself
        if (frames >= 8 && double(*std::max_element(std::begin(kinds), std::end(kinds))) > .3 * double(frames) && double(different.size()) > .5 * double(frames)
            && t.clean > .6 && (!best || t.clean > best->clean)) best = std::move(t);
    }
    return best;
}
}
