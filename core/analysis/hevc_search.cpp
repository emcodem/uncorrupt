// The search for HEVC settings: header layouts first, then block structure, QP and size by reading symbols.
#include "hevc.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <numeric>
#include <set>
#include <unordered_set>

namespace uncorrupt::hevc {
namespace {

using Row = vr_hevc_params;
using Result = vr_hevc_result;

// ---- header layouts ----

struct Heads {                                  // headers read so far, in the order they were read
    std::vector<std::pair<int, std::optional<Header>>> v;
    const Header *at(int i) const { for (const auto &x : v) if (x.first == i) return x.second ? &*x.second : nullptr; return nullptr; }
};
struct Fit { double score = 0; Layout h; Heads os; };      // os: unsure ones are left out here
struct Layouts { size_t skip = 0, first = 0, count = 0; std::vector<Fit> fits; };      // header i belongs to picture skip + first + i
struct Alive { int bad; Layout h; Heads os; };

// Layouts that read every header so far alike are one hypothesis.
std::string alike(const Alive &x, bool early)
{
    std::vector<int> k;
    for (const auto &[i, o] : x.os.v) {
        k.push_back(i);
        if (!o) k.push_back(-1);
        else if (o->unsure) k.insert(k.end(), {-2, o->poc});
        else k.insert(k.end(), {int(o->start), o->delta, o->sao_luma, o->sao_chroma, o->type, o->poc, o->set, o->n0, o->n1, o->merge, o->mvd0, o->cabac_init});
    }
    if (early) k.insert(k.end(), {x.h.lists_mod, x.h.nsets, x.h.n0});
    return {reinterpret_cast<const char *>(k.data()), k.size() * sizeof(int)};
}

// Header layouts that are legal and whose reference lists point at pictures that exist. more: also defaults and lists
// that depend on the lost headers. ps: first slice of each picture, from the first keyframe on.
std::vector<Fit> legal(std::span<const Rbsp *const> ps, bool more)
{
    const std::vector<int> pocs = {8, 7, 4, 5, 6, 9, 10, 11, 12, 13, 14, 15, 16}, sets = {0, 1, 2, 4, 8, 16, 32, 64}, both = {0, 1}, no = {0};
    // How many pictures a named list holds matters when lists can be reordered: assume each until refuted.
    auto forks = [&](const Layout &h, const Rbsp &b) {
        std::vector<Layout> out{h};
        if (!more || !h.lists_mod || !h.nsets) return out;
        auto o = header(b, h, 2);
        if (!o) o = header(b, h, 1);
        if (!o || o->set < 0 || h.held[size_t(o->set)]) return out;
        out.push_back(h);
        out[0].held[size_t(o->set)] = 1; out[1].held[size_t(o->set)] = 2;
        return out;
    };
    using Take = std::function<void(const Alive &)>;
    auto step_all = [&](const std::function<void(const Take &)> &all, const std::vector<int> &idx) {
        std::vector<Alive> alive;
        if (idx.empty()) { all([&](const Alive &x) { alive.push_back(x); }); return alive; }
        for (size_t step = 0; step < idx.size(); ++step) {
            const int i = idx[step];
            std::vector<Alive> next;
            const Take take = [&](const Alive &x) {
                for (const Layout &h : forks(x.h, *ps[size_t(i)])) {
                    auto o = header(*ps[size_t(i)], h);
                    const int bad = x.bad + !o;
                    if (bad > int(step + 4) / 8) continue;
                    next.push_back({bad, h, x.os});
                    next.back().os.v.push_back({i, std::move(o)});
                }
            };
            if (step) for (const Alive &x : alive) take(x); else all(take);
            alive = std::move(next);
            if (step != 3 && step != 8 && step != 16) continue;
            // parallel rows always come with a table of row positions
            std::erase_if(alive, [](const Alive &x) { return x.h.wpp && std::none_of(x.os.v.begin(), x.os.v.end(), [](const auto &o) { return o.second && o.second->entries; }); });
            std::unordered_set<std::string> seen;
            std::erase_if(alive, [&](const Alive &x) { return !seen.insert(alike(x, step < 16)).second; });
        }
        return alive;
    };
    std::vector<int> plain, rest, opens, closed;
    for (int i = 0; i < int(ps.size()); ++i) (idr(ps[size_t(i)]->kind()) ? plain : rest).push_back(i);
    for (int i : rest) (irap(ps[size_t(i)]->kind()) && opens.size() < 3 ? opens : closed).push_back(i);
    // keyframes that carry no reference lists settle the shared switches cheaply
    std::vector<int> some(plain.begin(), plain.begin() + ptrdiff_t(std::min<size_t>(6, plain.size())));
    std::vector<Alive> alive = step_all([&](const Take &take) {
        for (int sao : {1, 0}) for (int off : both) for (int over : both) for (int lf : {1, 0}) for (int wpp : both) for (int output : more ? no : both) {
            Layout h;
            h.sao = sao; h.chroma_off = off; h.deblock_override = over; h.lf = lf; h.wpp = wpp; h.output = output;
            take({0, h, {}});
        }
    }, some);
    if (!rest.empty()) {
        auto inter = [&](const std::vector<Alive> &from, const Take &take) {
            for (const Alive &x : from) for (int poc : pocs) for (int tmvp : {1, 0}) for (int lt : more ? no : both) for (int n : sets) for (int n0 : more ? std::vector<int>{1, 2, 3} : std::vector<int>{1}) {
                Alive y = x;
                y.h.poc = poc; y.h.tmvp = tmvp; y.h.lt = lt; y.h.nsets = n; y.h.rps_bits = n ? std::bit_width(unsigned(n)) - 1 : 0; y.h.n0 = n0;
                take(y);
            }
        };
        auto late = [&](const Alive &x, const Take &take) {      // these mean nothing in keyframes
            for (int mod : both) for (int cabac : both) for (int wp : both) for (int wb : more ? no : both) {
                Alive y = x;
                y.h.lists_mod = mod; y.h.cabac_init = cabac; y.h.wp = wp; y.h.wb = wb;
                take(y);
            }
        };
        if (plain.empty()) std::erase_if(alive, [](const Alive &x) { return x.h.output || x.h.chroma_off; });
        if (!opens.empty()) {
            alive = step_all([&](const Take &take) { inter(alive, take); }, opens);
            alive = step_all([&](const Take &take) { for (const Alive &x : alive) late(x, take); }, closed);
        } else alive = step_all([&](const Take &take) { inter(alive, [&](const Alive &x) { late(x, take); }); }, closed);
    }
    std::vector<Fit> out;
    for (Alive &x : alive) {
        double score = -12.0 * x.bad;
        const int m = 1 << x.h.poc;
        std::vector<int> known;
        std::vector<const Header *> use;
        auto is_known = [&](int poc) { return std::find(known.begin(), known.end(), poc) != known.end(); };
        for (int i = 0; i < int(ps.size()); ++i) {
            const Header *o = x.os.at(i);
            if (!o) continue;
            if (idr(ps[size_t(i)]->kind())) { known = {0}; continue; }
            if (o->unsure || o->set >= 0) score += o->set >= 0 ? 2 : -1;
            for (size_t k = 0; k < o->nrefs; ++k) score += is_known(((o->poc + o->refs[k].distance) % m + m) % m) ? 4 : -8;
            score += is_known(o->poc) ? -8 : 1;
            known.push_back(o->poc);
            if (!o->unsure) use.push_back(o);
        }
        // real encoders keep switches still from slice to slice
        int same = 0, jumps = 0;
        for (size_t i = 0; i + 1 < use.size(); ++i) {
            const Header &a = *use[i], &b = *use[i + 1];
            same += (a.mvd0 == b.mvd0) + (a.cabac_init == b.cabac_init) + (a.merge == b.merge) + (a.sao_luma == b.sao_luma && a.sao_chroma == b.sao_chroma);
            jumps += std::abs(a.delta - b.delta);
        }
        score += same * .5;
        score -= jumps * .05;
        out.push_back({score, x.h, std::move(x.os)});
    }
    std::stable_sort(out.begin(), out.end(), [](const Fit &a, const Fit &b) { return a.score > b.score; });
    if (out.size() > 120) out.resize(120);
    for (Fit &f : out) for (auto &o : f.os.v) if (o.second && o.second->unsure) o.second.reset();
    return out;
}

Layouts layouts(std::span<const Slices> pics)
{
    constexpr size_t LIMIT = 40;
    // Damaged or foreign units at the start can spoil everything, so begin again further on if need be.
    for (size_t skip : {0, 2, 7, 20}) {
        if (skip && pics.size() < skip + 3) break;
        std::vector<const Rbsp *> ps;
        for (size_t i = skip; i < std::min(pics.size(), skip + LIMIT); ++i) ps.push_back(&pics[i][0]);
        size_t first = 0;
        while (first < ps.size() && !idr(ps[first]->kind())) ++first;
        if (first == ps.size()) first = 0;
        ps.erase(ps.begin(), ps.begin() + ptrdiff_t(first));
        Layouts l{skip, first, ps.size(), legal(ps, false)};
        // where none fits well, also defaults and lists that depend on the lost headers
        if (l.fits.empty() || l.fits[0].score < 1.5 * double(ps.size())) {
            for (Fit &f : legal(ps, true)) l.fits.push_back(std::move(f));
            std::stable_sort(l.fits.begin(), l.fits.end(), [](const Fit &a, const Fit &b) { return a.score > b.score; });
        }
        if (l.fits.size() > 120) l.fits.resize(120);
        if (!l.fits.empty()) return l;
    }
    return {};
}

// ---- what is tried ----

const int COMMON[][2] = {{1920, 1080}, {1280, 720}, {3840, 2160}, {2704, 1520}, {2688, 1512}, {2560, 1440}, {4096, 2160}, {2720, 1530}, {4000, 3000}, {2704, 2028}, {5312, 2988}, {5120, 2880},
    {1920, 1440}, {2592, 1944}, {1440, 1080}, {854, 480}, {848, 480}, {960, 540}, {640, 360}, {640, 480}, {1024, 576}, {720, 480}, {720, 576}, {800, 600}, {960, 720}, {7680, 4320}, {3072, 1728}, {2304, 1296}, {1600, 900}, {1366, 768}, {480, 270}, {320, 240}};

struct Size { int w, h; bool operator==(const Size &) const = default; };

std::vector<Size> crops()                       // common sizes, both ways round
{
    std::vector<Size> v;
    for (const auto &c : COMMON) v.push_back({c[0], c[1]}), v.push_back({c[1], c[0]});
    return v;
}
Size coded(Size s, int k) { return {(s.w + k - 1) & -k, (s.h + k - 1) & -k}; }      // blocks can only be whole
std::vector<Size> make_sizes()
{
    std::vector<Size> v;
    for (int k : {8, 16, 32}) for (const Size &c : crops()) if (const Size s = coded(c, k); std::find(v.begin(), v.end(), s) == v.end()) v.push_back(s);
    return v;
}
constexpr int TALL = 8640;
std::vector<int> make_widths(bool known)
{
    std::set<int> v;
    if (known) for (const Size &s : make_sizes()) v.insert(s.w);
    else for (int w = 128; w < 8193; w += 8) v.insert(w);
    return {v.begin(), v.end()};
}

struct Kind { int chroma = 1, depth = 8, bypass = 0; };
struct Block {                                  // structure of blocks
    int ctb, min_cb, max_tb, min_tb = 2, cu_qp_delta = 0, qp_delta_depth = 0, depth_intra = 0, sign_hiding = 0, transform_skip = 0, amp = 0, depth_inter = 0;
    Kind kind;
    void on(Row &r) const
    {
        r.log2_ctb = ctb; r.log2_min_cb = min_cb; r.log2_max_tb = max_tb; r.log2_min_tb = min_tb; r.cu_qp_delta = cu_qp_delta; r.qp_delta_depth = qp_delta_depth;
        r.depth_intra = depth_intra; r.sign_hiding = sign_hiding; r.transform_skip = transform_skip; r.amp = amp; r.depth_inter = depth_inter;
    }
};
void on(const Kind &k, Row &r) { r.chroma_format = k.chroma; r.bit_depth = k.depth; r.transquant_bypass = k.bypass; }

const int SHAPES[][3] = {{6, 3, 5}, {5, 4, 5}, {5, 3, 5}, {4, 3, 4}, {6, 3, 4}, {6, 4, 5}, {5, 3, 4}, {5, 4, 4}, {4, 3, 3}};

std::vector<Block> structures()                 // the usual ones
{
    std::vector<Block> v;
    const int qps[][2] = {{1, 0}, {1, 1}, {1, 2}, {0, 0}, {1, 3}};
    for (const auto &s : SHAPES) for (const auto &q : qps) for (int d = 0; d < 4; ++d) for (int sign : {1, 0}) for (int skip : {0, 1})
        if (q[1] <= s[0] - s[1]) v.push_back({s[0], s[1], s[2], 2, q[0], q[1], d, sign, skip, 0, 0, {}});
    return v;
}

std::vector<Block> every_structure()            // all the standard allows (without raw pcm blocks)
{
    std::vector<Block> v;
    for (int c : {6, 5, 4}) for (int m : {3, 4, 5, 6}) for (int x : {5, 4, 3}) for (int n : {2, 3, 4}) {
        if (m > c || x > c || n >= m || n > x) continue;
        for (int q : {-1, 0, 1, 2, 3}) for (int d = 0; d < 5; ++d) for (int sign : {1, 0}) for (int skip : {0, 1})
            if (q <= c - m && d <= c - n) v.push_back({c, m, x, n, q >= 0, std::max(q, 0), d, sign, skip, 0, 0, {}});
    }
    return v;
}

const int DEFAULTS[][2] = {{1, 1}, {2, 2}, {2, 1}, {3, 1}, {3, 3}, {4, 1}, {4, 4}, {3, 2}, {4, 2}};      // reference counts

int columns(const Row &f) { return (f.width + (1 << f.log2_ctb) - 1) >> f.log2_ctb; }
int total(const Row &f) { return columns(f) * ((f.height + (1 << f.log2_ctb) - 1) >> f.log2_ctb); }
int address_bits(const Row &f) { return std::bit_width(unsigned(std::max(0, total(f) - 1))); }

// What a header says about its slice.
void slice(Row &r, const Header &o, int wpp)
{
    r.start = int(o.start); r.slice_type = o.type; r.sao_luma = o.sao_luma; r.sao_chroma = o.sao_chroma; r.wpp = wpp; r.nref0 = o.n0; r.nref1 = o.n1;
    r.max_merge = o.merge; r.mvd_l1_zero = o.mvd0; r.cabac_init_flag = o.cabac_init;
}
Settings row_of(const Header &o, int wpp) { Settings r; slice(r, o, wpp); return r; }
bool alike(const Row &a, const Row &b) { return !std::memcmp(&a, &b, sizeof a); }

Settings with(const Row &r) { Settings f; static_cast<Row &>(f) = r; return f; }

bool exact(const Result &r) { return r.status == VR_END && r.bits == r.total_bits; }

// Header of a slice that does not start a picture, now that the address width is known.
std::optional<Header> later(const Settings &f, const Rbsp &u, Layout h, int bits = -1)
{
    h.addr = bits < 0 ? address_bits(f) : bits;
    if (f.dependent >= 0) h.dependent = f.dependent;
    return header(u, h);
}

// The first slice covers the picture, or stops exactly where the next one says it starts.
bool whole(const Settings &f, int blocks, const Slices &pic, const Layout &h)
{
    if (pic.size() == 1) return blocks == total(f);
    if (blocks >= total(f)) return false;
    const auto o = later(f, pic[1], h);
    return o && o->addr == blocks;
}

// Whether slices may depend on earlier ones only shows in pictures made of several.
std::vector<Settings> both(Settings f, const Slices &pic)
{
    if (pic.size() < 2) return {f};
    std::vector<Settings> v{f, f};
    v[0].dependent = 0; v[1].dependent = 1;
    return v;
}

template <class K> std::vector<size_t> best_first(size_t n, K key)      // stable
{
    std::vector<size_t> i(n);
    std::iota(i.begin(), i.end(), size_t(0));
    std::stable_sort(i.begin(), i.end(), [&](size_t a, size_t b) { return key(a) > key(b); });
    return i;
}

class Search {
public:
    Search(const Runner &run, std::span<const Slices> all) : run(run), all(all), normal(structures()), sizes(make_sizes()), common(make_widths(true)), every(make_widths(false)) {}
    std::vector<Solution> solve();
    std::vector<int> heights(const Settings &f, const Slices &pic, const Layout &h, const Header &o, int init);
private:
    // Effort is counted in symbols read, so that the result does not depend on the computer. About a second of one core.
    static constexpr uint64_t SECOND = 40'000'000;

    struct Lead { Settings f; double strength; };
    struct Strongest { std::vector<Row> rows; std::vector<double> sig; };
    enum Widths { KNOWN, MORE, EVERY, DEEP };

    void note(const std::string &s) const { if (run.note) run.note(s); }

    template <class F> std::vector<Result> parse(const Rbsp &b, size_t n, F row)
    {
        std::vector<Result> out(n);
        const size_t piece = std::clamp<size_t>(n / 256, 1, 64);
        run.each((n + piece - 1) / piece, [&](size_t j) {
            Row r[64];
            const size_t from = j * piece, count = std::min(n - from, piece);
            for (size_t i = 0; i < count; ++i) r[i] = row(from + i);
            vr_hevc_parse(b.b.data(), int32_t(b.b.size()), r, int32_t(count), &out[from], 1);
        });
        for (const Result &r : out) spent += uint64_t(r.bins) + uint64_t(r.bypass) + 300;
        if (run.progress && limit) run.progress(std::min(1.0, double(spent) / double(limit)));
        return out;
    }
    std::vector<Result> parse(const Rbsp &b, const std::vector<Settings> &f) { return parse(b, f.size(), [&](size_t i) -> const Row & { return f[i]; }); }

    // Fits with every height at which the blocks read could fill the picture, as far as they do so.
    std::vector<Settings> fill_height(const std::vector<Settings> &fs, const std::vector<std::pair<int, int>> &rows, const Slices &pic, const Layout &h)
    {
        std::vector<Settings> ts, out;
        for (size_t i = 0; i < fs.size(); ++i)
            for (int y = rows[i].first; y <= rows[i].second; y += 1 << fs[i].log2_min_cb) ts.push_back(fs[i]), ts.back().height = y;
        const std::vector<Result> r = parse(pic[0], ts);
        for (size_t i = 0; i < ts.size(); ++i) if (exact(r[i])) for (const Settings &g : both(ts[i], pic)) if (whole(g, r[i].ctus, pic, h)) out.push_back(g);
        return out;
    }
    static std::pair<int, int> around(const Row &f, int blocks) { const int n = blocks / columns(f), c = f.log2_ctb; return {std::max(1, n - 1) << c, (n + 2) << c}; }

    bool chain(const Settings &f, const Slices &pic, const Layout &h, const Header &o, int init);
    std::vector<Settings> attempt(const Slices &pic, const Layout &h, const Header &o, const Row &base, const std::vector<int> &qps, std::span<const Block> blocks, bool any_width, bool own_kind = false);
    Strongest strongest(const Rbsp &b, const Row &base, std::span<const Block> blocks, std::span<const Kind> kinds, int reach);
    std::vector<Settings> by_signal(size_t pic, const Layout &h, const Header &o, std::span<const Block> blocks, std::span<const Kind> kinds, int reach, Widths widths, std::vector<Lead> &leads);
    std::vector<Settings> by_rows(size_t pic, const Layout &h, const Header &o, std::span<const Block> blocks, std::span<const Kind> kinds, std::vector<Lead> &leads);
    std::vector<Solution> follow(const std::vector<Lead> &leads, const Header &o, uint64_t until, bool known, bool any);
    std::vector<Solution> small(uint64_t budget);
    std::vector<Solution> confirm(std::vector<Settings> hits, const Fit &l, int delta);

    const Slices &pic(size_t i) const { return all[lays.skip + lays.first + i]; }
    size_t length(size_t i) const { return pic(i)[0].size; }

    const Runner &run;
    std::span<const Slices> all;
    const std::vector<Block> normal;
    const std::vector<Size> sizes;
    const std::vector<int> common, every;       // widths
    Layouts lays;
    std::map<std::string, Strongest> memo;
    uint64_t spent = 0, limit = 0;
};

// All slices of a picture end exactly and follow each other to the last block.
bool Search::chain(const Settings &f, const Slices &pic, const Layout &h, const Header &first, int init)
{
    int at = 0;
    for (size_t n = 0; n < pic.size(); ++n) {
        const auto o = n ? later(f, pic[n], h) : std::optional(first);
        if (!o || o->addr != at) return false;
        Settings g = f;
        slice(g, *o, h.wpp);
        g.qp = init + o->delta; g.first_ctu = at;
        const Result r = parse(pic[n], {g})[0];
        if (!exact(r)) return false;
        at += r.ctus;
    }
    return at == total(f);
}

// Heights for which the slices of a picture follow each other exactly up to its last block.
std::vector<int> Search::heights(const Settings &f, const Slices &pic, const Layout &h, const Header &o, int init)
{
    std::vector<int> out;
    std::map<int, std::vector<int>> groups;
    Settings t = f;
    for (int y = 1 << f.log2_min_cb; y <= TALL; y += 1 << f.log2_min_cb) t.height = y, groups[address_bits(t)].push_back(y);
    for (const auto &[bits, ys] : groups) {
        int at = 0;
        for (size_t n = 0; n < pic.size(); ++n) {
            const auto q = n ? later(f, pic[n], h, bits) : std::optional(o);
            if (!q || q->addr != at) break;
            Settings g = f;
            slice(g, *q, h.wpp);
            g.qp = init + q->delta; g.first_ctu = at; g.height = TALL;
            if (n + 1 < pic.size()) {
                const Result r = parse(pic[n], {g})[0];
                if (!exact(r)) break;
                at += r.ctus;
                continue;
            }
            std::vector<Settings> ts;
            for (int y : ys) { g.height = y; if (total(g) > at) ts.push_back(g); }
            const std::vector<Result> r = parse(pic[n], ts);
            for (size_t i = 0; i < ts.size(); ++i) if (exact(r[i]) && at + r[i].ctus == total(ts[i])) out.push_back(ts[i].height);
        }
    }
    return out;
}

// Settings under which the picture's first slice ends on its last bit, at a plausible block.
std::vector<Settings> Search::attempt(const Slices &pic, const Layout &h, const Header &o, const Row &base, const std::vector<int> &qps, std::span<const Block> blocks, bool any_width, bool own_kind)
{
    const size_t S = any_width ? size_t((4097 - 128 + 7) / 8) : sizes.size(), B = blocks.size();
    auto row = [&](size_t i) {
        Row r = base;
        r.qp = qps[i / (S * B)];
        const Block &b = blocks[i / S % B];
        b.on(r);
        if (own_kind) on(b.kind, r);
        if (any_width) r.width = 128 + 8 * int(i % S), r.height = TALL; else r.width = sizes[i % S].w, r.height = sizes[i % S].h;
        return r;
    };
    const std::vector<Result> r = parse(pic[0], qps.size() * S * B, row);
    std::vector<Settings> out;
    if (!any_width) {
        for (size_t i = 0; i < r.size(); ++i) if (exact(r[i])) for (const Settings &g : both(with(row(i)), pic)) if (whole(g, r[i].ctus, pic, h)) out.push_back(g);
    } else {                                    // the right width gets furthest before running off the bottom edge
        std::vector<Settings> fs;
        std::vector<std::pair<int, int>> ys;
        auto top = best_first(r.size(), [&](size_t i) { return double(r[i].bits - base.start * 8) / std::max(1, r[i].total_bits - base.start * 8); });
        if (top.size() > 300) top.resize(300);
        for (size_t i : top) fs.push_back(with(row(i))), ys.push_back(around(fs.back(), r[i].ctus));
        out = fill_height(fs, ys, pic, h);
    }
    if (pic.size() > 1) std::erase_if(out, [&](const Settings &f) { return !chain(f, pic, h, o, f.qp - o.delta); });
    return out;
}

Search::Strongest Search::strongest(const Rbsp &b, const Row &base, std::span<const Block> blocks, std::span<const Kind> kinds, int reach)
{
    auto row = [&](size_t i) {
        Row r = base;
        blocks[i % blocks.size()].on(r); i /= blocks.size();
        r.qp = int(i % 52);
        on(kinds[i / 52], r);
        r.max_ctus = std::max(1, reach >> r.log2_ctb);
        return r;
    };
    auto signal = [](const Result &r) { return r.status == VR_LIMIT ? double(r.signal) : -1e9; };
    size_t n = blocks.size() * 52 * kinds.size();
    std::vector<size_t> use(n);
    std::iota(use.begin(), use.end(), size_t(0));
    if (n > 8000) {                             // a look at a quarter of the area rules most of them out
        const std::vector<Result> r = parse(b, n, [&](size_t i) { Row x = row(i); x.max_ctus = std::max(1, x.max_ctus / 4); return x; });
        use = best_first(n, [&](size_t i) { return signal(r[i]); });
        use.resize(n /= 6);
    }
    const std::vector<Result> r = parse(b, n, [&](size_t i) { return row(use[i]); });
    auto top = best_first(n, [&](size_t i) { return signal(r[i]); });
    top.resize(std::min<size_t>(24, top.size()));
    Strongest s;
    for (size_t i : top) {
        const double v = signal(r[i]) / 16;
        if (v <= std::max(12.0, signal(r[top[0]]) / 16 / 3)) continue;
        s.rows.push_back(row(use[i])); s.sig.push_back(v);
    }
    return s;
}

// Wrong settings read noise, and noise looks perfectly random to the decoder's own model. So the first
// few blocks already show which block structure and QP are right, whatever the picture size is.
std::vector<Settings> Search::by_signal(size_t which, const Layout &h, const Header &o, std::span<const Block> blocks, std::span<const Kind> kinds, int reach, Widths widths, std::vector<Lead> &leads)
{
    const Slices &p = pic(which);
    const Rbsp &b = p[0];
    Row base = row_of(o, h.wpp);
    base.width = 8192; base.height = TALL;
    std::string key(reinterpret_cast<const char *>(&base), sizeof base);
    for (size_t v : {which, blocks.size(), size_t(reach)}) key += ' ' + std::to_string(v);
    for (const Kind &k : kinds) key += ' ' + std::to_string(k.chroma * 100 + k.depth * 2 + k.bypass);
    auto [slot, fresh] = memo.try_emplace(key);
    if (fresh) slot->second = strongest(b, base, blocks, kinds, reach);
    const Strongest &s = slot->second;
    std::vector<Settings> found;
    if (s.rows.empty()) return found;
    if (s.sig[0] > 60)                          // good even if damage further on spoils this picture
        for (size_t i = 0; i < std::min<size_t>(4, s.rows.size()); ++i) leads.push_back({with(s.rows[i]), s.sig[0]});
    // a wrong width loses the thread at the start of the second row
    struct Part { size_t from, to; const std::vector<int> *ws; };
    const std::vector<Part> parts = widths == KNOWN ? std::vector<Part>{{0, 3, &common}} : widths == MORE ? std::vector<Part>{{3, 24, &common}} : widths == EVERY ? std::vector<Part>{{0, 3, &every}} : std::vector<Part>{{3, 10, &every}, {10, 24, &every}};
    for (const Part &q : parts) {
        const size_t to = std::min(q.to, s.rows.size()), W = q.ws->size();
        if (!found.empty() || to <= q.from) break;
        auto row = [&](size_t i) { Row r = s.rows[q.from + i / W]; r.width = (*q.ws)[i % W]; r.max_ctus = (((r.width - 1) >> r.log2_ctb) + 1) * 2 + 2; return r; };
        const size_t n = (to - q.from) * W;
        std::vector<Result> r = parse(b, n, row);
        // the signal must keep growing in the second row, so judge it per root of the symbols read
        std::set<size_t> strong;
        for (bool power : {false, true}) {
            auto top = best_first(n, [&](size_t i) { return r[i].status == VR_ILLEGAL || r[i].status == VR_OVERRUN ? -1e9 : power ? r[i].signal / std::sqrt(double(std::max(1, r[i].bins))) : double(r[i].signal); });
            strong.insert(top.begin(), top.begin() + ptrdiff_t(std::min<size_t>(40, n)));
        }
        std::vector<Settings> full;
        for (size_t i : strong) full.push_back(with(row(i))), full.back().max_ctus = 0;
        r = parse(b, full);                     // noise can last to the end too, but stays weak
        auto top = best_first(full.size(), [&](size_t i) { return r[i].signal; });
        if (top.size() > 12) top.resize(12);
        std::vector<Settings> fs;
        std::vector<std::pair<int, int>> ys;
        for (size_t i : top) {
            const Settings &f = full[i];
            if (p.size() < 2) { fs.push_back(f); ys.push_back(around(f, r[i].ctus)); continue; }
            for (Settings g : both(f, p)) for (int y : heights(g, p, h, o, f.qp - o.delta)) g.height = y, found.push_back(g);
        }
        if (!fs.empty()) found = fill_height(fs, ys, p, h);
    }
    if (!found.empty()) note("noise test: strongest settings stand at " + std::to_string(std::lround(s.sig[0])) + ", " + std::to_string(found.size()) + " read the whole picture");
    return found;
}

// Rows coded separately come with their sizes: the first one must end on a known byte, and there are as many as sizes.
std::vector<Settings> Search::by_rows(size_t which, const Layout &h, const Header &o, std::span<const Block> blocks, std::span<const Kind> kinds, std::vector<Lead> &leads)
{
    const Slices &p = pic(which);
    const Rbsp &b = p[0];
    if (p.size() > 1 || o.entries < 4) return {};
    const int n = int(o.entries) + 1;
    Row base = row_of(o, 1);
    base.width = 8192; base.height = TALL;
    {                                           // the sizes in the header count the removed bytes too
        auto removed = [&](uint32_t raw) { return uint32_t(std::lower_bound(b.cuts.begin(), b.cuts.end(), raw) - b.cuts.begin()); };
        uint32_t raw = o.start;
        while (raw - removed(raw) < o.start) ++raw;
        raw += o.row;
        base.row_end = int(raw - removed(raw));
    }
    auto row = [&](size_t i) {
        Row r = base;
        blocks[i % blocks.size()].on(r); i /= blocks.size();
        r.qp = int(i % 52);
        on(kinds[i / 52], r);
        return r;
    };
    const size_t all_rows = blocks.size() * 52 * kinds.size();
    std::vector<Result> r = parse(b, all_rows, row);
    std::vector<Settings> fit, some;
    for (size_t i = 0; i < all_rows; ++i) if (r[i].status == VR_END && r[i].ctus > 3) fit.push_back(with(row(i))), fit.back().width = r[i].ctus << fit.back().log2_ctb;
    // a last block that hangs over the edge is split differently, so there the width has to be known beforehand
    auto top = best_first(all_rows, [&](size_t i) { return r[i].status == VR_ILLEGAL ? -1e9 : double(r[i].signal); });
    if (top.size() > 600) top.resize(600);
    for (size_t i : top) for (int w : common) if (Settings f = with(row(i)); w & 63 && w & ((1 << f.log2_ctb) - 1)) f.width = w, some.push_back(f);
    r = parse(b, some);
    for (size_t i = 0; i < some.size(); ++i) if (r[i].status == VR_END && r[i].ctus == columns(some[i])) fit.push_back(some[i]);
    if (fit.empty()) return {};
    for (Settings &f : fit) f.row_end = 0, f.max_ctus = columns(f) * std::min(n - 1, 5) + 1;
    r = parse(b, fit);
    std::vector<Settings> good;
    for (size_t i = 0; i < fit.size(); ++i) if (r[i].status == VR_LIMIT) good.push_back(fit[i]), good.back().max_ctus = 0;
    if (good.empty()) return {};
    const size_t met = good.size();
    if (good.size() > 200) good.resize(200);
    std::vector<std::pair<int, int>> ys;
    for (const Settings &f : good) ys.push_back({((n - 1) << f.log2_ctb) + (1 << f.log2_min_cb), n << f.log2_ctb});
    const std::vector<Settings> found = fill_height(good, ys, p, h);
    note("rows of known size: " + std::to_string(met) + " settings meet the first row ends, " + std::to_string(found.size()) + " read the whole picture");
    if (found.empty()) for (size_t i = 0; i < std::min<size_t>(4, good.size()); ++i) leads.push_back({good[i], 1e4});
    return found;
}

// Settings seen at the start of a damaged picture, tried on other pictures.
std::vector<Solution> Search::follow(const std::vector<Lead> &leads, const Header &o, uint64_t until, bool known, bool any)
{
    std::vector<Block> ss;
    std::set<int> inits;
    for (const Lead &l : leads) {
        const Row &f = l.f;
        inits.insert(f.qp - o.delta);
        for (int amp : {1, 0}) for (int d = 0; d < 4; ++d) {
            const Block b{f.log2_ctb, f.log2_min_cb, f.log2_max_tb, f.log2_min_tb, f.cu_qp_delta, f.qp_delta_depth, f.depth_intra, f.sign_hiding, f.transform_skip, amp, d, {f.chroma_format, f.bit_depth, f.transquant_bypass}};
            if (std::none_of(ss.begin(), ss.end(), [&](const Block &x) { return !std::memcmp(&x, &b, sizeof b); })) ss.push_back(b);
        }
    }
    for (size_t n = 0; n < std::min<size_t>(3, lays.fits.size()); ++n) {
        const Fit &l = lays.fits[n];
        std::vector<int> few;
        for (const auto &[i, q] : l.os.v) if (q && q->type != 2 && (q->over || q->type == 1)) few.push_back(i);
        std::stable_sort(few.begin(), few.end(), [&](int a, int b) { return length(size_t(a)) < length(size_t(b)); });
        for (size_t k = few.size() / 8; k < std::min(few.size(), few.size() / 8 + 3); ++k) {
            const size_t i = size_t(few[k]);
            const Header &q = *l.os.at(few[k]);
            for (bool wide : {false, true}) {
                if (wide ? !any : !known) continue;
                if (spent > until) return {};
                std::vector<int> qps;
                for (int x : inits) if (x + q.delta >= 0 && x + q.delta <= 51) qps.push_back(x + q.delta);
                const auto blocks = std::span<const Block>(ss).first(wide ? std::min<size_t>(8, ss.size()) : ss.size());
                auto good = confirm(attempt(pic(i), l.h, q, row_of(q, l.h.wpp), qps, blocks, wide, true), l, q.delta);
                if (!good.empty()) return good;
            }
        }
    }
    return {};
}

std::vector<Solution> Search::solve()
{
    lays = layouts(all);
    if (lays.fits.empty()) return {};
    {
        const double top = lays.fits[0].score;
        std::string s;
        for (size_t i = 0; i < std::min<size_t>(4, lays.fits.size()); ++i) s += (i ? ", " : "") + std::to_string(std::lround(lays.fits[i].score));
        note(std::to_string(lays.fits.size()) + " header layouts legal over " + std::to_string(lays.count) + " pictures, best scores " + s);
        std::erase_if(lays.fits, [&](const Fit &l) { return l.score <= top - 60; });
    }
    // large pictures take longer to read, so they get more
    size_t longest = 0;
    for (size_t i = 0; i < lays.count; ++i) longest = std::max(longest, length(i));
    const uint64_t second = SECOND + SECOND * longest / 200000, budget = 200 * second;
    limit = budget + budget / 2;

    const bool keyframes = std::any_of(lays.fits.begin(), lays.fits.end(), [](const Fit &l) { return std::any_of(l.os.v.begin(), l.os.v.end(), [](const auto &o) { return o.second && o.second->type == 2; }); });
    if (!keyframes) if (auto good = small(24 * second); !good.empty()) return good;      // small slices say more then

    const std::vector<Block> wide = every_structure();
    const std::vector<std::vector<Kind>> kinds = {{{}}, {{1, 10, 0}, {1, 8, 1}}, {{2, 10, 0}, {3, 8, 0}, {2, 8, 0}, {3, 10, 0}, {0, 8, 0}}, {{}, {1, 10, 0}}};
    struct Step { bool wide; size_t kinds; int reach; size_t depth; Widths widths; };
    const std::vector<Step> steps = {
        {false, 0, 512, 1, KNOWN}, {false, 0, 2048, 1, KNOWN}, {false, 1, 512, 1, KNOWN}, {false, 2, 512, 1, KNOWN}, {false, 1, 2048, 1, KNOWN},
        {false, 0, 2048, 2, EVERY}, {false, 0, 512, 1, MORE}, {false, 1, 512, 1, MORE}, {false, 2, 512, 1, MORE}, {false, 0, 512, 2, EVERY}, {false, 1, 512, 1, EVERY}, {false, 2, 512, 1, EVERY},
        {false, 0, 256, 2, EVERY}, {false, 0, 512, 1, DEEP}, {true, 3, 512, 1, EVERY}, {false, 1, 512, 1, DEEP}};
    constexpr size_t EARLY = 5;
    struct Open { double strength; int pic; const Header *o; std::vector<Lead> leads; };
    std::vector<Open> open;
    bool through = false;                       // some keyframe was read to its end, so it is not damaged
    std::set<std::vector<int>> done;
    auto start_of = [&](std::vector<Solution> good, int i) { if (!good.empty()) note("solved from the undamaged start of picture " + std::to_string(i)); return good; };
    for (size_t n = 0; n < steps.size(); ++n) {
        const Step &st = steps[n];
        const std::vector<Block> &blocks = st.wide ? wide : normal;
        std::vector<Block> inter_blocks;
        if (n == 2 && !through) if (auto good = small(10 * second); !good.empty()) return good;
        if (n == EARLY || (n == 2 && !through)) {      // keyframes look damaged: a short turn for whatever does without whole ones
            const uint64_t until = n > 2 ? budget : spent + 16 * second;
            std::stable_sort(open.begin(), open.end(), [](const Open &a, const Open &b) { return a.strength > b.strength; });
            for (size_t k = 0; k < std::min<size_t>(5, open.size()); ++k)
                if (auto good = start_of(follow(open[k].leads, *open[k].o, until, true, false), open[k].pic); !good.empty()) return good;
        }
        for (const Fit &l : lays.fits) {
            std::vector<int> keys, inter;
            for (const auto &[i, o] : l.os.v) {
                if (o && o->type == 2) keys.push_back(i);
                if (o && o->type != 2 && (o->over || o->type == 1)) inter.push_back(i);
            }
            std::vector<int> &use = keys.empty() ? inter : keys;
            std::stable_sort(use.begin(), use.end(), [&](int a, int b) { return length(size_t(a)) > length(size_t(b)); });
            if (use.size() > st.depth) use.resize(st.depth);
            for (int i : use) {
                if (spent > budget) break;
                const Header &o = *l.os.at(i);
                if (!done.insert({i, int(o.start), o.delta, o.sao_luma, o.sao_chroma, l.h.wpp, st.wide, int(st.kinds), st.reach, st.widths, o.n0, o.n1}).second) continue;
                std::span<const Block> ss = blocks;
                if (o.type != 2) {
                    if (inter_blocks.empty()) for (const Block &b : blocks) for (int amp : {1, 0}) { inter_blocks.push_back(b); inter_blocks.back().amp = amp; inter_blocks.back().depth_inter = b.depth_intra; }
                    ss = inter_blocks;
                }
                std::vector<Lead> leads;
                std::vector<Settings> hits;
                const bool early = n < EARLY;
                if (l.h.wpp && early && st.reach == 512) hits = by_rows(size_t(i), l.h, o, ss, kinds[st.kinds], leads);
                if (hits.empty()) hits = by_signal(size_t(i), l.h, o, ss, kinds[st.kinds], st.reach, st.widths, leads);
                if (hits.empty()) {
                    if (leads.empty()) continue;
                    // noise stays below about 90, so this start is certainly right even if the rest is damaged
                    if (leads[0].strength > 200 && early) if (auto good = start_of(follow(leads, o, budget, true, true), i); !good.empty()) return good;
                    if (st.widths == EVERY) if (auto good = start_of(follow(leads, o, budget, false, true), i); !good.empty()) return good;
                    if (early) open.push_back({leads[0].strength, i, &o, leads});
                    continue;
                }
                through = true;
                // the same bits often read equally well with another bit depth, which only shows in other pictures
                std::vector<Settings> twin;
                for (size_t k = 0; k < std::min<size_t>(20, hits.size()); ++k) if (hits[k].bit_depth == 8 || hits[k].bit_depth == 10) twin.push_back(hits[k]), twin.back().bit_depth = 18 - twin.back().bit_depth;
                const std::vector<Result> r = parse(pic(size_t(i))[0], twin);
                for (size_t k = 0, known = hits.size(); k < twin.size(); ++k)
                    if (exact(r[k]) && std::none_of(hits.begin(), hits.begin() + ptrdiff_t(known), [&](const Settings &f) { return alike(f, twin[k]) && f.dependent == twin[k].dependent; })) hits.push_back(twin[k]);
                std::vector<Settings> more;
                if (o.type != 2) more = hits;
                else for (const Settings &f : hits) for (int amp : {1, 0}) for (int d = 0; d < 5; ++d) more.push_back(f), more.back().amp = amp, more.back().depth_inter = d;
                for (const Fit &x : lays.fits) {
                    const Header *q = x.os.at(i);
                    if (!q || q->delta != o.delta || !alike(row_of(*q, x.h.wpp), row_of(o, l.h.wpp))) continue;
                    auto good = confirm(more, x, o.delta);
                    if (!good.empty()) { note("solved on picture " + std::to_string(i)); return good; }
                }
            }
        }
    }
    return small(budget / 2);
}

// Blind solution from the smallest useful inter slices, confirmed on others and on keyframes.
std::vector<Solution> Search::small(uint64_t budget)
{
    const uint64_t t0 = spent;
    const size_t L = std::min<size_t>(8, lays.fits.size());
    std::vector<Block> full, same, usual;
    for (const Block &s : normal) for (int amp : {1, 0}) for (int d = 0; d < 4; ++d) {
        full.push_back(s); full.back().amp = amp; full.back().depth_inter = d;
        if (d != s.depth_intra) continue;
        same.push_back(full.back());
        const bool shape = std::any_of(SHAPES, SHAPES + 3, [&](const int *x) { return x[0] == s.ctb && x[1] == s.min_cb && x[2] == s.max_tb; });
        if (shape && !(!d && amp)) usual.push_back(full.back());
    }
    // likely settings for every layout first, then any width, then unusual QP bases
    struct Step { size_t pick; std::vector<int> inits; const std::vector<Block> *blocks; bool any_width; size_t lay; Kind kind; };
    std::vector<Step> plan, off;
    const Kind kinds[] = {{1, 10, 0}, {1, 8, 1}, {2, 10, 0}, {3, 8, 0}, {2, 8, 0}, {3, 10, 0}, {0, 8, 0}};
    auto each = [&](size_t most, auto f) { for (size_t l = 0; l < std::min(most, L); ++l) f(l); };
    each(3, [&](size_t l) { plan.push_back({0, {0}, &same, false, l, {}}); });
    for (size_t k = 0; k < 2; ++k) each(2, [&](size_t l) { plan.push_back({0, {0}, &usual, false, l, kinds[k]}); });
    for (size_t k = 0; k < 2; ++k) each(L, [&](size_t l) { plan.push_back({k, {0}, &same, false, l, {}}); });
    each(2, [&](size_t l) { plan.push_back({0, {0}, &usual, true, l, {}}); });
    for (size_t k = 2; k < std::size(kinds); ++k) each(2, [&](size_t l) { plan.push_back({0, {0}, &usual, false, l, kinds[k]}); });
    for (int x = 1; x < 10; ++x) each(3, [&](size_t l) { off.push_back({0, {x, -x}, &usual, false, l, {}}); });
    plan.insert(plan.begin() + ptrdiff_t(std::min(plan.size(), 2 * L + 7)), off.begin(), off.end());
    for (int x = 1; x < 27; ++x) each(L, [&](size_t l) { plan.push_back({0, {x, -x}, &same, false, l, {}}); });
    for (size_t k = 0; k < 2; ++k) each(2, [&](size_t l) { plan.push_back({k, {0}, &full, false, l, {}}); });
    std::set<std::string> done;
    for (const Step &st : plan) {
        if (spent - t0 > budget) { note("gave up: effort used up"); break; }
        const Fit &l = lays.fits[st.lay];
        std::vector<int> inter;
        for (const auto &[i, o] : l.os.v) if (o && o->type != 2) inter.push_back(i);
        if (inter.empty()) for (const auto &[i, o] : l.os.v) if (o) inter.push_back(i);
        auto rank = [&](int i) { const Header &o = *l.os.at(i); const size_t n = length(size_t(i)); return std::tuple(n < 200, !o.over && o.type == 0, n); };
        std::stable_sort(inter.begin(), inter.end(), [&](int a, int b) { return rank(a) < rank(b); });
        if (inter.size() <= st.pick) continue;
        const int test = inter[st.pick];
        const Header &o = *l.os.at(test);
        for (size_t k = 0; k < (o.over ? 1u : 4u); ++k) {
            Row base = row_of(o, l.h.wpp);
            if (!o.over) base.nref0 = DEFAULTS[k][0], base.nref1 = DEFAULTS[k][1];
            on(st.kind, base);
            std::string key(reinterpret_cast<const char *>(&base), sizeof base);
            for (int v : {test, o.delta, st.inits[0], int(st.blocks == &same) + 2 * int(st.blocks == &full), int(st.any_width)}) key += ' ' + std::to_string(v);
            if (!done.insert(key).second) continue;
            std::vector<int> qps;
            for (int i : st.inits) if (const int q = 26 + i + o.delta; q >= 0 && q <= 51) qps.push_back(q);
            const std::vector<Settings> hits = attempt(pic(size_t(test)), l.h, o, base, qps, *st.blocks, st.any_width);
            auto good = confirm(hits, l, o.delta);
            if (!good.empty()) { note("solved on slice " + std::to_string(test) + ", " + std::to_string(hits.size()) + " candidates"); return good; }
        }
    }
    return {};
}

// Keeps hypotheses that also end exactly on every other readable slice.
std::vector<Solution> Search::confirm(std::vector<Settings> hits, const Fit &l, int delta)
{
    if (hits.empty()) return {};
    if (hits.size() > 3000) hits.resize(3000);
    std::vector<int> use, keys, any;
    for (const auto &[i, o] : l.os.v) if (o) { any.push_back(i); (o->type != 2 ? use : keys).push_back(i); }
    if (use.empty()) use = any;
    auto shortest = [&](std::vector<int> &v, size_t n) { std::stable_sort(v.begin(), v.end(), [&](int a, int b) { return length(size_t(a)) < length(size_t(b)); }); if (v.size() > n) v.resize(n); };
    shortest(use, 24); shortest(keys, 3);
    struct Hit { int n; Settings f; int init; };
    std::vector<Hit> alive;
    for (const Settings &f : hits) alive.push_back({0, f, f.qp - delta});
    // Exactness of slice i for every hypothesis, for slices without reference counts under each of the usual ones.
    constexpr size_t V = std::size(DEFAULTS);
    auto score = [&](int i, const std::vector<Hit> &fs, size_t &variants, bool vary) {
        const Header &o = *l.os.at(i);
        variants = vary && !o.over ? V : 1;
        const size_t k = variants;
        const std::vector<Result> r = parse(pic(size_t(i))[0], fs.size() * k, [&](size_t j) {
            Row x = fs[j / k].f;
            slice(x, o, l.h.wpp);
            x.qp = fs[j / k].init + o.delta;
            if (k > 1) x.nref0 = DEFAULTS[j % k][0], x.nref1 = DEFAULTS[j % k][1];
            return x;
        });
        std::vector<char> ok(r.size());
        for (size_t j = 0; j < r.size(); ++j) ok[j] = exact(r[j]);
        return ok;
    };
    size_t k = 1;
    for (size_t u = 0; u < std::min<size_t>(6, use.size()); ++u) {
        const std::vector<char> ok = score(use[u], alive, k, true);
        int top = 0;
        for (size_t j = 0; j < alive.size(); ++j) alive[j].n += std::any_of(ok.begin() + ptrdiff_t(j * k), ok.begin() + ptrdiff_t((j + 1) * k), [](char c) { return c != 0; }), top = std::max(top, alive[j].n);
        std::erase_if(alive, [&](const Hit &x) { return x.n < top - 1; });
    }
    if (use.size() > 2 && alive[0].n < 2) return {};
    std::vector<Hit> fs, fit;
    for (size_t j = 0; j < std::min<size_t>(400, alive.size()); ++j) {
        std::vector<int> depths{alive[j].f.depth_inter};
        for (int d = 0; d < 4; ++d) if (d != depths[0]) depths.push_back(d);
        for (int d : depths) fs.push_back(alive[j]), fs.back().n = 0, fs.back().f.depth_intra = d;
    }
    int most = 0;
    for (int i : keys) { const std::vector<char> ok = score(i, fs, k, false); for (size_t j = 0; j < fs.size(); ++j) fs[j].n += ok[j]; }
    for (const Hit &x : fs) most = std::max(most, x.n);
    for (const Hit &x : fs) if (x.n == most) fit.push_back(x);
    std::vector<std::array<int, V>> count(fit.size());
    for (int i : use) {
        const std::vector<char> ok = score(i, fit, k, true);
        for (size_t j = 0; j < fit.size(); ++j) for (size_t v = 0; v < V; ++v) count[j][v] += ok[j * k + (k > 1 ? v : 0)];
    }
    int top = 0;
    for (const auto &c : count) top = std::max(top, *std::max_element(c.begin(), c.end()));
    if (top + 3 * most < 2) return {};
    std::vector<Solution> out;
    for (size_t v = 0; v < V; ++v) for (size_t j = 0; j < fit.size(); ++j) {
        if (count[j][v] != top) continue;
        Solution s{fit[j].f, l.h, std::to_string(top) + "/" + std::to_string(use.size()), std::to_string(most) + "/" + std::to_string(keys.size())};
        s.f.init_qp = fit[j].init; s.f.n0 = DEFAULTS[v][0]; s.f.n1 = DEFAULTS[v][1];
        out.push_back(std::move(s));
    }
    return out;
}

}

std::vector<Solution> solve(const Runner &run, std::span<const Slices> pics)
{
    return pics.empty() ? std::vector<Solution>() : Search(run, pics.first(std::min(LOOK, pics.size()))).solve();
}

Reading read(const Rbsp &b, const Config &c)
{
    if (b.b.size() < 3) return {};
    Layout h = c.h;
    if (!b.starts()) h.addr = address_bits(c.f);
    std::vector<Header> ways;
    auto add = [&](std::optional<Header> o) { if (o) ways.push_back(*o); };
    const auto o = header(b, h);
    if (o && o->unsure) for (int n = 0; n < 17; ++n) add(header(b, h, 0, n));
    else if (h.lists_mod && h.nsets && c.ready.empty()) add(header(b, h, 2)), add(header(b, h, 1));
    else add(o);
    if (ways.empty()) return {};
    std::vector<Row> rows;
    for (const Header &w : ways) {
        Settings r = c.f;
        slice(r, w, c.h.wpp);
        r.qp = c.f.init_qp + w.delta; r.first_ctu = w.addr;
        if (w.type != 2 && !w.over) r.nref0 = c.f.n0, r.nref1 = c.f.n1;
        rows.push_back(r);
    }
    std::vector<Result> r(rows.size());
    vr_hevc_parse(b.b.data(), int32_t(b.b.size()), rows.data(), int32_t(rows.size()), r.data(), 1);
    auto share = [&](size_t i) { return exact(r[i]) ? 1.f : std::min(.99f, float(r[i].bits - rows[i].start * 8) / float(std::max(1, r[i].total_bits - rows[i].start * 8))); };
    size_t best = 0;
    for (size_t i = 1; i < r.size(); ++i) if (share(i) > share(best)) best = i;
    return {ways[best], share(best)};
}

Refined refine(const Runner &run, std::span<const Solution> sols, std::span<const Slices> many, std::span<const Rbsp> look)
{
    Settings f = sols[0].f;
    Layout h = sols[0].h;
    h.dependent = std::max(0, f.dependent);
    int tall = 0;
    if (!many.empty()) {                        // a picture that lost its last slice looks complete but too low
        std::map<int, int> votes;
        Search s(run, {});
        for (const Slices &p : many) if (const auto o = header(p[0], h); o && !o->unsure) for (int y : s.heights(f, p, h, *o, f.init_qp)) ++votes[y];
        int most = 0;
        for (const auto &v : votes) most = std::max(most, v.second);
        for (const auto &[y, n] : votes) if (n * 4 >= most && n >= std::min(2, most)) tall = y;
        if (tall) f.height = tall;
    }
    std::vector<Config> best;
    std::set<std::vector<int>> seen;
    for (size_t i = 0; i < std::min<size_t>(40, sols.size()); ++i) {
        Settings g = sols[i].f;
        if (tall) g.height = tall;
        if (!seen.insert({g.depth_intra, g.depth_inter, g.amp, g.transform_skip, g.sign_hiding, g.qp_delta_depth, g.cu_qp_delta, g.n0, g.n1, g.width, g.height}).second) continue;
        const int bypass = g.transquant_bypass;
        for (int depth : {8, 10}) for (int by = 0; by <= bypass; ++by) { g.bit_depth = depth; g.transquant_bypass = by; best.push_back(Config(g, h)); }
    }
    auto exact_of = [&](const std::vector<Config> &cs, const std::vector<const Rbsp *> &us) {
        std::vector<char> ok(cs.size() * us.size());
        run.each(ok.size(), [&](size_t i) { ok[i] = read(*us[i % us.size()], cs[i / us.size()]).share == 1; });
        std::vector<int> n(cs.size());
        for (size_t i = 0; i < ok.size(); ++i) n[i / us.size()] += ok[i];
        return n;
    };
    std::vector<const Rbsp *> every, part[2];
    for (const Rbsp &b : look) every.push_back(&b);
    for (size_t from : {0, 1, 2, 3}) for (size_t i = from; i < look.size(); i += 4) part[from > 0].push_back(&look[i]);
    std::vector<int> n(best.size());
    for (const auto &us : part) {               // a quarter of the slices already rules most out
        const std::vector<int> more = exact_of(best, us);
        int top = 0;
        for (size_t i = 0; i < n.size(); ++i) n[i] += more[i], top = std::max(top, n[i]);
        size_t k = 0;
        for (size_t i = 0; i < best.size(); ++i) if (n[i] >= top - 1) best[k] = best[i], n[k++] = n[i];
        best.resize(k); n.resize(k);
    }
    auto rank = [&](size_t i) { return std::tuple(n[i], best[i].bit_depth == f.bit_depth, -best[i].f.transquant_bypass); };
    size_t first = 0;
    for (size_t i = 1; i < best.size(); ++i) if (rank(i) > rank(first)) first = i;
    Config c = best[first];
    int right = n[first];
    auto with_layout = [&](Layout l) { Config x = c; x.h = l; return x; };
    // "deblocking overridden and off" in every slice reads the same as "colour offsets, both zero", which encoders do write
    if (h.deblock_override && !h.chroma_off) {
        Layout l = h;
        l.deblock_override = 0; l.chroma_off = 1;
        const Config other = with_layout(l);
        if (const int m = exact_of({other}, every)[0]; m >= right) right = m, c = other;
    }
    // a header switch the first pictures did not reveal shows up as slices that do not end properly
    static int Layout::*const SWITCHES[] = {&Layout::wp, &Layout::wb, &Layout::cabac_init, &Layout::tmvp, &Layout::lt, &Layout::lists_mod, &Layout::deblock_override, &Layout::chroma_off, &Layout::lf, &Layout::output};
    for (int round = 0; round < 3 && right < int(look.size()); ++round) {
        std::vector<Config> flips;
        for (auto s : SWITCHES) { Layout l = c.h; l.*s = 1 - l.*s; flips.push_back(with_layout(l)); }
        const std::vector<int> m = exact_of(flips, every);
        const size_t k = size_t(std::max_element(m.begin(), m.end()) - m.begin());
        if (m[k] <= right) break;
        right = m[k]; c = flips[k];
    }
    for (size_t i = 0; i < best.size(); ++i) c.depth_open = c.depth_open || (n[i] == right && best[i].bit_depth != c.bit_depth);
    const std::vector<Size> known = crops();
    const Size size{c.width, c.height};
    if (std::find(known.begin(), known.end(), size) == known.end())
        for (const Size &k : known) if (coded(k, 8) == size || coded(k, 16) == size || coded(k, 32) == size) { c.crop_right = size.w - k.w; c.crop_bottom = size.h - k.h; break; }
    return {c, std::to_string(right) + "/" + std::to_string(look.size())};
}

}
