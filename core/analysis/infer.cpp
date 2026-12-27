#include "infer.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <numeric>
#include <tuple>
#include <unordered_set>

namespace uncorrupt {
namespace {

constexpr double FAIL = -12.0;      // the bits are illegal
constexpr double GAP = -3.5;        // legal but unexpected: pictures may simply be missing here
constexpr double PROOF = 20;        // what a seldom used parameter set id needs, about one in a million by chance
constexpr size_t SOME = 240;        // slices or pictures looked at, enough to be sure

// Compensated like Python's sum(): the ranking of near ties must not depend on rounding.
struct Sum {
    double hi = 0, lo = 0;
    void add(double x) { const double t = hi + x; lo += std::fabs(hi) >= std::fabs(x) ? (hi - t) + x : (x - t) + hi; hi = t; }
    double value() const { return lo != 0 && std::isfinite(lo) ? hi + lo : hi; }
};

// Counts values, remembering the order in which they first came.
struct Tally {
    std::vector<std::pair<int64_t, uint32_t>> v;
    uint32_t n = 0;
    void add(int64_t x)
    {
        ++n;
        for (auto &e : v) if (e.first == x) { ++e.second; return; }
        v.push_back({x, 1});
    }
    double entropy() const                      // bits needed for all of them
    {
        Sum s;
        for (const auto &e : v) s.add(e.second * std::log2(double(e.second) / n));
        return -s.value();
    }
};

int64_t mod(int64_t a, int64_t m) { return (a % m + m) % m; }

enum Field : uint8_t { DIRECT, OVERRIDE, N0, N1, REORDER0, REORDER1, WLUMA, WCHROMA, W0_LUMA, W0_CHROMA, W1_LUMA, W1_CHROMA, IDRMARK, MMCO, CABAC_IDC, QP, DEBLOCK, ALPHA, BETA, FIELDS };

struct Tail {
    unsigned proven = 0;                        // bits proven by padding
    size_t count = 0;
    struct { Field name; int64_t value; size_t bits; } f[FIELDS];
    void set(Field name, int64_t value, size_t bits)      // a repeated field keeps its place but takes the last value
    {
        size_t i = 0;
        while (i < count && f[i].name != name) ++i;
        if (i == count) ++count;
        f[i] = {name, value, bits};
    }
};
struct TailSettings { bool cabac, wp, wb, dbc; int n0, n1; bool poc_delta = false; };

// Parse the rest of a slice header. False if illegal.
bool tail(const Slice &s, const Config &k, const TailSettings &a, Tail &f)
{
    Bits r = s.reader();
    auto u = [&](Field name, unsigned n) { const size_t p = r.pos; const uint32_t v = r.u(n); f.set(name, v, r.pos - p); return v; };
    auto ue = [&](Field name) { const size_t p = r.pos; const uint32_t v = r.ue(); f.set(name, v, r.pos - p); return v; };
    auto se = [&](Field name) { const size_t p = r.pos; const int64_t v = r.se(); f.set(name, v, r.pos - p); return v; };
    r.u(unsigned(k.log2_frame_num));
    const bool field = !k.frame_mbs_only && r.u(1);
    if (field) r.u(1);
    if (s.idr) r.ue();
    if (k.poc_type == 0) r.u(unsigned(k.log2_poc));
    if (a.poc_delta && !field && k.poc_type == 0) r.se();
    const char t = s.type;
    if (t == 'B') u(DIRECT, 1);
    if (t == 'P' || t == 'B') {
        const int lists = t == 'B' ? 2 : 1;
        int64_t n[2] = {a.n0, a.n1};
        if (u(OVERRIDE, 1)) {
            n[0] = int64_t(ue(N0)) + 1;
            if (t == 'B') n[1] = int64_t(ue(N1)) + 1;
            if (n[0] > 32 || n[1] > 32) return false;
        }
        for (int l = 0; l < lists; ++l) {
            if (!u(Field(REORDER0 + l), 1)) continue;
            int i = 0;
            for (; i < 34; ++i) {
                const uint32_t op = r.ue();
                if (op == 3) break;
                if (op > 2 || r.over) return false;
                r.ue();
            }
            if (i == 34) return false;
        }
        if (t == 'P' ? a.wp : a.wb) {
            if (ue(WLUMA) > 7 || ue(WCHROMA) > 7) return false;
            for (int l = 0; l < lists; ++l)
                for (int64_t i = 0; i < n[l]; ++i)
                    for (int c = 0; c < 2; ++c) {
                        if (!u(Field(W0_LUMA + 2 * l + c), 1)) continue;
                        for (int j = 0; j <= c; ++j) if (std::abs(r.se()) > 128 || std::abs(r.se()) > 128) return false;
                    }
        }
    }
    if (s.ref) {
        if (s.idr) u(IDRMARK, 2);
        else if (u(MMCO, 1)) {
            int i = 0;
            for (; i < 35; ++i) {
                const uint32_t op = r.ue();
                if (op == 0) break;
                if (op > 6 || r.over) return false;
                if (op != 5) r.ue();
                if (op == 3) r.ue();
            }
            if (i == 35) return false;
        }
    }
    if (a.cabac && t != 'I' && ue(CABAC_IDC) > 2) return false;
    if (std::abs(se(QP)) > 51) return false;
    if (a.dbc) {
        const uint32_t d = ue(DEBLOCK);
        if (d > 2) return false;
        if (d != 1 && (std::abs(se(ALPHA)) > 6 || std::abs(se(BETA)) > 6)) return false;
    }
    if (r.over) return false;
    if (a.cabac) {
        const unsigned pad = unsigned(-int64_t(r.pos) & 7);
        if (r.u(pad) != (1u << pad) - 1) return false;
        f.proven = pad;
    }
    return true;
}

bool legal(const Slice &s, const Config &c, Tail &f)
{
    if (c.each.empty()) return tail(s, c, {c.cabac != 0, c.weighted_pred != 0, c.weighted_bipred == 1, c.deblock_ctl != 0, c.nref0, c.nref1, c.poc_delta != 0}, f);
    const auto p = std::find_if(c.each.begin(), c.each.end(), [&](const Config::Pps &x) { return x.id == s.pps; });
    return p != c.each.end() && tail(s, c, {p->cabac != 0, p->weighted_pred != 0, p->weighted_bipred == 1, p->deblock_ctl != 0, p->nref0, p->nref1, p->poc_delta != 0}, f);
}
bool legal(const Slice &s, const Config &c) { Tail f; return legal(s, c, f); }

// Bits explained over all slices of one type: proven padding plus predictable fields.
double explained(const std::vector<const Slice *> &ss, const Config &k, const TailSettings &a)
{
    double score = 0;
    struct { Tally values; uint64_t used = 0; } fields[FIELDS];
    std::vector<Field> seen;                    // in order of appearance: adding up in another order rounds differently
    for (const Slice *s : ss) {
        Tail f;
        if (!tail(*s, k, a, f)) { score += FAIL; continue; }
        score += f.proven;
        for (size_t i = 0; i < f.count; ++i) {
            auto &x = fields[f.f[i].name];
            if (!x.values.n) seen.push_back(f.f[i].name);
            x.values.add(f.f[i].value); x.used += f.f[i].bits;
        }
    }
    for (Field name : seen) {
        const auto &x = fields[name];
        Sum cost;
        for (const auto &e : x.values.v) cost.add(1 + 2 * std::log2(double(1 + std::abs(e.first))));
        score += double(x.used) - x.values.entropy() - cost.value();
    }
    return score;
}

void rank(std::vector<Guess> &v) { std::stable_sort(v.begin(), v.end(), [](const Guess &a, const Guess &b) { return a.score > b.score; }); }

uint32_t frame_num(const Slice &s, const Config &c) { return s.reader().u(unsigned(c.log2_frame_num)); }

// Those of the seldom used ids that are no chance matches: together their slices must prove PROOF bits, by padding, by
// counters that go on from the picture before, and by repeating the counters of the slice before.
std::vector<uint32_t> rare_ids(std::span<const Slice> slices, const Config &cfg, const std::vector<uint32_t> &ids)
{
    struct Now { uint8_t header = 0; char type = 0; uint32_t pps = 0, num = 0, poc = 0; bool operator==(const Now &) const = default; };
    std::vector<double> bits(ids.size());
    std::optional<Now> last;
    int64_t prev = -1;
    const int poc_bits = cfg.poc_type == 0 ? cfg.log2_poc : 0;
    for (const Slice &s : slices) {
        Bits r = s.reader();
        const uint32_t num = r.u(unsigned(cfg.log2_frame_num));
        if (!cfg.frame_mbs_only && r.u(1)) r.u(1);
        if (s.idr) r.ue();
        const Now now{s.header, s.type, s.pps, num, r.u(unsigned(poc_bits))};
        if (const auto k = std::find(ids.begin(), ids.end(), s.pps); k != ids.end()) {
            Tail f;
            const bool fits = s.first_mb ? last == now : s.idr ? num == 0 : prev >= 0 && mod(num - prev, int64_t(1) << cfg.log2_frame_num) <= 1;
            const int gain = cfg.log2_frame_num + (s.first_mb ? poc_bits : -!s.idr);
            bits[size_t(k - ids.begin())] += fits && legal(s, cfg, f) ? f.proven + gain : FAIL;
        }
        last = now;
        if (s.ref) prev = num;
    }
    std::vector<uint32_t> out;
    for (size_t i = 0; i < ids.size(); ++i) if (bits[i] >= PROOF) out.push_back(ids[i]);
    return out;
}

// Ranked (log2_frame_num, frame_mbs_only, poc_type, log2_poc), the rest left at its default.
std::vector<Guess> counters(std::span<const Slice> slices)
{
    std::vector<const Slice *> pics;
    for (const Slice &s : slices) if (s.first_mb == 0 && pics.size() < SOME) pics.push_back(&s);
    std::vector<Guess> res;
    std::vector<size_t> pos(pics.size());       // behind the frame number
    for (int fnw = 4; fnw <= 16; ++fnw)
        for (int prog = 1; prog >= 0; --prog) {
            double score = 0;
            int64_t prev = -1;                  // none yet
            const int64_t m = int64_t(1) << fnw;
            for (size_t i = 0; i < pics.size(); ++i) {
                const Slice &s = *pics[i];
                Bits r = s.reader();
                const int64_t fn = r.u(unsigned(fnw));
                const bool field = !prog && r.u(1);
                if (field) r.u(1);
                bool expected;
                if (s.idr) { expected = fn == 0; r.ue(); }
                else expected = prev < 0 || fn == (prev + 1) % m || (field && fn == prev);
                score += expected ? fnw : fn != prev || field ? GAP : FAIL;      // a frame never repeats the number of a reference
                if (!expected && !s.ref) prev = mod(fn - 1, m);      // one lost reference is one gap, not one per picture
                if (!prog) score -= 1;
                if (s.ref) prev = fn;
                pos[i] = r.pos;
            }
            Config c;
            c.log2_frame_num = fnw; c.frame_mbs_only = prog; c.poc_type = 2; c.log2_poc = 4;
            res.push_back({score, c});
            c.poc_type = 0;
            for (int pw = 4; pw <= 16; ++pw) {
                Tally deltas;
                int64_t last = 0, steps = 0;
                const int64_t half = int64_t(1) << (pw - 1);
                double sc = score;
                for (size_t i = 0; i < pics.size(); ++i) {
                    const Slice &s = *pics[i];
                    Bits r = s.reader();
                    r.pos = pos[i];
                    const int64_t v = r.u(unsigned(pw));
                    if (s.idr) { last = 0; sc += v == 0 ? 4 : -4; }
                    const int64_t d = mod(v - last + half, 2 * half) - half;
                    if (std::abs(d) > 40 || (d == 0 && !s.idr && prog)) sc += FAIL;      // reordered too far, or a repeated time
                    deltas.add(d); steps = std::gcd(steps, d); last = v;
                }
                if (deltas.n) sc += double(deltas.n) * pw - deltas.entropy() - double(deltas.v.size()) * pw;
                sc += steps == 0 ? (pics.size() > 3 ? -20 : 0) : steps == 1 ? 0 : steps == 2 ? 8 : -30;
                c.log2_poc = pw;
                res.push_back({sc, c});
            }
        }
    rank(res);
    return res;
}

// Ranked picture-parameter fields visible in slice headers, given the counters.
std::vector<Guess> tails(std::span<const Slice> slices, const Config &known)
{
    std::vector<const Slice *> is, ps, bs;
    for (const Slice &s : slices.first(std::min(SOME, slices.size()))) {
        if (s.type == 'I') is.push_back(&s);
        if (s.type == 'P') ps.push_back(&s);
        if (s.type == 'B') bs.push_back(&s);
    }
    std::vector<Guess> opts;
    for (bool cabac : {true, false})
        for (bool dbc : {true, false}) {
            Config c = known;
            c.cabac = cabac; c.deblock_ctl = dbc; c.weighted_pred = c.weighted_bipred = 0; c.nref0 = c.nref1 = 1;
            const double i = explained(is, known, {cabac, false, false, dbc, 1, 1});
            double p = explained(ps, known, {cabac, false, false, dbc, 1, 1}), b = explained(bs, known, {cabac, false, false, dbc, 1, 1});
            if (!ps.empty()) for (int n = 1; n < 7; ++n) {
                const double x = explained(ps, known, {cabac, true, false, dbc, n, 1}) - 1;
                if (x > p) { p = x; c.weighted_pred = 1; c.nref0 = n; }
            }
            if (!bs.empty()) for (int n = 1; n < 5; ++n) for (int m = 1; m < 3; ++m) {
                const double x = explained(bs, known, {cabac, false, true, dbc, n, m}) - 1;
                if (x > b) { b = x; c.weighted_bipred = 1; c.nref1 = m; }
            }
            opts.push_back({i + p + b, c});
        }
    rank(opts);
    return opts;
}

}

Slice::Slice(std::span<const uint8_t> unit)
{
    unit = unit.first(std::min(unit.size(), HEAD));
    header = unit[0]; ref = header >> 5; idr = (header & 31) == 5;
    starts = unit.size() > 1 && unit[1] & 0x80;
    size_t k = 0;
    // from the header byte on, which is never zero, so nothing is lost by leaving it out of the output
    for (size_t i = 1; i < unit.size();)
        if (i + 2 < unit.size() && !unit[i] && !unit[i + 1] && unit[i + 2] == 3) { k += 2; i += 3; }
        else bits[k++] = unit[i++];
    n = uint16_t(k * 8);
    Bits r(bits.data(), n);
    first_mb = r.ue();
    type = "PBIpi"[r.ue() % 5];
    pps = r.ue();
    pos = uint16_t(r.pos);
}

Slice read_slice(Source &src, const Unit &u)
{
    uint8_t b[Slice::HEAD] = {};
    const size_t n = src.read(u.data(), b, size_t(std::min<uint64_t>(u.size, sizeof b)));
    return Slice({b, std::max<size_t>(n, 1)});
}

std::vector<Picture> pictures(std::span<const Slice> slices)
{
    std::vector<Picture> out;
    for (size_t i = 0; i < slices.size(); ++i) {
        if (slices[i].starts || out.empty()) out.push_back({i, 0});
        ++out.back().count;
    }
    return out;
}

std::vector<Guess> infer(std::span<const Slice> slices, size_t keep)
{
    if (slices.empty()) return {};
    const uint32_t id = slices[0].pps;
    Tally ids;
    for (const Slice &s : slices) ids.add(s.pps);
    std::vector<uint32_t> more;
    for (const auto &e : ids.v) if (e.first != id && e.second >= std::max(3.0, .05 * double(slices.size()))) more.push_back(uint32_t(e.first));
    std::sort(more.begin(), more.end());
    if (more.size() > 8) more.resize(8);

    const std::vector<Guess> cs = counters(slices);
    std::vector<Guess> out;
    size_t extra = 0;
    for (size_t i = 0; i < cs.size(); ++i) {
        if (i >= 12 && (cs[i].cfg.poc_type != 2 || ++extra > 3)) continue;      // the simple POC type always gets its chance
        const std::vector<Guess> ts = tails(slices, cs[i].cfg);
        for (const Guess &t : ts) {
            out.push_back({cs[i].score + t.score, t.cfg});
            out.back().cfg.pps_id = id; out.back().cfg.more_pps = more;
        }
    }
    rank(out);
    if (!out.empty()) {
        std::vector<uint32_t> rare;
        for (const auto &e : ids.v) if (e.first != id && std::find(more.begin(), more.end(), uint32_t(e.first)) == more.end()) rare.push_back(uint32_t(e.first));
        std::sort(rare.begin(), rare.end());
        if (!rare.empty()) rare = rare_ids(slices, out[0].cfg, rare);
        if (rare.size() > 8 - more.size()) rare.resize(8 - more.size());
        for (Guess &g : out) g.cfg.more_pps.insert(g.cfg.more_pps.end(), rare.begin(), rare.end());
    }
    // the POC type is the weakest inference, so always offer both to the decoder
    std::vector<Guess> top(out.begin(), out.begin() + ptrdiff_t(std::min(keep, out.size())));
    if (top.empty()) return top;
    const int type = top[0].cfg.poc_type;
    int other = 0;
    for (size_t i = 0; i < out.size() && other < 2; ++i) {
        if (out[i].cfg.poc_type == type || out[i].cfg.frame_mbs_only != 1) continue;
        ++other;
        if (i >= keep) top.push_back(out[i]);
    }
    return top;
}

std::vector<size_t> consistent(std::span<const Slice> pics, const Config &cfg)
{
    const int64_t m = int64_t(1) << cfg.log2_frame_num;
    Tally kinds;
    auto kind = [](const Slice &s) { return int64_t(s.header) << 40 | int64_t(uint8_t(s.type)) << 32 | s.pps; };
    for (const Slice &s : pics) kinds.add(kind(s));
    auto count = [&](const Slice &s) { return std::find_if(kinds.v.begin(), kinds.v.end(), [&](const auto &e) { return e.first == kind(s); })->second; };
    auto fits = [&](int64_t a, int64_t b) { return b == 0 || mod(b - a, m) <= 1; };
    std::vector<size_t> out;
    int64_t prev = -1;
    for (size_t i = 0; i < pics.size(); ++i) {
        const Slice &s = pics[i];
        if (!legal(s, cfg)) continue;
        const int64_t fn = frame_num(s, cfg);
        const bool rare = count(s) <= std::max<size_t>(2, pics.size() / 100);
        if (rare && !s.idr && prev >= 0 && i + 1 < pics.size() && !fits(prev, fn) && fits(prev, frame_num(pics[i + 1], cfg))) continue;
        out.push_back(i);
        if (s.ref) prev = fn;
    }
    return out;
}

std::vector<size_t> order(std::span<const Slice> pics, const Config &cfg)
{
    std::vector<size_t> pts(pics.size());
    std::vector<std::pair<int64_t, size_t>> group;
    size_t base = 0;
    auto flush = [&] {
        std::sort(group.begin(), group.end());
        for (const auto &e : group) pts[e.second] = base++;
        group.clear();
    };
    int64_t high = 0;
    const int64_t m = int64_t(1) << cfg.log2_poc;
    for (size_t i = 0; i < pics.size(); ++i) {
        const Slice &s = pics[i];
        if (s.idr) { flush(); high = 0; }
        if (cfg.poc_type != 0) { group.push_back({int64_t(i), i}); continue; }
        Bits r = s.reader();
        r.u(unsigned(cfg.log2_frame_num));
        if (!cfg.frame_mbs_only && r.u(1)) r.u(1);
        if (s.idr) r.ue();
        const int64_t v = r.u(unsigned(cfg.log2_poc)), poc = high + mod(v - high + m / 2, m) - m / 2;
        if (s.ref) high = poc;
        group.push_back({poc, i});
    }
    flush();
    return pts;
}

bool readable(Source &src, const Unit &u, const Config &cfg)
{
    if (u.size < 6) return false;
    uint8_t b[Slice::HEAD], last = 0;
    const size_t n = src.read(u.data(), b, size_t(std::min<uint64_t>(u.size, sizeof b)));
    if (n < 6 || !slice_start({b, n})) return false;
    const Slice s({b, n});
    if (s.pps != cfg.pps_id && std::find(cfg.more_pps.begin(), cfg.more_pps.end(), s.pps) == cfg.more_pps.end()) return false;
    // the only part that reads the whole unit comes last
    return legal(s, cfg) && src.read(u.data() + u.size - 1, &last, 1) == 1 && last && escaped(src, u.data(), u.data() + u.size);
}

std::vector<Unit> fitting(std::span<const Unit> units, std::span<const Unit> vcl, std::span<const Slice> slices, const Config &cfg)
{
    const int64_t m = int64_t(1) << cfg.log2_frame_num;
    struct Shot { size_t at; bool alone, idr, ref, field; int64_t num; uint32_t poc; double odd; };
    std::vector<Shot> v;                        // the first slices of pictures
    std::vector<bool> keep(units.size(), true);
    for (size_t i = 0, k = 0; i < units.size(); ++i) {
        const bool alone = (!i || units[i - 1].end < units[i].pos) && (i + 1 == units.size() || units[i].end < units[i + 1].pos);
        if (k == vcl.size() || vcl[k].pos != units[i].pos) { keep[i] = !alone; continue; }
        const Slice &s = slices[k++];
        Bits r = s.reader();
        Shot x{i, alone, s.idr, s.ref != 0, false, r.u(unsigned(cfg.log2_frame_num)), 0, 0};
        if (!cfg.frame_mbs_only && r.u(1)) x.field = true, r.u(1);
        if (s.idr) r.ue();
        if (cfg.poc_type == 0) x.poc = r.u(unsigned(cfg.log2_poc));
        if (alone && !legal(s, cfg)) keep[i] = false;
        else if (s.starts) v.push_back(x);
        else if (alone) keep[i] = !v.empty() && std::tie(x.idr, x.ref, x.num, x.poc) == std::tie(v.back().idr, v.back().ref, v.back().num, v.back().poc);
    }
    // A time that another picture nearby has, or one between those of all the others. Near: well within one turn of the counter.
    const size_t near = cfg.poc_type == 0 && cfg.frame_mbs_only ? size_t(1) << (cfg.log2_poc - 3) : 0;
    const bool even = size_t(std::count_if(v.begin(), v.end(), [](const Shot &x) { return x.poc % 2; })) * 20 < v.size();
    for (size_t i = 0; near && i < v.size(); ++i) {
        if (!v[i].alone || v[i].idr) continue;
        if (even && v[i].poc % 2) v[i].odd = 1.5;
        auto twin = [&](size_t k) { if (v[k].poc == v[i].poc) v[i].odd = std::max(v[i].odd, v[k].alone ? .5 : 1.5); };
        for (size_t k = i; k && i - k < near && !v[k].idr;) twin(--k);
        for (size_t k = i + 1; k < v.size() && k - i <= near && !v[k].idr; ++k) twin(k);
    }
    // The way through the pictures on which the frame numbers run most smoothly. A chance match breaks them twice, lost
    // pictures only once, so leaving one out has to cost something in between.
    constexpr double OUT = 1.25;
    auto fits = [&](const Shot &a, const Shot &b) { return b.idr || (a.field || b.field ? mod(b.num - a.num, m) <= 1 : b.num == mod(a.num + a.ref, m)); };
    std::vector<double> cost(v.size() + 1);
    std::vector<size_t> from(v.size() + 1);
    for (size_t i = 0; i <= v.size(); ++i) {
        cost[i] = i ? 1e9 : 0;
        for (size_t k = i, out = 0; k-- && out < 32; ++out) {
            const double c = cost[k] + OUT * double(out) + (i < v.size() ? v[i].odd + !fits(v[k], v[i]) : 0);
            if (c < cost[i]) cost[i] = c, from[i] = k;
            if (!v[k].alone) break;
        }
    }
    std::vector<size_t> strays;
    for (size_t i = v.size(); i; i = from[i]) for (size_t k = from[i] + 1; k < i; ++k) strays.push_back(v[k].at);
    // more than a few are the habit of an encoder
    if (strays.size() <= std::max<size_t>(2, v.size() / 20)) for (size_t i : strays) keep[i] = false;
    std::vector<Unit> out;
    for (size_t i = 0; i < units.size(); ++i) if (keep[i]) out.push_back(units[i]);
    return out;
}

std::vector<Unit> missing(Source &src, std::span<const Unit> before, std::span<const Unit> after, const Config &cfg)
{
    std::unordered_set<uint64_t> old;
    for (const Unit &u : before) old.insert(u.pos);
    struct Entry { size_t at; bool known, idr, ref, first; int64_t num; };
    std::vector<Entry> seq;
    for (size_t i = 0; i < after.size(); ++i) {
        const Slice s = read_slice(src, after[i]);
        if (AVC.vcl(s.header)) seq.push_back({i, old.count(after[i].pos) != 0, s.idr, s.ref != 0, s.first_mb == 0, frame_num(s, cfg)});
    }
    std::vector<size_t> next(seq.size());       // the known slice that comes after
    for (size_t i = seq.size(), k = i; i--;) { next[i] = k; if (seq[i].known) k = i; }
    const int64_t m = int64_t(1) << cfg.log2_frame_num;
    std::vector<bool> drop(after.size());
    int64_t last = -1;
    for (size_t i = 0; i < seq.size(); ++i) {
        const Entry &e = seq[i];
        if (!e.known) {
            bool fits;
            if (!e.first) fits = last >= 0 && e.num == last;      // a further slice of the picture before
            else if (last < 0 || next[i] == seq.size()) fits = e.idr;
            else {
                const Entry &x = seq[next[i]];
                const int64_t jump = mod(x.num - last, m), step = x.idr ? 0 : jump, here = mod(e.num - last, m);
                fits = (step > 1 && (e.idr || (here > 0 && here < step))) || (e.idr && x.num <= 1 && !x.idr && jump > 1);
            }
            if (!fits) { drop[e.at] = true; continue; }
        }
        if (e.ref) last = e.num;
    }
    std::vector<Unit> out;
    for (size_t i = 0; i < after.size(); ++i) if (!drop[i]) out.push_back(after[i]);
    return out;
}

}
