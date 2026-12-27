// Raw AAC (no ADTS) between other data: frames chain exactly, but nothing marks them.
#include "ffmpeg.h"
#include "view.h"
#include <array>
#include <cmath>
#include <cstring>

namespace uncorrupt::media {
const int AAC_RATES[12] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000};

bool aac_config(int rate, int ch, uint8_t out[2]) {
    const int *r = std::find(AAC_RATES, AAC_RATES + 12, rate);
    if (r == AAC_RATES + 12 || ch < 1 || ch > 7) return false;
    int v = 2 << 11 | int(r - AAC_RATES) << 7 | ch << 3;
    out[0] = uint8_t(v >> 8); out[1] = uint8_t(v);
    return true;
}

static ContextPtr opened(int rate, int ch) {
    uint8_t config[2];
    return decoder("aac", aac_config(rate, ch, config) ? Bytes(config) : Bytes());      // without: nothing decodes
}

Aac::Aac(int rate, int ch) : c(opened(rate, ch).release()) {}
Aac::~Aac() { avcodec_free_context(&c); }

static Sound sound(const AVFrame &f) {
    Sound s;
    s.rate = f.sample_rate;
    for (int k = 0; k < f.ch_layout.nb_channels; k++) {
        const float *x = reinterpret_cast<const float *>(f.extended_data[k]);      // this decoder always gives planar float
        s.rows.emplace_back(x, x + f.nb_samples);
    }
    return s;
}

Aac::Fed Aac::feed(Bytes b, bool keep) {
    Fed r;
    std::vector<std::string> said;
    std::vector<FramePtr> out;
    int64_t n = c->frame_num;                // the decoder's own count includes frames lost to a later error
    LogScope scope(c, said);
    int e = decode(c, packet(b).get(), out);
    r.count = c->frame_num - n;
    if (e < 0) {
        if (avcodec_is_open(c)) avcodec_flush_buffers(c);
        return r;
    }
    r.clean = !out.empty() && said.empty();
    if (keep) for (const FramePtr &f : out) r.frames.push_back(sound(*f));
    return r;
}

size_t Aac::length(Bytes d, size_t p, size_t least) {
    size_t hi = std::min<size_t>(d.size() - p, 2048), lo = least - 1;
    if (hi < least || !feed(d.subspan(p, hi), false).count) return 0;
    while (hi - lo > 1) {
        size_t m = (lo + hi) / 2;
        (feed(d.subspan(p, m), false).count ? hi : lo) = m;
    }
    return hi;
}

namespace {
template <class F> uint64_t find(View &d, uint64_t p, F wanted) {
    while (p < d.n) {
        Bytes b = d.from(p, 1);
        auto k = std::find_if(b.begin(), b.end(), wanted);
        p += uint64_t(k - b.begin());
        if (k != b.end()) break;
    }
    return p;
}

struct Place { uint64_t begin, end; };

std::vector<Place> walk(View &d, Aac &dec, uint8_t lead) {
    std::vector<Place> out, run;
    auto starts = [&](uint8_t x) { return (x & 0xfe) == lead; };
    uint64_t p = 0, n = d.n;
    while (p + 5 < n) {
        Bytes six = d.from(p, 6).first(6);
        if (std::all_of(six.begin(), six.end(), [](uint8_t x) { return !x; })) {      // empty space, not sound
            uint64_t m = find(d, p, [](uint8_t x) { return x != 0; });
            p = m < n ? std::max(p + 1, m - 2) : n;
            continue;
        }
        uint64_t q = p, sum = 0;
        run.clear();
        while (q < n) {
            Bytes b = d.from(q, 2048);
            size_t k = starts(b[0]) ? dec.length(b, 0) : 0;
            if (!k) break;
            run.push_back({q, q + k}); q += k; sum += k;
        }
        // one long frame that ends exactly on its end marker is proof enough; short ones need company
        if (run.size() >= 3 || (!run.empty() && (sum >= 100 || !p || (!out.empty() && p - out.back().end <= 4) || q == n))) {
            out.insert(out.end(), run.begin(), run.end());
            p = q;
        } else p = find(d, p + 1, starts);
    }
    return out;
}

struct Split { std::vector<Place> runs; int64_t frames = 0; };

Split split(View &d, Aac &dec, uint8_t lead) {
    if (d.n < 1 << 20) {
        Aac::Fed f = dec.feed(d.from(0, size_t(d.n)), false);
        if (f.clean) return {{{0, d.n}}, f.count};
    }
    Split s{walk(d, dec, lead), 0};
    s.frames = int64_t(s.runs.size());
    return s;
}

uint64_t covered(const Split &s) {
    uint64_t n = 0;
    for (Place p : s.runs) n += p.end - p.begin;
    return n;
}
}

std::vector<Range> Aac::walk(Bytes d, uint8_t lead) {
    View v(d);
    std::vector<Range> out;
    for (Place p : media::walk(v, *this, lead)) out.push_back({size_t(p.begin), size_t(p.end)});
    return out;
}

// Rates that share one set of tables cannot be told apart from the data.
static const std::vector<int> FAMILIES[] = {{48000, 44100}, {32000}, {24000, 22050}, {16000, 12000, 11025}, {96000, 88200}, {64000}, {8000}};

std::optional<Places> find_aac(const Gaps &gaps) {
    using Buffer = std::vector<uint8_t>;
    const uint64_t PIECE = 12000;
    auto head = [&](size_t g, uint64_t from = 0) {
        Buffer b(size_t(std::min(PIECE, gaps.sizes[g] - from)));
        gaps.read(g, from, b);
        return b;
    };
    struct Use { size_t gap; uint64_t size; uint8_t first; };
    std::vector<Use> use;
    for (size_t g = 0; g < gaps.sizes.size(); g++) if (gaps.sizes[g] >= 6) use.push_back({g, gaps.sizes[g], 0});
    const bool many = use.size() > 4;
    if (many) use.erase(use.begin()), use.pop_back();      // the ends hold other things: file header, cut-off picture
    if (use.empty()) return {};
    for (Use &u : use) gaps.read(u.gap, 0, {&u.first, 1});      // before sorting, to read the file from front to back
    if (many) std::stable_sort(use.begin(), use.end(), [](const Use &a, const Use &b) { return a.size < b.size; });
    // mono frames start with 0x00/01, stereo with 0x20/21; other data may come first in a gap
    size_t mono = 0, stereo = 0;
    for (const Use &u : use) mono += (u.first & 0xfe) == 0, stereo += (u.first & 0xfe) == 0x20;
    double best = -1;
    int best_ch = 0;
    uint8_t best_lead = 0;
    uint64_t got[std::size(FAMILIES)] = {};
    auto count = [](const Buffer &b, Aac &dec, uint8_t lead) { View v{Bytes(b)}; return covered(split(v, dec, lead)); };
    for (int ch : mono >= stereo ? std::array{1, 2} : std::array{2, 1}) {
        uint8_t lead = ch == 1 ? 0 : 0x20;
        std::vector<Buffer> test;
        if (use.size() < 4) {                // one large piece may start with something else entirely
            for (const Use &u : use) {
                uint64_t step = std::max(PIECE, u.size / 30), most = 0;
                Buffer pick = head(u.gap);
                for (uint64_t i = 0; i < u.size; i += step) {
                    Buffer x = head(u.gap, i);
                    Aac dec(48000, ch);
                    uint64_t n = count(x, dec, lead);
                    if (n > most) most = n, pick = std::move(x);
                }
                test.push_back(std::move(pick));
            }
        } else {
            std::vector<Use> sorted = use;
            std::stable_partition(sorted.begin(), sorted.end(), [&](const Use &u) { return (u.first & 0xfe) == lead; });
            for (size_t i = 0; i < std::min<size_t>(40, sorted.size()); i++) test.push_back(head(sorted[i].gap));
        }
        uint64_t size = 0, res[std::size(FAMILIES)] = {};
        for (const Buffer &g : test) size += g.size();
        for (size_t i = 0; i < std::size(FAMILIES); i++) {
            Aac dec(FAMILIES[i][0], ch);
            for (const Buffer &g : test) res[i] += count(g, dec, lead);
        }
        double share = double(*std::max_element(res, std::end(res))) / double(size);
        if (share > best) best = share, best_ch = ch, best_lead = lead, std::copy(res, std::end(res), got);
        if (best > .8) break;
    }
    if (best < .2) return {};
    const uint64_t *top = std::max_element(got, std::end(got));      // the first of equals: the more usual family
    Places t;
    t.codec = "aac"; t.channels = best_ch;
    for (size_t i = 0; i < std::size(FAMILIES); i++)
        if (double(got[i]) >= .98 * double(*top)) t.rates.insert(t.rates.end(), FAMILIES[i].begin(), FAMILIES[i].end());
    Aac dec(FAMILIES[top - got][0], best_ch);
    uint64_t all = 0, sum = 0;
    for (size_t g = 0; g < gaps.sizes.size(); g++) {
        Split s;
        if (gaps.sizes[g] >= 6) { View v(gaps, g); s = split(v, dec, best_lead); }
        for (Place p : s.runs) {
            const int64_t n = s.frames == int64_t(s.runs.size()) ? 1 : s.frames;
            t.runs.push_back({g, p.begin, p.end, n, n * 1024});
        }
        t.counts.push_back(double(s.frames));
        all += gaps.sizes[g]; sum += covered(s);
    }
    t.clean = double(sum) / double(std::max<uint64_t>(1, all));
    return t;
}

std::optional<AacTrack> find_aac(std::span<const Bytes> gaps) {
    Gaps g;
    for (Bytes b : gaps) g.sizes.push_back(b.size());
    g.read = [&](size_t gap, uint64_t from, std::span<uint8_t> to) { std::copy_n(gaps[gap].begin() + ptrdiff_t(from), to.size(), to.begin()); };
    std::optional<Places> p = find_aac(g);
    if (!p) return {};
    AacTrack t{p->channels, p->rates, p->clean, {}, {}};
    for (double n : p->counts) t.counts.push_back(int64_t(n));
    for (const SoundRun &r : p->runs) t.runs.push_back(gaps[r.gap].subspan(size_t(r.begin), size_t(r.end - r.begin)));
    return t;
}

Sound aac(std::span<const Bytes> runs, int rate, int ch) {
    Aac dec(rate, ch);
    Sound s;
    s.rate = rate; s.rows.resize(size_t(ch));
    for (Bytes r : runs)
        for (const Sound &f : dec.feed(r).frames)
            for (size_t k = 0; k < s.rows.size(); k++) {      // damaged frames can claim another channel count
                const std::vector<float> &x = f.rows[f.rows.size() == s.rows.size() ? k : 0];
                s.rows[k].insert(s.rows[k].end(), x.begin(), x.end());
            }
    return s;
}

std::vector<Bytes> aac_frames(std::span<const Bytes> runs, int rate, int ch) {
    Aac dec(rate, ch);
    std::vector<Bytes> out;
    for (Bytes r : runs)                     // known to be sound, so silence in 4 bytes counts as well
        for (size_t p = 0, n; p < r.size() && (n = dec.length(r, p, 1)) != 0; p += n) out.push_back(r.subspan(p, n));
    return out;
}

std::vector<int16_t> pcm16(const Sound &s) {
    size_t ch = s.rows.size(), n = ch ? s.rows[0].size() : 0;
    std::vector<int16_t> out(n * ch);
    for (size_t k = 0; k < ch; k++)
        for (size_t i = 0; i < n; i++) {
            float x = s.rows[k][i];
            out[i * ch + k] = std::isnan(x) ? int16_t(0) : int16_t(std::clamp(x, -1.f, 1.f) * 32767);
        }
    return out;
}
}
