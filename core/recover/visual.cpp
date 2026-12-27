#include "visual.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <type_traits>

namespace uncorrupt {

void count(Histogram &h, const media::Image &im)
{
    const int more = im.bits() - 8;
    for (int y = 0; y < im.plane_height(0); ++y) {
        const uint8_t *p = im.data(0) + im.stride(0) * y;
        if (!more) for (const uint8_t *e = p + im.plane_width(0); p < e; ++p) ++h[*p];
        else for (int x = 0; x < im.plane_width(0); ++x) ++h[size_t((p[2 * x] | p[2 * x + 1] << 8) >> more & 255)];
    }
}

double median(std::vector<double> v)
{
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}

double rounded(double x)
{
    char b[400];
    snprintf(b, sizeof b, "%.3f", x);
    return strtod(b, nullptr);
}

template <class T> static double jump_of(const media::Image &a, const media::Image &b, const media::Image &z, int from, int to)
{
    int64_t ab = 0, bz = 0, sum = 0, square = 0, n = 0;
    for (int p = from; p < to; ++p)
        for (int y = 0; y < a.plane_height(p); ++y) {
            auto row = [&](const media::Image &im) { return reinterpret_cast<const T *>(im.data(p) + im.stride(p) * y); };
            const T *pa = row(a), *pb = row(b), *pz = row(z);
            const int width = a.plane_width(p);
            uint32_t d1 = 0, d2 = 0, s1 = 0;    // a row fits easily
            std::conditional_t<sizeof(T) == 1, uint32_t, uint64_t> s2 = 0;
            for (int x = 0; x < width; ++x) {
                d1 += uint32_t(std::abs(pa[x] - pb[x])); d2 += uint32_t(std::abs(pb[x] - pz[x]));
                s1 += pa[x]; s2 += uint32_t(pa[x]) * pa[x];
            }
            ab += d1; bz += d2; sum += s1; square += int64_t(s2); n += width;
        }
    const double scale = 1 << (a.bits() - 8), mean = double(sum) / double(n), sd = std::sqrt(std::max(0.0, double(square) / double(n) - mean * mean)) / scale;
    return (double(ab) / double(n) / scale + 0.5 * double(bz) / double(n) / scale) / (sd + 1);
}

bool alike(const media::Image &a, const media::Image &b) { return a.width() == b.width() && a.height() == b.height() && a.pixels() == b.pixels(); }

double jump(const media::Image &a, const media::Image &b, const media::Image &z, int from, int to)
{
    if (!alike(a, b) || !alike(b, z)) return 9;
    return a.bits() > 8 ? jump_of<uint16_t>(a, b, z, from, to) : jump_of<uint8_t>(a, b, z, from, to);
}

std::vector<Ranked> rank(const Work &w, const std::vector<int> &values, size_t groups, const std::function<double(int, size_t)> &f, const std::function<double(int)> &prior, unsigned most)
{
    std::vector<double> s(values.size() * groups);
    w.each(s.size(), [&](size_t i) { s[i] = std::log(f(values[i / groups], i % groups)); }, most);
    std::vector<Ranked> out;                    // median: one odd keyframe must not decide
    for (size_t i = 0; i < values.size(); ++i) out.push_back({rounded(median({s.begin() + ptrdiff_t(i * groups), s.begin() + ptrdiff_t((i + 1) * groups)}) + prior(values[i])), values[i]});
    std::sort(out.begin(), out.end(), [](const Ranked &a, const Ranked &b) { return std::pair(a.score, a.value) < std::pair(b.score, b.value); });
    return out;
}

bool unbroken(const Index &ix, const Config &cfg, std::span<const Picture> run)
{
    const uint32_t mask = (1u << cfg.log2_frame_num) - 1;
    int64_t last = -1;
    for (const Picture &p : run.first(run.size() - 1)) {      // the last one starts anew
        const Slice &s = ix.slices[p.first];
        const uint32_t n = s.reader().u(unsigned(cfg.log2_frame_num));
        if (last >= 0 && ((n - uint32_t(last)) & mask) > 1) return false;
        if (s.ref) last = n;
    }
    return true;
}

std::vector<Loaded> runs(Work &w, const Index &ix, const Config &cfg)
{
    constexpr size_t COUNT = 3, LONGEST = 60 * 5;
    std::vector<size_t> keys;
    for (size_t i = 0; i < ix.pics.size(); ++i) if (ix.key(i)) keys.push_back(i);
    std::vector<Picture> all;                   // ranges of pictures here
    for (size_t k = 0; k + 1 < keys.size(); ++k) {
        const size_t a = keys[k], b = keys[k + 1];
        if (b - a < 2 || b + 1 - a > LONGEST) continue;
        if (unbroken(ix, cfg, std::span(ix.pics).subspan(a, b + 1 - a))) all.push_back({a, b + 1 - a});
    }
    std::stable_sort(all.begin(), all.end(), [](const Picture &a, const Picture &b) { return a.count < b.count; });
    std::vector<Loaded> out;
    for (size_t i = 0; i < all.size() && out.size() < COUNT;) {
        std::vector<Loaded> some;               // flipped bits only show up in decoding
        for (; i < all.size() && some.size() < COUNT; ++i) some.push_back(w.load(ix, std::span(ix.pics).subspan(all[i].first, all[i].count)));
        std::vector<char> clean(some.size());
        w.each(some.size(), [&](size_t k) { clean[k] = judge(cfg, some[k].pics).clean(); }, crowd(cfg));
        for (size_t k = 0; k < some.size() && out.size() < COUNT; ++k) if (clean[k]) out.push_back(std::move(some[k]));
    }
    return out;
}

namespace {

std::vector<Ranked> rank(Work &w, const Config &cfg, int Config::*field, const std::vector<int> &values, bool chroma, const std::vector<Loaded> &rs, const std::function<double(int)> &prior)
{
    return rank(w, values, rs.size(), [&](int v, size_t run) {
        Config c = cfg;
        c.*field = v;
        const std::vector<media::Image> im = judge(c, rs[run].pics, 3).images;
        return im.size() < 3 ? 9 : jump(im[2], im[1], im[0], chroma, chroma ? 3 : 1);
    }, prior, crowd(cfg));
}

std::vector<int> range(int from, int to) { std::vector<int> v; for (; from < to; ++from) v.push_back(from); return v; }

}

std::optional<bool> full_range(Work &w, const Index &ix, const Config &cfg, bool whiter)
{
    std::vector<Picture> keys, use;
    for (size_t i = 0; i < ix.pics.size(); ++i) if (ix.key(i)) keys.push_back(ix.pics[i]);
    for (size_t i = 0, step = std::max<size_t>(1, keys.size() / 6); i < keys.size() && use.size() < 8; i += step) use.push_back(keys[i]);
    const Loaded l = w.load(ix, use);
    const std::vector<media::Image> im = judge(cfg, l.pics, SIZE_MAX).images;
    Histogram h{};
    for (const media::Image &x : im) count(h, x);
    return full_range(h, whiter);
}

std::optional<bool> full_range(const Histogram &all, bool whiter)
{
    const uint64_t total = std::accumulate(all.begin(), all.end(), uint64_t(0));
    if (!total) return {};
    Histogram h = all;
    if (whiter) std::fill(h.begin() + 235, h.end(), 0);
    auto share = [&](size_t a, size_t b) { uint64_t n = 0; for (; a < b; ++a) n += h[a]; return double(n) / double(total); };
    auto used = [&](size_t a, size_t b) { int n = 0; for (; a < b; ++a) n += double(h[a]) / double(total) > 1e-5; return n; };
    if (share(0, 14) + share(239, 256) > .01 || used(0, 11) >= 8 || used(241, 256) >= 8) return true;
    // footage that reaches both ends of the narrow range and stops there
    if (share(14, 22) > 1e-4 && share(229, 239) > 1e-4) return false;
    return {};
}

Look settle(Work &w, const Index &ix, Config cfg, const std::vector<int> &nrefs)
{
    Look look;
    const std::vector<Loaded> rs = runs(w, ix, cfg);
    if (rs.empty()) { look.cfg = cfg; return look; }
    w.progress("picture", 0, 4);
    if (!cfg.cabac) {
        look.info.push_back({"init_qp", rank(w, cfg, &Config::init_qp, range(14, 41), false, rs, [](int q) { return q == 26 ? 0 : 0.1; })});
        cfg.init_qp = look.info.back().by[0].value;
    }
    w.progress("picture", 1, 4);
    if (nrefs.size() > 1) {                     // several reference counts decode without complaint
        const auto r = rank(w, cfg, &Config::nref0, nrefs, false, rs, [&](int v) { return 0.05 * (v != cfg.nref0); });
        cfg.nref0 = r[0].value;
        const double d = r[1].score - r[0].score;
        if (.001 < d && d < .04) look.info.push_back({"nref0", r});
    }
    w.progress("picture", 2, 4);
    const auto r = rank(w, cfg, &Config::scaling, {0, 1}, false, rs, [](int v) { return 0.1 * v; });
    cfg.scaling = r[0].value;
    if (r[0].value || r[1].score - r[0].score < .2) look.info.push_back({"scaling", r});
    w.progress("picture", 3, 4);
    look.info.push_back({"chroma_qp", rank(w, cfg, &Config::chroma_qp, range(-6, 7), true, rs, [](int q) { return q == 0 ? 0 : q == -2 ? 0.05 : 0.1; })});
    cfg.chroma_qp = look.info.back().by[0].value;
    look.cfg = cfg;
    return look;
}

// A wrong QP base only scales the contrast, which no single picture can disprove. But few recordings clip,
// and most come close to it, so the value just below the onset of clipping is a fair first guess.
std::optional<int> contrast(Work &w, const Index &ix, const Config &cfg)
{
    size_t k = 0;
    while (k < ix.pics.size() && !ix.key(k)) ++k;
    if (k == ix.pics.size()) return {};
    const Loaded l = w.load(ix, {&ix.pics[k], 1});
    const int lo = cfg.full_range ? 3 : 14, hi = cfg.full_range ? 252 : 240;
    std::optional<int> best;
    for (int q = 10; q < 46; ++q) {
        w.check();
        Config c = cfg;
        c.init_qp = q;
        const std::vector<media::Image> im = judge(c, l.pics, SIZE_MAX).images;
        if (im.empty()) continue;
        Histogram h{};
        count(h, im[0]);
        uint64_t n = 0, clipped = 0;
        for (int v = 0; v < 256; ++v) { n += h[size_t(v)]; if (v <= lo - 6 || v >= hi + 7) clipped += h[size_t(v)]; }
        auto at = [&](uint64_t i) { size_t v = 0; for (uint64_t sum = h[0]; sum <= i; sum += h[++v]) {} return double(v); };
        auto percentile = [&](double p) { const double x = p / 100 * double(n - 1), f = std::floor(x); const double a = at(uint64_t(f)), b = at(std::min(n - 1, uint64_t(f) + 1)); return a + (b - a) * (x - f); };
        if (double(clipped) / double(n) > .001 || percentile(.5) < lo || percentile(99.5) > hi) return std::max(10, best.value_or(q) - 1);
        best = q;
    }
    return best;
}

Rgba thumbnail(const media::Image &im, bool full)
{
    const int step = std::max(1, im.width() / 480), w = (im.width() + step - 1) / step, h = (im.height() + step - 1) / step;
    // players take small pictures for the older colour standard as long as nothing says otherwise
    const bool hd = im.height() >= 720;
    const float kr = hd ? .2126f : .299f, kb = hd ? .0722f : .114f, kg = 1 - kr - kb;
    const float ys = full ? 1 : 255 / 219.f, cs = full ? 1 : 255 / 224.f;
    const int deep = im.bits() - 8;
    const int cx = im.plane_width(1) < im.width() ? 2 : 1, cy = im.plane_height(1) < im.height() ? 2 : 1;
    Rgba out{w, h, std::vector<uint8_t>(size_t(w) * size_t(h) * 4)};
    uint8_t *p = out.data.data();
    auto byte = [](float v) { return uint8_t(std::clamp(v + .5f, 0.f, 255.f)); };
    for (int y = 0; y < im.height(); y += step)
        for (int x = 0; x < im.width(); x += step, p += 4) {
            auto get = [&](int k, int i, int j) {
                const uint8_t *row = im.data(k) + im.stride(k) * j;
                return deep ? float(row[2 * i] | row[2 * i + 1] << 8) / float(1 << deep) : float(row[i]);
            };
            auto at = [&](int k) { return im.planes() > k ? get(k, x / cx, y / cy) - 128 : 0; };
            const float l = (get(0, x, y) - (full ? 0 : 16)) * ys;
            const float u = at(1) * cs * 2 * (1 - kb), v = at(2) * cs * 2 * (1 - kr);
            p[0] = byte(l + v); p[1] = byte(l - (kb * u + kr * v) / kg); p[2] = byte(l + u); p[3] = 255;
        }
    return out;
}

}
