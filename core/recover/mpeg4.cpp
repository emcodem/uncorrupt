// MPEG-4 Part 2 (older cameras and phones, DivX, Xvid) and H.263 (phones of the early 2000s) without their file header.
// MPEG-4 pictures start with 00 00 01 B6; missing are the size, the width of the time field and a few switches.
// H.263 pictures state their size. Of both the ends are open, because sound follows without a mark, and the clock.
#include "clip.h"
#include "play.h"
#include "../analysis/bits.h"
#include <cctype>
#include <cmath>
#include <map>
#include <tuple>

namespace uncorrupt {
namespace {

using Buffer = std::vector<uint8_t>;
using media::Bytes;
struct Head { int type, seconds, ticks; bool coded; };      // type: 0 I, 1 P, 2 B. seconds: whole ones since the last picture
struct Vop { uint64_t begin, end, start; std::optional<Head> head; };      // begin: with its group header; end: of whatever follows it
constexpr uint64_t LARGEST = 4 << 20;           // no picture is longer

struct Settings {
    std::string codec = "mpeg4";
    int width = 0, height = 0, bits = 5, inter = 0, quant = 0, qpel = 0, ticks = 25, low_delay = 1;
    Buffer headers() const
    {
        if (codec != "mpeg4") return {};
        BitWriter w;
        unsigned n = 0;
        auto u = [&](unsigned k, int v) { w.u(k, uint64_t(v)); n += k; };
        u(1, 0); u(8, qpel || inter || !low_delay ? 17 : 1); u(1, 1); u(4, 2); u(3, 1); u(4, 1);
        u(1, 1); u(2, 1); u(1, low_delay); u(1, 0); u(2, 0); u(1, 1); u(16, ticks); u(1, 1); u(1, 0);
        u(1, 1); u(13, width); u(1, 1); u(13, height); u(1, 1); u(1, inter); u(1, 1); u(2, 0); u(1, 0);
        u(1, quant);
        if (quant) u(2, 0);
        u(1, qpel); u(1, 1); u(1, 0); u(1, 0); u(1, 0); u(1, 0); u(1, 0);
        for (u(1, 0); n % 8;) u(1, 1);          // filling of this format: a zero, then ones
        Buffer b = {0, 0, 1, 0, 0, 0, 1, 0x20};
        b.insert(b.end(), w.bytes().begin(), w.bytes().end());
        return b;
    }
};

// What the decoder says that means the picture is not right.
bool complaint(const std::string &said)
{
    std::string s = said;
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    for (const char *w : {"slice end not", "error", "invalid", "damaged", "illegal", "overflow", "marker", "junk bits", "concealing"}) if (s.find(w) != std::string::npos) return true;
    return false;
}

struct Answer { std::vector<media::Image> images; bool bad; std::optional<long> left; };      // left: bits not used
Answer feed(media::Trial &dec, Bytes b)
{
    media::Trial::Fed f = dec.feed(b);
    Answer a{std::move(f.images), f.refused, {}};
    for (const std::string &s : f.said) {
        a.bad = a.bad || complaint(s);
        // it says it either way, depending on how it takes the encoder
        size_t k = s.find("discarding "), n = 11;
        if (const size_t e = s.find("slice end not reached"); e != std::string::npos) k = s.find('(', e), n = 1;
        if (!a.left && k != std::string::npos) a.left = std::strtol(s.c_str() + k + n, nullptr, 10);
    }
    return a;
}

// Finds the true length of pictures one after the other: the decoder says how much was left when the last block was done.
// What follows is read from the bits alone, so a spoilt earlier picture does not matter.
class Ends {
public:
    explicit Ends(const Settings &c) : dec(c.codec, c.headers(), true) {}
    size_t of(Bytes b, bool deep = false)
    {
        const Answer a = feed(dec, b);
        const size_t n = b.size();
        size_t e = a.left ? size_t(std::max<long>(8, long(n) - *a.left / 8)) : n;
        if (deep && !a.bad && n > 24 && !feed(dec, b.first(n - 3)).bad) {      // said nothing although there is more than the picture: the shortest piece that is whole
            size_t lo = 8, hi = n - 3;
            while (hi - lo > 1) { const size_t m = (lo + hi) / 2; (feed(dec, b.first(m)).bad ? lo : hi) = m; }
            e = hi;
        }
        e = std::min(e, n);
        return e + (e < n && b[e] == 0x7f);     // a whole byte of filling counts as left over
    }
private:
    media::Trial dec;
};

bool stuffed(Bytes b) { return b.back() != 0xff; }      // a picture ends with a zero and then ones up to the byte border

// How many pictures are fine once cut to length. show gets what comes out.
int check(const Settings &c, std::span<const Buffer> all, const std::function<void(const media::Image &)> &show = {})
{
    Ends ends(c);
    media::Trial dec(c.codec, c.headers());
    int good = 0;
    for (const Buffer &b : all) {
        const size_t e = ends.of(b);
        const Answer a = feed(dec, Bytes(b).first(e));
        const bool goes_on = e + 2 < b.size() && !b[e] && !b[e + 1] && b[e + 2];      // a packet marker
        good += !a.bad && stuffed(Bytes(b).first(e)) && !goes_on;
        if (show) for (const media::Image &im : a.images) show(im);
    }
    return good;
}

// Jump across block-row borders relative to jumps elsewhere: a wrong width shears the picture.
double uneven(const media::Image &im)
{
    double on = 0, off = 0;
    int m = 0, n = 0;
    for (int y = 0; y + 1 < im.height(); ++y) {
        const uint8_t *a = im.data(0) + im.stride(0) * y, *b = a + im.stride(0);
        int64_t sum = 0;
        for (int x = 0; x < im.width(); ++x) sum += std::abs(a[x] - b[x]);
        (y % 16 == 15 ? on : off) += double(sum) / im.width();
        ++(y % 16 == 15 ? m : n);
    }
    return m && n ? on / m / (off / n + .5) : 0;
}

struct Drift {                                  // of a stretch of pictures as they come out
    std::optional<media::Image> before;
    double leaps = 0, grains = 0;
    int keys = 0, others = 0;
    // How little keyframes resemble the picture before them: small errors add up between keyframes and vanish there.
    double leap() const { return keys ? leaps / keys : 0; }
    // Fine detail in predicted pictures: reading whole-pixel motion as quarter pixels, or the reverse, leaves torn edges everywhere.
    double grain() const { return others ? grains / others : 0; }
    void add(const media::Image &im)
    {
        const int w = im.width(), h = im.height();
        const ptrdiff_t s = im.stride(0);
        const uint8_t *d = im.data(0);
        int64_t sum = 0;
        if (im.type() == 'I' && before && before->width() == w && before->height() == h) {
            for (int y = 0; y < h; y += 2) for (int x = 0; x < w; x += 2) sum += std::abs(d[s * y + x] - before->data(0)[before->stride(0) * y + x]);
            leaps += double(sum) / (double((w + 1) / 2) * ((h + 1) / 2)); ++keys;
        } else if (im.type() == 'P') {
            for (int y = 1; y + 1 < h; ++y) for (const uint8_t *p = d + s * y + 1, *e = p + w - 2; p < e; ++p) sum += std::abs(4 * p[0] - p[-s] - p[s] - p[-1] - p[1]);
            grains += double(sum) / (double(w - 2) * (h - 2)); ++others;
        }
        before = im;
    }
};

// ---- headers ----

std::optional<Head> mpeg4_head(Bytes b, unsigned n, unsigned inter = 0)      // n: bits of the time field
{
    Bits r(b.subspan(std::min<size_t>(4, b.size())));
    Head h{int(r.u(2)), 0, 0, false};
    if (h.type > 2) return {};
    while (r.u(1)) if (++h.seconds > 10) return {};
    if (!r.u(1)) return {};
    h.ticks = int(r.u(n));
    if (!r.u(1)) return {};
    if (!r.u(1)) return h;
    if (h.type == 1) r.u(1);
    r.u(3); r.u(2 * inter);
    if (!r.u(5) || (h.type && !r.u(3)) || (h.type == 2 && !r.u(3))) return {};
    h.coded = true;
    return h;
}

struct Stated { Head head; std::pair<int, int> size; };      // size 0: only given now and then
std::optional<Stated> h263_head(Bytes b)
{
    static const std::pair<int, int> SIZE[] = {{0, 0}, {128, 96}, {176, 144}, {352, 288}, {704, 576}, {1408, 1152}};
    Bits r(b);
    r.u(22);
    Stated s{{0, 0, int(r.u(8)), true}, {0, 0}};
    if (r.u(2) != 2) return {};
    r.u(3);
    if (const uint32_t f = r.u(3); f >= 1 && f <= 5) {
        s.size = SIZE[f]; s.head.type = int(r.u(1)); r.u(4);
        return r.u(5) ? std::optional(s) : std::nullopt;
    } else if (f != 7) return {};
    const uint32_t full = r.u(3);
    uint32_t f = 0;
    if (full > 1) return {};
    if (full) {
        f = r.u(3); r.u(11);
        if (r.u(4) != 8 || !f || f > 6) return {};
        if (f < 6) s.size = SIZE[f];
    }
    s.head.type = int(r.u(3)); r.u(3);
    if (r.u(3) != 1 || s.head.type > 1) return {};
    r.u(1);
    if (f == 6) {
        r.u(4);
        const int w = int(r.u(9));
        if (!r.u(1)) return {};
        s.size = {(w + 1) * 4, int(r.u(9)) * 4};
    }
    return s;
}

std::vector<Vop> vops(Window &d)
{
    std::vector<std::pair<uint64_t, uint8_t>> at;
    for (uint64_t p = 0; (p = d.find(p, 0, 4, [](const uint8_t *b) { return !b[1] && b[2] == 1 && (b[3] == 0xb6 || b[3] == 0xb3); })) < d.size; p += 4) at.push_back({p, d.from(p, 4)[3]});
    std::vector<Vop> out;
    for (size_t i = 0; i < at.size(); ++i) {
        const uint64_t p = at[i].first;
        if (at[i].second == 0xb3) {
            if (i + 1 >= at.size() || at[i + 1].first - p > 12) continue;
            ++i;
        }
        const uint64_t e = i + 1 < at.size() ? at[i + 1].first : d.size;
        if (e - at[i].first > 6) out.push_back({p, e, at[i].first, {}});
    }
    return out;
}

// ---- MPEG-4: what the headers leave open ----

template <class T> std::pair<T, size_t> usual(const std::vector<T> &v)      // the most common value, the first of equals
{
    std::map<T, size_t> n;
    std::pair<T, size_t> best{};
    for (const T &x : v) ++n[x];
    for (const T &x : v) if (n[x] > best.second) best = {x, n[x]};
    return best;
}

int width_of(int v) { int n = 0; for (; v > 0; v >>= 1) ++n; return n; }

struct Field { double score; int bits, inter, ticks; bool operator<(const Field &o) const { return std::tie(score, bits, inter, ticks) > std::tie(o.score, o.bits, o.inter, o.ticks); } };
// Width of the time field and ticks per second, from where the marker bits stay put and how time runs on. Best first.
std::vector<Field> time_field(const std::vector<Buffer> &heads)
{
    std::vector<Field> out;
    for (int n = 1; n <= 16; ++n) for (int inter : {0, 1}) {
        std::vector<std::pair<int, int>> t;     // second, ticks
        size_t legal = 0;
        int top = 0, seconds = 0;
        for (const Buffer &b : heads) if (const auto h = mpeg4_head(b, unsigned(n), unsigned(inter))) {
            ++legal; top = std::max(top, h->ticks);
            if (h->type != 2) t.push_back({seconds += h->seconds, h->ticks});
        }
        if (double(legal) < .8 * double(heads.size())) continue;
        // ticks per second is what makes the steps across a second equal to those within
        std::vector<int> step, ahead, over;
        for (size_t i = 1; i < t.size(); ++i) if (t[i].first == t[i - 1].first) { step.push_back(t[i].second - t[i - 1].second); if (step.back() > 0) ahead.push_back(step.back()); }
        const auto back = std::count_if(step.begin(), step.end(), [](int x) { return x < 0; });
        if (ahead.empty() || double(back) > .05 * double(t.size())) continue;
        const int st = usual(ahead).first;
        for (size_t i = 1; i < t.size(); ++i) if (t[i].first == t[i - 1].first + 1) over.push_back(t[i - 1].second + st - t[i].second);
        const int ticks = !over.empty() && usual(over).first > top ? usual(over).first : 0;
        const double even = double(std::count(step.begin(), step.end(), st)) / double(step.size());
        out.push_back({double(legal) / double(heads.size()) + even + (ticks && width_of(ticks - 1) == n ? .5 : 0) - .02 * inter, n, inter, ticks ? ticks : std::min(65535, top + st)});
    }
    std::sort(out.begin(), out.end());
    return out;
}

struct Solved { Settings cfg; bool sure = false; };
class Solver {
public:
    Solver(Work &w, std::vector<Vop> &vs) : w(w), vs(vs) {}
    std::optional<Solved> run()
    {
        std::vector<Buffer> heads;
        for (const Vop &v : vs) if (heads.size() < 200) heads.push_back(head(v));
        std::vector<Field> fields = time_field(heads);
        for (size_t i = 0; i < std::min<size_t>(3, fields.size()); ++i) if (auto s = with(fields[i])) return s;
        return {};
    }
private:
    using Size = std::pair<int, int>;           // in blocks of 16
    Work &w;
    std::vector<Vop> &vs;

    Buffer head(const Vop &v) { return read(w.src, v.start, std::min(v.end, v.start + 24)); }
    std::vector<Buffer> load(size_t from, size_t to)
    {
        std::vector<Buffer> out;
        for (size_t i = from; i < std::min(to, vs.size()); ++i) out.push_back(read(w.src, vs[i].begin, std::min(vs[i].end, vs[i].begin + LARGEST)));
        return out;
    }

    // The usual sizes and those that are possible.
    static std::vector<Size> sizes(bool rare)
    {
        std::vector<Size> usual;
        auto add = [&](int x, int y) { if (const Size s{(x + 15) / 16, (y + 15) / 16}; std::find(usual.begin(), usual.end(), s) == usual.end()) usual.push_back(s); };
        for (auto [x, y] : {Size{640, 480}, {320, 240}, {176, 144}, {352, 288}, {1280, 720}, {720, 576}, {720, 480}, {854, 480}, {1920, 1080}, {640, 360}, {1440, 1080}, {960, 540}, {1024, 576}, {800, 600}, {960, 720}, {480, 270},
                            {848, 480}, {1920, 1440}, {1600, 900}, {1366, 768}}) add(x, y), add(y, x);
        for (auto [x, y] : {Size{352, 240}, {320, 176}, {432, 240}, {416, 240}, {128, 96}, {160, 128}, {704, 576}}) add(x, y);
        if (!rare) return usual;
        std::vector<Size> out;
        for (int x = 6; x <= 120; ++x) for (int y = 5; y < 69; ++y)
            if (const double r = double(x) / y; r > 1.15 && r < 2.4 && std::find(usual.begin(), usual.end(), Size{x, y}) == usual.end()) out.push_back({x, y});
        return out;
    }

    std::optional<Solved> with(const Field &f)
    {
        std::vector<size_t> keys;
        bool two_way = false;
        for (size_t i = 0; i < vs.size(); ++i) {
            vs[i].head = mpeg4_head(head(vs[i]), unsigned(f.bits), unsigned(f.inter));
            if (!vs[i].head) continue;
            two_way = two_way || vs[i].head->type == 2;
            if (!vs[i].head->type && vs[i].head->coded) keys.push_back(i);
        }
        if (keys.empty()) return {};
        Settings base;
        base.bits = f.bits; base.inter = f.inter; base.low_delay = !two_way;
        base.ticks = width_of(f.ticks - 1) == f.bits ? f.ticks : std::max(1, (1 << f.bits) - 1);
        auto sized = [&](Size s) { Settings c = base; c.width = s.first * 16; c.height = s.second * 16; return c; };

        // Quantiser tables change values, not how the bits are read, so sizes can be tested first.
        std::vector<Buffer> few;
        for (size_t k = 0; k < std::min<size_t>(6, keys.size()); ++k) few.push_back(load(keys[k], keys[k] + 1)[0]);
        std::vector<std::pair<int, Size>> good;
        int top = 0;
        w.stage("size");
        for (bool rare : {false, true}) {
            const std::vector<Size> all = sizes(rare);
            std::vector<int> fits(all.size());
            w.each(all.size(), [&](size_t i) {
                const Settings c = sized(all[i]);
                std::vector<int> ok;
                for (size_t k = 0; k < few.size(); ++k) {
                    if (k == 2 && !ok[0] && !ok[1]) return;
                    ok.push_back(check(c, {&few[k], 1}));
                }
                if (ok[0] || (ok.size() > 1 && ok[1])) for (int x : ok) fits[i] += x;
            });
            good.clear(); top = 0;
            for (size_t i = 0; i < all.size(); ++i) if (fits[i]) good.push_back({fits[i], all[i]}), top = std::max(top, fits[i]);
            if (top >= std::max(1., .7 * double(few.size()))) break;
            top = 0;
        }
        if (!top) return {};
        // too small a size can go unnoticed when pictures are cut into packets, too large a one never does
        int area = 0;
        for (const auto &[n, s] : good) if (n >= .7 * top) area = std::max(area, s.first * s.second);
        std::vector<Settings> all;
        for (bool rare : {false, true}) for (Size s : sizes(rare)) if (s.first * s.second == area)
            for (int quant : {0, 1}) for (int qpel : {0, 1}) { all.push_back(sized(s)); all.back().quant = quant; all.back().qpel = qpel; }
        const size_t first = keys[0];
        struct Try { double score = -9; int good = 0; Settings cfg; };
        const std::vector<Buffer> group = load(first, first + 12);
        std::vector<Try> found(all.size());
        w.each(all.size(), [&](size_t i) {
            double sum = 0;
            int n = 0;
            const int k = check(all[i], group, [&](const media::Image &im) { sum += uneven(im); ++n; });
            found[i] = {n && k >= .6 * double(group.size()) ? double(k) / double(group.size()) - .3 * sum / n : -9, k, all[i]};
        });
        std::erase_if(found, [](const Try &t) { return t.score == -9; });
        if (found.empty()) return {};
        std::stable_sort(found.begin(), found.end(), [](const Try &a, const Try &b) { return a.score > b.score; });

        // Quantiser type and quarter pixels are judged at the next keyframes.
        w.stage("picture");
        std::vector<Settings> same;
        for (const Try &t : found) if (t.cfg.width == found[0].cfg.width && t.cfg.height == found[0].cfg.height && t.good >= found[0].good - 1) same.push_back(t.cfg);
        if (same.size() < 2) return Solved{same[0]};
        const size_t second = keys.size() > 2 ? keys[2] : keys.size() > 1 ? keys[1] : 0, stop = second > first ? std::min(second + 1, first + 260) : first + 60;
        const std::vector<Buffer> longer = load(first, stop);
        std::vector<Drift> drift(same.size());
        w.each(same.size(), [&](size_t i) { check(same[i], longer, [&](const media::Image &im) { drift[i].add(im); }); drift[i].before.reset(); });
        std::map<int, double> grain;            // the smallest of each kind of motion
        for (size_t i = 0; i < same.size(); ++i) { const auto [k, fresh] = grain.insert({same[i].qpel, drift[i].grain()}); if (!fresh) k->second = std::min(k->second, drift[i].grain()); }
        const int qpel = grain.size() > 1 && grain[1] < grain[0] ? 1 : grain.begin()->first == 1 ? 1 : 0;
        std::vector<std::tuple<int, double, size_t>> rank;      // quantiser type, leap, index
        for (size_t i = 0; i < same.size(); ++i) if (same[i].qpel == qpel) rank.push_back({same[i].quant, drift[i].leap(), i});
        std::sort(rank.begin(), rank.end());    // one type is far more common, and it takes clear evidence to say which it is
        Solved s;
        size_t pick = std::get<2>(rank[0]);
        if (rank.size() > 1 && drift[pick].keys) {
            const auto less = std::get<1>(rank[0]) <= std::get<1>(rank[1]) ? rank[0] : rank[1], more = std::get<1>(rank[0]) <= std::get<1>(rank[1]) ? rank[1] : rank[0];
            s.sure = std::get<1>(more) > 1.08 * std::get<1>(less);
            if (s.sure) pick = std::get<2>(less);
        }
        s.cfg = same[pick];
        return s;
    }
};

// Seconds of each picture. B pictures count from the second of the picture before the last one, group headers set the clock.
std::vector<double> mpeg4_times(Source &src, const std::vector<Vop> &vs, int ticks)
{
    std::vector<double> out;
    int base = 0, last = 0;
    for (const Vop &v : vs) {
        if (v.start > v.begin) {
            const Buffer b = read(src, v.begin + 4, v.start);
            Bits r(b);
            const int h = int(r.u(5)), m = int(r.u(6));
            r.u(1);
            base = last = h * 3600 + m * 60 + int(r.u(6));
        }
        if (!v.head) { out.push_back(NAN); continue; }
        const double t = double(v.head->ticks) / ticks;
        if (v.head->type != 2) last = base, base += v.head->seconds, out.push_back(base + t);
        else out.push_back(last + v.head->seconds + t);
    }
    // some phones start every keyframe at zero: time never runs backwards, so put the missing seconds in
    std::vector<double> step;
    double before = NAN;
    size_t n = 0;
    for (size_t i = 0; i < vs.size(); ++i) if (vs[i].head && vs[i].head->type != 2) { if (++n > 1 && out[i] > before) step.push_back(out[i] - before); before = out[i]; }
    if (!step.empty() && step.size() + 1 < n) {
        const double usual = median(step);
        double add = 0;
        before = NAN;
        for (size_t i = 0; i < vs.size(); ++i) {
            if (!vs[i].head) continue;
            const double t = out[i];
            const bool two_way = vs[i].head->type == 2;
            bool late = !std::isnan(before) && !two_way && t + add <= before;
            if (late && t + add + 1 > before && t + add + 1 - before < 2.5 * usual) add += 1, late = false;
            if (late && before - t - add > 2) add = before + usual - t, late = false;
            out[i] = late ? before + usual : t + add;      // one odd picture; the next ones carry on as before
            if (!two_way) before = out[i];
        }
    }
    return out;
}

// Where each picture really ends, as lengths from its begin. The decoder tells for I and P, give or take a misread last block;
// behind a B picture the sound has to show itself.
std::vector<uint64_t> tails(Work &w, const std::vector<Vop> &vs, const Settings &cfg)
{
    std::vector<uint64_t> es(vs.size()), size(vs.size());
    auto load = [&](size_t i) { return read(w.src, vs[i].begin, vs[i].begin + size[i]); };
    auto two_way = [&](size_t i) { return vs[i].head && vs[i].head->type == 2; };
    w.stage("headers");
    Ends ends(cfg);
    for (size_t i = 0; i < vs.size(); ++i) {
        if (i % 64 == 0) w.check(), w.progress("headers", i, vs.size());
        size[i] = std::min(LARGEST, vs[i].end - vs[i].begin);
        es[i] = ends.of(load(i), true);
    }
    media::Gaps rest;
    std::vector<uint64_t> where, lengths;
    for (size_t i = 0; i < vs.size(); ++i) if (es[i] < size[i] && vs[i].head && !two_way(i)) where.push_back(vs[i].begin + es[i]), lengths.push_back(size[i] - es[i]);
    if (where.empty()) return es;
    rest.sizes = lengths;
    rest.read = [&](size_t i, uint64_t from, std::span<uint8_t> to) { if (w.src.read(where[i] + from, to.data(), to.size()) != to.size()) throw std::runtime_error("the input file became shorter"); };
    const auto snd = media::find_aac(rest);
    const auto same = usual(lengths);
    std::sort(lengths.begin(), lengths.end());
    const uint64_t top = lengths.size() < 4 ? 2 * lengths.back() : uint64_t(1.6 * double(lengths[lengths.size() * 9 / 10]));
    if (snd) {
        std::array<bool, 256> lead{};
        for (const media::SoundRun &r : snd->runs) { uint8_t b; rest.read(r.gap, r.begin, {&b, 1}); lead[b] = true; }
        media::Aac dec(snd->rates[0], snd->channels);
        for (size_t i = 0; i < vs.size(); ++i) {
            if (i % 64 == 0) w.check();
            const bool told = es[i] < size[i];
            if (!told && !two_way(i)) continue;
            const Buffer b = load(i);
            auto chain = [&](size_t p) {
                while (p + 5 < b.size() && lead[b[p]]) { const size_t n = dec.length(b, p); if (!n) break; p += n; }
                return p == b.size();
            };
            if (told && chain(size_t(es[i]))) continue;
            // the longest chain of sound that stops exactly at the end
            auto starts = [&](size_t p) { return lead[b[p]] && stuffed(Bytes(b).first(p)) && chain(p); };
            const size_t e = size_t(es[i]);
            if (told) {
                for (size_t k = 0; k <= 12; ++k) {
                    if (e >= k + 8 && starts(e - k)) { es[i] = e - k; break; }
                    if (k && e + k < b.size() && starts(e + k)) { es[i] = e + k; break; }
                }
            } else for (size_t p = size_t(std::max<uint64_t>(8, b.size() - std::min<uint64_t>(top, b.size()))); p + 5 < b.size(); ++p) if (starts(p)) { es[i] = p; break; }
        }
        return es;
    }
    for (size_t i = 0; i < vs.size(); ++i)
        if (es[i] == size[i] && two_way(i) && double(same.second) > .5 * double(where.size()) && size[i] > same.first + 8 && stuffed(Bytes(load(i)).first(size_t(size[i] - same.first)))) es[i] = size[i] - same.first;
    // raw sound comes in pieces of few sizes: put right what is off by a byte or two
    std::map<uint64_t, size_t> n;
    size_t all = 0;
    for (size_t i = 0; i < vs.size(); ++i) if (es[i] < size[i]) ++n[size[i] - es[i]], ++all;
    for (size_t i = 0; i < vs.size(); ++i) for (uint64_t off : {0, 1, 2}) {
        const uint64_t k = size[i] - es[i];
        auto common = [&](uint64_t x) { const auto f = n.find(x); return f != n.end() && double(f->second) >= std::max(3., .1 * double(all)); };
        if (k >= off && common(k - off)) { es[i] += off; break; }
        if (common(k + off) && es[i] > off) { es[i] -= off; break; }
    }
    return es;
}

// What is the same for both formats once the settings are known.
std::optional<Clip> clip(Work &w, const std::vector<Vop> &vs, const Settings &cfg, std::vector<double> clock)
{
    Clip c;
    const std::vector<uint64_t> es = tails(w, vs, cfg);
    c.every = vs.size(); c.codec = cfg.codec; c.width = cfg.width; c.height = cfg.height; c.headers = cfg.headers();
    while (c.first < vs.size() && !(vs[c.first].head && !vs[c.first].head->type)) ++c.first;
    uint64_t p = 0;
    for (size_t i = 0; i < vs.size(); ++i) {
        c.gap(p, vs[i].begin, i);
        p = vs[i].begin + es[i];
        const auto &h = vs[i].head;
        // B pictures right behind the first keyframe refer to one before it
        if (i >= c.first && h && h->coded && !(c.shots.size() == 1 && h->type == 2)) c.shots.push_back({vs[i].begin, p, !h->type, i});
    }
    c.gap(p, w.src.size(), vs.size());
    if (c.shots.size() < 2) return {};
    std::vector<double> t, step;
    for (const Clip::Shot &s : c.shots) t.push_back(clock[s.number]);
    std::sort(t.begin(), t.end());
    for (size_t i = 1; i < t.size(); ++i) step.push_back(t[i] - t[i - 1]);
    const double per = median(step);
    if (per > 0) c.fps = 1 / per, c.clock = std::move(clock);
    return c;
}

}

std::optional<Clip> find_mpeg4(Work &w)
{
    Window d(w.src);
    w.src.stage = "scan";
    std::vector<Vop> vs = vops(d);
    w.src.stage = nullptr;
    if (vs.size() < 5) return {};
    w.stage("headers");
    const auto s = Solver(w, vs).run();
    if (!s) return {};
    auto c = clip(w, vs, s->cfg, mpeg4_times(w.src, vs, s->cfg.ticks));
    if (!c) return {};
    c->title = "MPEG-4 Part 2"; c->container = "start codes"; c->looks = text("%zu pictures of MPEG-4 video, as older cameras and phones made it.", c->every);
    static const std::map<std::pair<int, int>, std::pair<int, int>> CROP = {{{864, 480}, {854, 480}}, {{1920, 1088}, {1920, 1080}}, {{640, 368}, {640, 360}}, {{432, 240}, {426, 240}}, {{960, 544}, {960, 540}}, {{320, 192}, {320, 180}}, {{160, 128}, {160, 120}}};
    if (const auto k = CROP.find({c->width, c->height}); k != CROP.end()) c->width = k->second.first, c->height = k->second.second;
    c->full_width = s->cfg.width; c->full_height = s->cfg.height;
    c->setting = "mpeg_quant"; c->value = s->cfg.quant; c->sure = s->sure;
    c->config = {{"bits", s->cfg.bits}, {"inter", s->cfg.inter}, {"qpel", s->cfg.qpel}, {"res", s->cfg.ticks}, {"low_delay", s->cfg.low_delay}};
    c->make = [cfg = s->cfg](int width, int height, int quant) { Settings x = cfg; x.width = width; x.height = height; x.quant = quant; return x.headers(); };
    return c;
}

std::optional<Clip> find_h263(Work &w)
{
    struct Place { uint64_t at; Stated what; };
    std::vector<Place> all;
    std::vector<std::pair<int, int>> sizes;
    size_t starts = 0;
    Window d(w.src);
    w.src.stage = "scan";
    for (uint64_t p = 0; (p = d.find(p, 0, 3, [](const uint8_t *b) { return !b[1] && (b[2] & 0xfc) == 0x80; })) < d.size; p += 3) {
        ++starts;
        const auto b = d.from(p, 24);
        if (const auto h = h263_head(b.first(std::min<size_t>(24, b.size())))) { all.push_back({p, *h}); if (h->size.first) sizes.push_back(h->size); }
    }
    w.src.stage = nullptr;
    if (sizes.empty()) return {};
    const auto size = usual(sizes).first;
    std::erase_if(all, [&](const Place &x) { return x.what.size.first && x.what.size != size; });
    if (all.size() < 5) return {};
    std::vector<Vop> vs;
    for (size_t i = 0; i < all.size(); ++i) vs.push_back({all[i].at, i + 1 < all.size() ? all[i + 1].at : d.size, all[i].at, all[i].what.head});
    Settings cfg;
    cfg.codec = "h263"; cfg.width = size.first; cfg.height = size.second;
    std::vector<Buffer> few;
    for (size_t i = 0; i < std::min<size_t>(60, vs.size()); ++i) few.push_back(read(w.src, vs[i].begin, std::min(vs[i].end, vs[i].begin + LARGEST)));
    // that many equal headers are proof enough, however damaged the rest
    if (check(cfg, few) < .5 * double(few.size()) && !(all.size() >= 20 && double(all.size()) > .8 * double(starts))) return {};
    std::vector<double> clock;                  // counts 1/29.97 s and starts over after 256
    int64_t t = 0;
    for (size_t i = 0; i < vs.size(); ++i) {
        if (i) { const int step = (vs[i].head->ticks - vs[i - 1].head->ticks) & 255; t += step ? step : 1; }
        clock.push_back(double(t) * 1001 / 30000);
    }
    auto c = clip(w, vs, cfg, std::move(clock));
    if (!c) return {};
    c->title = "H.263"; c->mov = true;
    c->container = "start codes"; c->looks = text("%zu pictures of H.263 video, as phones of the early 2000s made it.", c->every);
    return c;
}

}
