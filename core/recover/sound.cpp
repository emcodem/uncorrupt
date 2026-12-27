#include "sound.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <tuple>

namespace uncorrupt {
namespace {

void rank(std::vector<Fit> &v) { std::sort(v.begin(), v.end(), [](const Fit &a, const Fit &b) { return std::tie(a.score, a.rate, a.fps) < std::tie(b.score, b.rate, b.fps); }); }

}

// Step size between neighbours relative to loudness: well under 1 for sound read the right way, above 1 for anything else.
std::optional<double> rough(std::span<const uint8_t> d, Pcm f, size_t ch)
{
    const size_t w = size_t(f.width);
    if (d.size() < 32 * w * ch) return {};
    std::vector<double> x(d.size() / w);
    size_t tiny = 0;
    for (size_t i = 0; i < x.size(); ++i) {
        const uint8_t *p = &d[i * w];
        if (f.real) {
            const uint32_t bits = f.little ? uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24
                                           : uint32_t(p[3]) | uint32_t(p[2]) << 8 | uint32_t(p[1]) << 16 | uint32_t(p[0]) << 24;
            float v;
            std::memcpy(&v, &bits, 4);
            if (!(std::fabs(v) <= 4)) return {};
            tiny += v != 0 && std::fabs(v) < 1e-12f;
            x[i] = std::trunc(std::clamp(double(v), -1.0, 1.0) * 32767);
        } else x[i] = int16_t(f.little ? p[w - 2] | p[w - 1] << 8 : p[0] << 8 | p[1]);      // of longer whole numbers the top two bytes
    }
    if (f.real && double(tiny) / double(x.size()) > .01) return {};
    if (w == 4 && !f.real) {                    // floats and pairs of 16-bit samples also look like slow 32-bit sound
        std::vector<double> low(x.size());
        double mean = 0, square = 0, loud = 0, step = 0;
        for (size_t i = 0; i < low.size(); ++i) { const uint8_t *p = &d[i * w]; mean += low[i] = int16_t(f.little ? p[0] | p[1] << 8 : p[2] << 8 | p[3]); }
        mean /= double(low.size());
        for (double v : low) square += (v - mean) * (v - mean), loud += std::fabs(v - mean);
        for (size_t i = ch; i < low.size(); ++i) step += std::fabs(low[i] - low[i - ch]);
        if (std::sqrt(square / double(low.size())) > 8 && step / double(low.size() - ch) < .7 * loud / double(low.size())) return {};
        if (rough(d, {4, f.little, true}, ch)) return {};
    }
    const size_t rows = x.size() / ch, n = rows * ch;
    if (rows < 32) return {};
    double all = 0, square = 0, step = 0, loud = 0;
    std::vector<double> mean(ch);
    for (size_t i = 0; i < n; ++i) mean[i % ch] += x[i], all += x[i];
    all /= double(n);
    for (size_t c = 0; c < ch; ++c) mean[c] /= double(rows);
    for (size_t i = 0; i < n; ++i) { square += (x[i] - all) * (x[i] - all); loud += std::fabs(x[i] - mean[i % ch]); }
    if (std::sqrt(square / double(n)) < 8) return {};
    for (size_t i = ch; i < n; ++i) step += std::fabs(x[i] - x[i - ch]);
    step = step / double(n - ch) / (loud / double(n) + 1);
    if (ch == 1) {                              // two equal channels read as one move only at every second step
        double e[2] = {};
        for (size_t i = 1; i < n; ++i) e[(i - 1) % 2] += std::fabs(x[i] - x[i - 1]);
        e[0] /= double(n / 2); e[1] /= double((n - 1) / 2);
        if (std::min(e[0], e[1]) < .5 * std::max(e[0], e[1])) return 1 + step;
    }
    return step;
}

const std::vector<double> FPS = {30, 25, 24, 60, 50, 30000 / 1001., 24000 / 1001., 60000 / 1001., 15, 20, 12};

// Writers add sound whenever it falls behind the picture, so (pictures, sound frames) is a digital line
// whose slope is known far more precisely than a ratio of totals.
std::vector<Fit> staircase(const std::vector<Point> &points, const std::vector<int> &rates, const std::vector<double> &fps)
{
    const std::vector<Point> p(points.begin() + (points.size() > 60 ? 10 : 0), points.end());      // recorders stumble at the start
    std::vector<Fit> out;
    std::vector<double> e(p.size()), step(p.size() - 1), sorted;
    for (size_t i = 0; i < rates.size(); ++i)
        for (size_t j = 0; j < fps.size(); ++j) {
            for (size_t k = 0; k < p.size(); ++k) e[k] = p[k].frames - p[k].pictures * rates[i] / fps[j] / 1024;
            for (size_t k = 0; k + 1 < p.size(); ++k) step[k] = std::fabs(e[k + 1] - e[k]);
            sorted = step;
            std::sort(sorted.begin(), sorted.end());
            const double at = .95 * double(sorted.size() - 1), f = std::floor(at);
            const double a = sorted[size_t(f)], b = sorted[std::min(sorted.size() - 1, size_t(f) + 1)];
            const double limit = std::max(1.2, 1.5 * (a + (b - a) * (at - f)));
            // cut at lost data or a recorder hiccup
            double sum = 0, weight = 0;
            auto spread = [&](size_t from, size_t to) { const auto [lo, hi] = std::minmax_element(e.begin() + ptrdiff_t(from), e.begin() + ptrdiff_t(to)); return *hi - *lo; };
            for (size_t from = 0, k = 1; k <= p.size(); ++k) {
                if (k < p.size() && step[k - 1] <= limit) continue;
                if (k - from > 20) sum += double(k - from) * spread(from, k), weight += double(k - from);
                from = k;
            }
            const double s = weight ? sum / weight : spread(0, p.size());
            out.push_back({s + .02 * double(i) + (std::fmod(fps[j], 1) ? .05 : 0) + .02 * (j > 2), rates[i], fps[j], 0});
            out.back().error = out.back().score < 6 ? 0 : 1;
        }
    rank(out);
    return out;
}

// Samples per picture pin down sample rate and picture rate as a pair, assuming equal durations.
std::vector<Fit> durations(double samples, double pictures, const std::vector<int> &rates, const std::vector<double> &fps)
{
    std::vector<Fit> out;
    for (size_t i = 0; i < rates.size(); ++i)
        for (size_t j = 0; j < fps.size(); ++j) {
            const double e = std::fabs(std::log(samples / pictures / (rates[i] / fps[j])));
            out.push_back({e + .0004 * double(i) + .0006 * double(j), rates[i], fps[j], e});
        }
    rank(out);
    return out;
}

// Phones put a second of sound in front and then store large pieces: sound per picture from the steps in between.
std::optional<Fit> by_pieces(const std::vector<Point> &p, const std::vector<int> &rates, const std::vector<double> &fps)
{
    if (p.size() < 4) return {};
    std::vector<Point> d;
    std::vector<double> slope;
    for (size_t i = 1; i < p.size(); ++i) {
        const Point s{p[i].pictures - p[i - 1].pictures, p[i].frames - p[i - 1].frames};
        if (s.pictures <= 0) continue;
        d.push_back(s);
        if (s.frames > 0) slope.push_back(s.frames / s.pictures);
    }
    if (slope.empty()) return {};
    std::sort(slope.begin(), slope.end());
    const size_t n = slope.size();
    const double m = n % 2 ? slope[n / 2] : (slope[n / 2 - 1] + slope[n / 2]) / 2;
    int near = 0;
    double x = 0, y = 0;
    for (const Point &s : d) if (std::fabs(s.frames / s.pictures / m - 1) < .25) ++near, x += s.pictures, y += s.frames;
    if (near < 3 || x < 30) return {};
    return durations(y * 1024, x, rates, fps)[0];
}

// Phones let the frame rate wander, so no exact line fits: the common pair nearest to the average slope.
std::optional<Fit> roughly(const std::vector<Point> &p, const std::vector<int> &rates)
{
    if (p.size() <= 8) return {};
    double mx = 0, my = 0, xx = 0, xy = 0;
    for (const Point &q : p) mx += q.pictures, my += q.frames;
    mx /= double(p.size()); my /= double(p.size());
    for (const Point &q : p) xx += (q.pictures - mx) * (q.pictures - mx), xy += (q.pictures - mx) * (q.frames - my);
    const double slope = xx > 0 ? xy / xx * 1024 : 0;
    if (slope <= 0) return {};
    std::optional<Fit> best;
    for (size_t i = 0; i < std::min<size_t>(2, rates.size()); ++i)
        for (double f : {30, 60, 25, 50, 24, 120, 240}) {
            const double e = std::fabs(std::log(slope / (rates[i] / f)));
            if (!best || e + .01 * double(i) < best->score) best = Fit{e + .01 * double(i), rates[i], f, e};
        }
    return best;
}

Pick pick(const std::vector<Point> &points, double samples, size_t pictures, bool counted, const std::vector<int> &rates, const std::vector<double> &fps)
{
    Pick p;
    p.fits = counted ? staircase(points, rates, fps) : durations(samples, double(pictures), rates, fps);
    if (p.fits.size() > 4) p.fits.resize(4);
    auto take = [&](const Fit &f, Pick::How how) { p.how = how; p.rate = f.rate; p.fps = f.fps; };
    if (p.fits[0].error < .02) take(p.fits[0], Pick::exact);
    else if (!counted) {}
    else if (const auto a = by_pieces(points, rates, fps); a && a->score < .035) take(*a, Pick::pieces);
    else if (const auto b = roughly(points, rates); b && b->score < .1) take(*b, Pick::near);
    return p;
}

bool sounds(std::span<const uint8_t> b)
{
    b = b.first(std::min<size_t>(b.size(), 4096));
    for (const Pcm f : {Pcm{2, true, false}, {2, false, false}, {3, true, false}, {3, false, false}, {4, true, true}})
        for (size_t ch : {1, 2})
            for (size_t k = 0; k < std::min(size_t(f.width), b.size()); ++k)
                if (const auto r = rough(b.subspan(k), f, ch); r && *r < .35) return true;
    return false;
}

}
