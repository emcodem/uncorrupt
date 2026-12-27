#include "hevc.h"
#include "play.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <map>
#include <numeric>
#include <set>

namespace uncorrupt {
namespace {

using media::Image;

struct Field { const char *name; int hevc::Config::*field; int from, to; };
const Field FIELDS[] = {
    {"width", &hevc::Config::width, 8, 16384}, {"height", &hevc::Config::height, 8, 16384}, {"bit_depth", &hevc::Config::bit_depth, 8, 12}, {"max_refs", &hevc::Config::max_refs, 0, 15},
    {"crop_right", &hevc::Config::crop_right, 0, 64}, {"crop_bottom", &hevc::Config::crop_bottom, 0, 64}, {"full_range", &hevc::Config::full_range, 0, 1}, {"chroma_qp", &hevc::Config::chroma_qp, -12, 12},
    {"chroma_cr", &hevc::Config::chroma_cr, -12, 12}, {"hdr", &hevc::Config::hdr, 0, 1}, {"scaling", &hevc::Config::scaling, 0, 1}, {"deblock_off", &hevc::Config::deblock_off, 0, 1},
    {"reorder", &hevc::Config::reorder, 0, 15}, {"strong_intra", &hevc::Config::strong_intra, 0, 1}, {"merge_level", &hevc::Config::merge_level, 2, 6}, {"sublayers", &hevc::Config::sublayers, 1, 7}, {"pps_id", &hevc::Config::pps_id, 0, 63}};

std::vector<std::pair<std::string, std::vector<int64_t>>> fields(const hevc::Config &c)
{
    std::vector<std::pair<std::string, std::vector<int64_t>>> v;
    for (const Field &f : FIELDS) v.push_back({f.name, {c.*f.field}});
    const hevc::Settings &f = c.f;
    const hevc::Layout &h = c.h;
    const std::pair<const char *, int> more[] = {
        {"log2_ctb", f.log2_ctb}, {"log2_min_cb", f.log2_min_cb}, {"log2_min_tb", f.log2_min_tb}, {"log2_max_tb", f.log2_max_tb}, {"depth_intra", f.depth_intra}, {"depth_inter", f.depth_inter},
        {"chroma_format", f.chroma_format}, {"amp", f.amp}, {"sign_hiding", f.sign_hiding}, {"transform_skip", f.transform_skip}, {"cu_qp_delta", f.cu_qp_delta}, {"qp_delta_depth", f.qp_delta_depth},
        {"transquant_bypass", f.transquant_bypass}, {"init_qp", f.init_qp}, {"n0", f.n0}, {"n1", f.n1}, {"dependent", h.dependent}, {"extra", h.extra}, {"output", h.output}, {"poc", h.poc},
        {"nsets", h.nsets}, {"rps_bits", h.rps_bits}, {"lt", h.lt}, {"tmvp", h.tmvp}, {"sao", h.sao}, {"lists_mod", h.lists_mod}, {"cabac_init", h.cabac_init}, {"wp", h.wp}, {"wb", h.wb},
        {"chroma_off", h.chroma_off}, {"override", h.deblock_override}, {"lf", h.lf}, {"wpp", h.wpp}};
    for (const auto &[name, value] : more) v.push_back({name, {value}});
    return v;
}

// The last pictures that come out, and how many there were.
struct Last {
    std::deque<Image> images;
    size_t count = 0;
    void add(const Image &im, size_t keep) { images.push_back(im); ++count; if (images.size() > keep) images.pop_front(); }
};

Last last(const hevc::Config &c, std::span<const media::Picture> pics, size_t keep)
{
    Last l;
    media::play("hevc", c.headers(), pics, [&](const Image &im) { l.add(im, keep); });
    return l;
}

// Brightness of one row, whatever the sample size.
struct Luma {
    const Image &im;
    const bool deep = im.bits() > 8;
    int at(const uint8_t *row, int x) const { return deep ? row[2 * x] | row[2 * x + 1] << 8 : row[x]; }
    const uint8_t *row(int y) const { return im.data(0) + im.stride(0) * y; }
    double scale() const { return 1 << (im.bits() - 8); }
};

// Mean difference in brightness to the most similar of the others.
double difference(const Image &to, const std::vector<const Image *> &others)
{
    const Luma a{to};
    uint64_t sum = 0;
    for (int y = 0; y < to.height(); ++y) {
        const uint8_t *r = a.row(y), *s[2] = {};
        for (size_t k = 0; k < others.size(); ++k) s[k] = Luma{*others[k]}.row(y);
        for (int x = 0; x < to.width(); ++x) {
            int d = std::abs(a.at(r, x) - a.at(s[0], x));
            if (others.size() > 1) d = std::min(d, std::abs(a.at(r, x) - a.at(s[1], x)));
            sum += uint64_t(d);
        }
    }
    return double(sum) / a.scale() / (double(to.width()) * to.height());
}

double roughness(const Image &im)
{
    const Luma l{im};
    uint64_t sum = 0;
    for (int y = 1; y + 1 < im.height(); ++y) {
        const uint8_t *up = l.row(y - 1), *r = l.row(y), *down = l.row(y + 1);
        for (int x = 1; x + 1 < im.width(); ++x) sum += uint64_t(std::abs(4 * l.at(r, x) - l.at(up, x) - l.at(down, x) - l.at(r, x - 1) - l.at(r, x + 1)));
    }
    return double(sum) / l.scale() / (double(im.width() - 2) * (im.height() - 2));
}

int reach(const std::vector<int> &a, const std::vector<int> &b) { return std::accumulate(a.begin(), a.end(), std::accumulate(b.begin(), b.end(), 0)); }

// All ways to take n of v, in order.
void choose(const std::vector<int> &v, size_t n, size_t from, std::vector<int> &now, std::vector<std::vector<int>> &out)
{
    if (now.size() == n) { out.push_back(now); return; }
    for (size_t i = from; i + (n - now.size()) <= v.size(); ++i) { now.push_back(v[i]); choose(v, n, i + 1, now, out); now.pop_back(); }
}
std::vector<std::vector<int>> choose(const std::vector<int> &v, int n)
{
    std::vector<std::vector<int>> out;
    std::vector<int> now;
    choose(v, std::min(v.size(), size_t(std::max(0, n))), 0, now, out);
    return out;
}

}

// ---- reading slices ----

std::vector<uint8_t> HevcVideo::bytes(const Unit &u) { return read(w.src, u.data(), u.data() + u.size); }

void HevcVideo::index()
{
    slices.clear();
    for (const Unit &u : units) {
        uint8_t b[16] = {};
        const size_t n = w.src.read(u.data(), b, size_t(std::min<uint64_t>(u.size, sizeof b)));
        if (n < 3 || !HEVC.vcl(b[0])) continue;
        const auto s = HEVC.sig({b, n});
        if (s) slices.push_back({u, uint8_t(b[0] >> 1), uint8_t(b[1] & 7), uint8_t(s->pps), s->starts, {}});
    }
}

std::vector<HevcVideo::Shot> HevcVideo::shots() const
{
    std::vector<Shot> v;
    for (size_t i = 0; i < slices.size(); ++i) {
        if (slices[i].starts) v.push_back({i, 0, {}});
        if (!v.empty()) ++v.back().count;       // what precedes the first whole picture is of no use
    }
    return v;
}

std::vector<hevc::Slices> HevcVideo::plain(std::span<const Shot> shots)
{
    std::vector<hevc::Slices> out;
    for (const Shot &s : shots) {
        out.emplace_back();
        for (size_t i = s.first; i < s.first + s.count; ++i) out.back().push_back(hevc::Rbsp(bytes(slices[i].unit)));
    }
    return out;
}

void HevcVideo::add(Reel &r, const Shot &s, const std::optional<hevc::Lists> &lists)
{
    r.pics.emplace_back();
    for (size_t i = s.first; i < s.first + s.count; ++i) {
        std::vector<uint8_t> b = bytes(slices[i].unit);
        if (lists && slices[i].as.head) b = hevc::insert(hevc::Rbsp(b), *slices[i].as.head, *lists);
        r.store.push_back(std::move(b));
        r.pics.back().push_back(r.store.back());
    }
}

HevcVideo::Reel HevcVideo::load(std::span<const Shot> shots)
{
    Reel r;
    for (const Shot &s : shots) add(r, s, s.lists);
    return r;
}

void HevcVideo::read_all()
{
    w.stage("picture");
    for (size_t i = 0; i < slices.size();) {
        std::vector<hevc::Rbsp> b;
        const size_t from = i;
        for (uint64_t sum = 0; i < slices.size() && i < from + 256 && sum < 32 << 20; ++i) b.push_back(hevc::Rbsp(bytes(slices[i].unit))), sum += slices[i].unit.size;
        w.each(b.size(), [&](size_t k) {
            Slice &s = slices[from + k];
            const auto c = by_pps.find(s.pps);
            s.as = hevc::read(b[k], c == by_pps.end() ? look : c->second);
            if (look.tiles) s.as.share = 1;     // which only the decoder can read
        });
        w.progress("picture", i, slices.size());
    }
}

unsigned HevcVideo::crowd() const               // keeps all decoders together near 1 GB
{
    const uint64_t frame = uint64_t(look.width) * uint64_t(look.height) * (look.bit_depth > 8 ? 2 : 1) * (look.f.chroma_format > 1 ? 6 : 3) / 2;
    return std::max(1u, unsigned((uint64_t(1) << 30) / std::max<uint64_t>(1, frame * 8)));
}

std::vector<uint64_t> HevcVideo::starts() const { return begins; }

// ---- the search ----

// Second look at the space between, now that the settings are known.
void HevcVideo::more(bool prefixed)
{
    if (!prefixed || look.tiles) return;
    std::vector<Unit> all = fill(w.src, units, HEVC, [&](const Unit &u) { w.check(); return hevc::read(hevc::Rbsp(bytes(u)), look).share == 1; });
    if (all.size() > units.size()) units = std::move(all), index();
}

// Reads all slices, drops those that are not from this stream, and makes pictures of the others.
bool HevcVideo::gather()
{
    read_all();
    std::set<uint64_t> foreign;
    for (const Slice &s : slices) if (s.as.share <= .1f) foreign.insert(s.unit.pos);
    std::erase_if(units, [&](const Unit &u) { return foreign.count(u.pos) != 0; });
    std::erase_if(slices, [](const Slice &s) { return s.as.share <= .1f; });
    pics = shots();
    begins.clear(); hurt = first = 0;
    for (const Shot &s : pics) begins.push_back(slices[s.first].unit.pos), hurt += std::any_of(slices.begin() + ptrdiff_t(s.first), slices.begin() + ptrdiff_t(s.first + s.count), [](const Slice &x) { return x.as.share < 1; });
    every = pics.size();
    if (pics.empty()) return false;
    while (first < every && !hevc::irap(kind(pics[first]))) ++first;
    if (first == every) first = 0;
    pics.erase(pics.begin(), pics.begin() + ptrdiff_t(first));
    size_t gone = 1;                            // these refer to pictures before the first keyframe
    while (gone < pics.size() && (kind(pics[gone]) == 8 || kind(pics[gone]) == 9)) ++gone;
    pics.erase(pics.begin() + 1, pics.begin() + ptrdiff_t(gone));
    first += gone - 1;
    return true;
}

bool HevcVideo::accept(const Given &g, bool prefixed)
{
    by_pps = hevc_configs(g.units);
    std::map<uint32_t, size_t> ids;
    for (const Slice &s : slices) ++ids[s.pps];
    const uint32_t id = std::max_element(ids.begin(), ids.end(), [](const auto &a, const auto &b) { return a.second < b.second; })->first;
    const auto c = by_pps.find(id);
    if (c == by_pps.end()) return false;
    look = c->second;
    if (look.tiles) {
        std::vector<Shot> some = shots();
        size_t k = 0;
        while (k < some.size() && !hevc::irap(kind(some[k]))) ++k;
        if (k == some.size()) return false;
        const Reel r = load(std::span(some).subspan(k, std::min<size_t>(5, some.size() - k)));
        int shown = 0;
        if (media::play("hevc", look.ready, r.pics, [&](const Image &) { ++shown; }) || !shown) return false;
    } else {
        std::vector<size_t> some;
        for (size_t i = 0, step = std::max<size_t>(1, slices.size() / 24); i < slices.size() && some.size() < 24; i += step) some.push_back(i);
        std::vector<hevc::Rbsp> b;
        for (size_t i : some) b.push_back(hevc::Rbsp(bytes(slices[i].unit)));
        std::vector<char> fits(some.size());
        w.each(some.size(), [&](size_t i) { const auto x = by_pps.find(slices[some[i]].pps); fits[i] = x != by_pps.end() && hevc::read(b[i], x->second).share == 1; });
        if (size_t(std::count(fits.begin(), fits.end(), 1)) * 2 < fits.size()) return false;
    }
    more(prefixed);
    if (!gather()) return false;
    w.stage("picture");
    std::vector<Reel> rs;
    for (const auto &r : runs()) rs.push_back(load(r));
    if (!rs.empty() && !looks_right(w, g.units, true, false, rs.size(), crowd(), [&](const std::vector<Nal> &units, size_t k) {
        hevc::Config x = look;
        x.ready = hevc_configs(units)[id].ready;
        const Last l = last(x, rs[k].pics, 3);
        if (l.count < 3) return std::array<double, 2>{9, 9};
        return std::array<double, 2>{jump(l.images[2], l.images[1], l.images[0], 0, 1), l.images[2].planes() > 1 ? jump(l.images[2], l.images[1], l.images[0], 1, 3) : 0};
    })) return false;
    const Reel r = load(std::span(pics).first(std::min<size_t>(3, pics.size())));
    const media::Stored s = media::stored("hevc", look.ready, r.pics);
    look.full_range = s.full_range; stored_fps = s.fps;
    accepted = Accepted{{}, g.from, !rs.empty()};
    return true;
}

bool HevcVideo::search(std::vector<Unit> found, bool prefixed, const std::vector<Given> &given, const Talk &talk, std::string &why)
{
    units = std::move(found);
    w.stage("headers");
    index();
    uint64_t sum = 0;
    for (const Unit &u : units) sum += u.end - u.pos;
    const double cover = double(sum) / double(std::max<uint64_t>(1, w.src.size()));
    if (slices.size() < 3 || cover <= .05) return false;
    const char *container = prefixed ? "length-prefixed" : "start codes";
    const std::string looks = text("%zu pieces that look like HEVC video, %.0f%% of the file.", units.size(), cover * 100);
    talk.tell("container", container, Sure::likely, looks);
    // rare units may have been skipped, so look for anything that could be a keyframe before giving up
    if (std::none_of(slices.begin(), slices.end(), [](const Slice &s) { return hevc::irap(s.kind); })) {
        bool any = false;
        if (prefixed) fill(w.src, units, HEVC, [&](const Unit &u) { uint8_t b[3]; any = any || (u.size > 1500 && w.src.read(u.data(), b, 3) == 3 && HEVC.key(b[0]) && b[2] >> 7); return false; });
        if (!any) { why = "HEVC pictures found, but no keyframe survived: the others only describe changes and cannot be shown"; return false; }
    }

    for (const Given &g : given) {
        const std::vector<Unit> before = units;
        if (accept(g, prefixed)) {
            if (hurt * 2 < every) talk.tell("container", container, Sure::yes, looks);
            return true;
        }
        units = before; look = {}; by_pps.clear();
        index();
    }

    w.stage("size");
    std::vector<hevc::Solution> sols;
    hevc::Runner run;
    run.each = [&](size_t n, const std::function<void(size_t)> &f) { w.check(); w.each(n, f); };
    int shown = -1;
    run.progress = [&](double share) { if (const int k = int(share * 1000); k != shown) shown = k, w.progress("size", uint64_t(k), 1000); };
    run.note = w.cb.note;
    std::vector<Shot> all = shots();
    {
        size_t n = 0;                           // limited in memory too, for the largest pictures
        for (uint64_t bytes = 0; n < std::min(all.size(), hevc::LOOK) && bytes < 256 << 20; ++n) for (size_t i = 0; i < all[n].count; ++i) bytes += slices[all[n].first + i].unit.size;
        const std::vector<hevc::Slices> start = plain(std::span(all).first(n));
        sols = hevc::solve(run, start);
    }
    if (sols.empty()) { why = "HEVC slices found, but no settings read them to the end"; return false; }
    {
        std::vector<Shot> many;
        std::vector<size_t> keys, rest;
        for (const Shot &s : all) if (s.count > 1 && many.size() < 16) many.push_back(s);
        for (size_t i = 0; i < slices.size(); ++i) if (slices[i].starts) (hevc::irap(slices[i].kind) ? keys : rest).push_back(i);
        std::stable_sort(rest.begin(), rest.end(), [&](size_t a, size_t b) { return slices[a].unit.size > slices[b].unit.size; });
        if (keys.size() > 6) keys.resize(6);
        keys.insert(keys.end(), rest.begin(), rest.begin() + ptrdiff_t(std::min<size_t>(18, rest.size())));
        std::vector<hevc::Rbsp> look_at;
        for (size_t i : keys) look_at.push_back(hevc::Rbsp(bytes(slices[i].unit)));
        const hevc::Refined r = hevc::refine(run, sols, plain(many), look_at);
        look = r.cfg;
        // whole blocks, or no decoder takes it; the slices read the same
        for (int *v : {&look.width, &look.f.width, &look.height, &look.f.height}) *v = (*v + (1 << look.f.log2_min_cb) - 1) >> look.f.log2_min_cb << look.f.log2_min_cb;
        ev.inter = sols[0].inter; ev.keys = sols[0].keys; ev.exact = r.exact;
    }
    std::map<int, size_t> ids;                  // the most frequent one: the first unit may be there by chance
    for (const Slice &s : slices) ++ids[s.pps], look.sublayers = std::max<int>(look.sublayers, s.layer);
    look.pps_id = std::max_element(ids.begin(), ids.end(), [](const auto &a, const auto &b) { return a.second < b.second; })->first;

    more(prefixed);
    if (!gather()) { why = "HEVC slices found, but no settings read them to the end"; return false; }
    explicit_lists();
    settle();
    if (hurt * 2 < every) talk.tell("container", container, Sure::yes, looks);
    return true;
}

// ---- reference lists that were stored in the lost SPS ----

// Which pictures existed is known. Which of them a list names is guessed from the nearest ones and, where that leaves a
// choice, by looking at the result.
void HevcVideo::explicit_lists()
{
    using Key = std::pair<bool, int>;           // number of a list, or of the picture it belongs to
    struct Step { bool any = false; Key key; std::vector<Way> ways; std::vector<int> before, after; };
    auto head = [&](const Shot &s) -> const std::optional<hevc::Header> & { return slices[s.first].as.head; };
    if (std::none_of(pics.begin(), pics.end(), [&](const Shot &s) { const auto &o = head(s); return o && (o->set >= 0 || o->predicted >= 0); })) return;
    const int m = 1 << look.h.poc;
    hevc::Config plain = look;                        // for slices that bring their own lists
    plain.h.nsets = plain.h.rps_bits = 0;

    // first pass, headers only: what every list could mean at each place it is used
    std::vector<Step> plan(pics.size());
    std::map<Key, std::vector<std::pair<Way, int>>> near;
    std::vector<int> dpb;
    int prev = 0;
    for (size_t i = 0; i < pics.size(); ++i) {
        const int t = kind(pics[i]);
        if (hevc::idr(t)) { dpb = {0}; prev = 0; continue; }
        const auto &o = head(pics[i]);
        const int poc = prev + (((o && o->poc >= 0 ? o->poc : prev + 1) - prev + m / 2) % m + m) % m - m / 2;
        if (o && o->listed) {                   // says itself what is kept
            std::erase_if(dpb, [&](int x) { return std::none_of(o->refs.begin(), o->refs.begin() + o->nrefs, [&](const auto &r) { return poc + r.distance == x; }); });
        } else if (o && o->poc >= 0) {
            Step &s = plan[i];
            for (int x : dpb) if (x < poc) s.before.push_back(poc - x); else if (x > poc) s.after.push_back(x - poc);
            std::sort(s.before.begin(), s.before.end()); std::sort(s.after.begin(), s.after.end());
            const int n0 = o->over ? o->n0 : look.f.n0, n1 = o->type ? 0 : o->over ? o->n1 : look.f.n1;
            const bool one = o->curr == 1;
            for (const auto &x : choose(s.before, std::max(n0, s.after.empty() ? n1 : 0))) for (const auto &y : choose(s.after, std::max(n1, s.before.empty() ? n0 : 0))) {
                Way v{x, y};
                if (one && y.empty() && !x.empty()) v.first.resize(1);
                else if (one && x.empty() && !y.empty()) v.second.resize(1);
                if (std::find(s.ways.begin(), s.ways.end(), v) == s.ways.end()) s.ways.push_back(std::move(v));
            }
            std::stable_sort(s.ways.begin(), s.ways.end(), [](const Way &a, const Way &b) { return reach(a.first, a.second) < reach(b.first, b.second); });
            s.any = true;
            s.key = o->set >= 0 ? Key{false, o->set} : Key{true, int(i)};
            auto &c = near[s.key];
            const auto k = std::find_if(c.begin(), c.end(), [&](const auto &x) { return x.first == s.ways[0]; });
            if (k == c.end()) c.push_back({s.ways[0], 1}); else ++k->second;
        }
        if (t % 2 || hevc::irap(t)) { dpb.push_back(poc); if (dpb.size() > 8) dpb.erase(dpb.begin()); }
        if (slices[pics[i].first].layer == 1 && !hevc::leading(t) && (t >= 16 || t % 2)) prev = poc;
    }
    // where pictures were lost a list seems to mean something else, so its usual meaning counts
    std::map<Key, Way> usual, chosen;
    for (const auto &[k, c] : near) usual[k] = std::max_element(c.begin(), c.end(), [](const auto &a, const auto &b) { return std::pair(a.second, -reach(a.first.first, a.first.second)) < std::pair(b.second, -reach(b.first.first, b.first.second)); })->first;

    auto lists = [&](size_t i, const std::map<Key, Way> &chosen) -> std::optional<hevc::Lists> {
        const Step &s = plan[i];
        const auto &o = head(pics[i]);
        hevc::Lists l;
        if (s.any) {
            const auto k = chosen.find(s.key);
            const Way &v = k == chosen.end() ? usual[s.key] : k->second;
            auto merged = [](const std::vector<int> &have, const std::vector<int> &use) {
                std::set<int> all(have.begin(), have.end());
                all.insert(use.begin(), use.end());
                std::vector<hevc::Header::Ref> r;
                for (int d : all) if (r.size() < 8 && d < 1 << 15) r.push_back({int16_t(d), std::find(use.begin(), use.end(), d) != use.end()});      // no list can name one further away
                return r;
            };
            l.neg = merged(s.before, v.first); l.pos = merged(s.after, v.second);
            return l;
        }
        if (!o || !o->listed) return {};
        for (size_t k = 0; k < o->nrefs; ++k) (o->refs[k].distance < 0 ? l.neg : l.pos).push_back({int16_t(std::abs(o->refs[k].distance)), o->refs[k].used});      // drops a flag tied to the lost lists
        return l;
    };
    const std::vector<uint8_t> headers = plain.headers();
    std::map<Key, std::vector<std::pair<double, Way>>> seen;      // best first
    size_t start = 0;
    for (size_t i = 0; i < pics.size(); ++i) {
        if (hevc::idr(kind(pics[i]))) start = i;
        const Step &s = plan[i];
        if (s.any && !chosen.count(s.key) && s.ways[0] == usual[s.key]) {
            chosen[s.key] = usual[s.key];
            if (s.ways.size() > 1) {
                Reel past;
                for (size_t k = std::max(start, i > 40 ? i - 40 : 0); k < i; ++k) add(past, pics[k], pics[k].lists);
                const size_t n = past.pics.size(), W = std::min<size_t>(24, s.ways.size());
                std::vector<std::vector<media::Picture>> tries(W, past.pics);
                for (size_t k = 0; k < W; ++k) {
                    auto c = chosen;
                    c[s.key] = s.ways[k];
                    add(past, pics[i], lists(i, c));
                    tries[k].push_back(past.pics.back());
                }
                std::vector<double> score(W, 1e3);
                w.each(W, [&](size_t k) {       // how far the picture is from those shown right before and after it
                    std::optional<Image> before, it, after;
                    media::play("hevc", headers, tries[k], [&](const Image &im) {
                        if (im.number() == int64_t(n)) it = im;
                        else if (!it) before = im;
                        else if (!after) after = im;
                    });
                    std::vector<const Image *> others;
                    if (before && it && alike(*before, *it)) others.push_back(&*before);
                    if (after && alike(*after, *it)) others.push_back(&*after);
                    if (!others.empty()) score[k] = difference(*it, others);
                }, crowd());
                auto &r = seen[s.key];
                for (size_t k = 0; k < W; ++k) r.push_back({score[k], s.ways[k]});
                std::stable_sort(r.begin(), r.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
                if (r[0].first < 1e3) chosen[s.key] = r[0].second;
            }
        }
        pics[i].lists = lists(i, chosen);
        if (i % 64 == 0) w.check(), w.progress("picture", i, pics.size());
    }

    // One picture proves little, but wrong references spread until the next keyframe. So wherever the look of a picture
    // disagrees with the encoders' habit of using the nearest ones, whole groups of pictures decide.
    std::vector<Key> open;
    for (const auto &[k, v] : chosen) if (v != usual[k]) open.push_back(k);
    if (!open.empty()) {
        struct Group { size_t from, to, open; };
        std::vector<Group> groups;
        std::vector<size_t> keys;
        for (size_t i = 0; i < pics.size(); ++i) if (hevc::irap(kind(pics[i]))) keys.push_back(i);
        keys.push_back(pics.size());
        for (size_t k = 0; k + 1 < keys.size(); ++k) {
            const size_t a = keys[k], b = keys[k + 1];
            if (b - a < 2) continue;
            Group g{a, std::min({b + 1, a + 61, pics.size()}), 0};
            std::set<Key> in;
            for (size_t i = g.from; i < g.to; ++i) if (plan[i].any && std::find(open.begin(), open.end(), plan[i].key) != open.end()) in.insert(plan[i].key);
            g.open = in.size();
            groups.push_back(g);
        }
        std::stable_sort(groups.begin(), groups.end(), [](const Group &a, const Group &b) { return a.open > b.open; });
        if (groups.size() > 2) groups.resize(2);
        const size_t G = groups.size();
        auto harm = [&](const std::vector<std::map<Key, Way>> &cs) {
            std::vector<std::vector<double>> r(cs.size() * G);      // empty: nothing to compare
            // a few at a time, because every choice needs its own copy of the pictures
            const size_t most = std::min<size_t>(crowd(), w.threads);
            for (size_t at = 0; at < r.size(); at += most) {
                std::vector<Reel> reels(std::min(most, r.size() - at));
                for (size_t k = 0; k < reels.size(); ++k) { const Group &g = groups[(at + k) % G]; for (size_t i = g.from; i < g.to; ++i) add(reels[k], pics[i], lists(i, cs[(at + k) / G])); }
                w.each(reels.size(), [&](size_t k) {
                    const Group &g = groups[(at + k) % G];
                    size_t n = 0, rows = 0;
                    double rough = 0;
                    std::optional<Image> now, past;
                    media::play("hevc", headers, reels[k].pics, [&](const Image &im) {
                        if (n && n % 2) rough += roughness(im), ++rows;
                        if (n) past = std::move(now), now = im;
                        ++n;
                    });
                    if (n < 3) return;
                    // wrong lists point at pictures that are gone, so some never appear; then the roughness, and the jump at the next keyframe
                    r[at + k] = {20 * (1 - double(n) / double(g.to - g.from)), std::log(rough / double(rows) + .01)};
                    if (hevc::irap(kind(pics[g.to - 1])) && alike(*now, *past)) r[at + k].push_back(std::log(difference(*now, {&*past}) + .01));
                });
            }
            std::vector<double> out;
            for (size_t c = 0; c < cs.size(); ++c) {
                std::vector<double> all;
                for (size_t g = 0; g < G; ++g) { const auto &x = r[c * G + g]; if (x.empty()) { all.clear(); break; } all.insert(all.end(), x.begin(), x.end()); }
                out.push_back(all.empty() ? 1e9 : std::accumulate(all.begin(), all.end(), 0.0) / double(all.size()));
            }
            return out;
        };
        auto habit = chosen;
        for (const Key &k : open) habit[k] = usual[k];
        std::vector<double> h = harm({chosen, habit});
        double best = h[0];
        if (!(h[0] < h[1] - .002)) best = h[1], chosen = habit;
        for (int round = 0; round < 2; ++round) {
            std::vector<std::map<Key, Way>> tries;
            for (const Key &k : open) { tries.push_back(chosen); tries.back()[k] = chosen[k] != usual[k] ? usual[k] : seen[k][0].second; }
            h = harm(tries);
            const size_t j = size_t(std::min_element(h.begin(), h.end()) - h.begin());
            if (h[j] > best - .002) break;
            best = h[j]; chosen = tries[j];
        }
        for (size_t i = 0; i < pics.size(); ++i) pics[i].lists = lists(i, chosen);
        for (const Key &k : open) seen.erase(k);      // no close call any more
    }
    for (const auto &[k, r] : seen) close += rounded(r[1].first) < 1.04 * rounded(r[0].first);
    if (look.h.lists_mod)                       // the length of a list also decides how the header goes on
        for (const Shot &s : pics) {
            if (!s.lists) continue;
            int n = 0;
            for (const auto *l : {&s.lists->neg, &s.lists->pos}) for (const auto &r : *l) n += r.used;
            auto bits = [](int x) { int k = 0; for (x = std::max(0, x - 1); x; x >>= 1) ++k; return k; };
            for (size_t i = s.first; i < s.first + s.count; ++i) if (auto &as = slices[i].as; as.head && as.head->type != 2 && bits(n) != bits(as.head->curr)) as.share = std::min(as.share, .5f);
        }
    look = plain;
}

// ---- judged by eye ----

// Groups of pictures from one keyframe to the next that are complete, shortest first.
std::vector<std::span<const HevcVideo::Shot>> HevcVideo::runs() const
{
    std::vector<size_t> keys;
    for (size_t i = 0; i < pics.size(); ++i) if (hevc::irap(kind(pics[i]))) keys.push_back(i);
    std::vector<std::span<const Shot>> out;
    for (size_t k = 0; k + 1 < keys.size(); ++k) {
        const auto run = std::span(pics).subspan(keys[k], keys[k + 1] + 1 - keys[k]);
        if (run.size() < 3 || run.size() > 300) continue;
        bool whole = true;
        std::vector<int> pocs;
        for (size_t i = 0; i < run.size() && whole; ++i) {
            for (size_t j = run[i].first; j < run[i].first + run[i].count; ++j) whole = whole && slices[j].as.share == 1;
            if (i && i + 1 < run.size()) pocs.push_back(std::max(0, poc(run[i])));
        }
        std::sort(pocs.begin(), pocs.end());
        for (size_t i = 2; i < pocs.size(); ++i) whole = whole && pocs[i] - pocs[i - 1] == pocs[1] - pocs[0];      // no picture is missing in between
        if (whole) out.push_back(run);
    }
    std::stable_sort(out.begin(), out.end(), [](const auto &a, const auto &b) { return a.size() < b.size(); });
    if (out.size() > 3) out.resize(3);
    return out;
}

void HevcVideo::settle()
{
    w.stage("picture");
    const bool phone = look.apple(), hdr = phone && look.bit_depth > 8;
    {
        std::vector<Shot> keys, use;
        for (const Shot &s : pics) if (hevc::irap(kind(s))) keys.push_back(s);
        for (size_t i = 0, step = std::max<size_t>(1, keys.size() / 6); i < keys.size() && use.size() < 8; i += step) use.push_back(keys[i]);
        const Reel r = load(use);
        Histogram h{};
        media::play("hevc", look.headers(), r.pics, [&](const Image &im) { count(h, im); });
        const std::optional<bool> range = full_range(h);
        if (hdr) look.hdr = 1, notes.push_back("10-bit from an Apple device: HDR (HLG, BT.2020) assumed");      // its limited range overshoots a little
        else if (!range) notes.push_back("limited brightness range assumed, the pictures fit both");
        look.full_range = !hdr && range.value_or(false);
    }
    std::vector<Reel> rs;
    for (const auto &r : runs()) rs.push_back(load(r));
    if (phone) {
        look.scaling = 1; look.strong_intra = 0;
        if (rs.empty()) look.chroma_cr = hdr ? -12 : 0;
    }
    if (rs.empty()) return;
    const unsigned most = crowd();
    auto judge = [&](int hevc::Config::*field, const std::vector<int> &values, int to, double prior) {
        const int now = look.*field;
        return rank(w, values, rs.size(), [&](int v, size_t run) {
            hevc::Config c = look;
            c.*field = v;
            const Last l = last(c, rs[run].pics, 3);
            return l.count < 3 ? 9 : jump(l.images[2], l.images[1], l.images[0], 0, std::min(to, l.images[0].planes()));
        }, [=](int v) { return v == now ? 0 : prior; }, most);
    };
    if (look.depth_open) {
        look.bit_depth = 8;                     // the usual one
        info.push_back({"bit_depth", judge(&hevc::Config::bit_depth, {8, 10}, 3, .05)});
        look.bit_depth = info.back().by[0].value;
    }
    const struct { const char *name; int hevc::Config::*field; std::vector<int> values; double prior; } eye[] = {
        {"scaling", &hevc::Config::scaling, {0, 1}, .08}, {"merge_level", &hevc::Config::merge_level, {2, 3, 4, 5, 6}, .2}, {"deblock_off", &hevc::Config::deblock_off, {0, 1}, .05}, {"strong_intra", &hevc::Config::strong_intra, {0, 1}, .001}};
    uint64_t step = 0;
    for (const auto &e : eye) {
        w.progress("picture", step++, 6);
        const auto r = judge(e.field, e.values, 1, e.prior);
        look.*e.field = r[0].value;
        if (r[0].value || r[1].score - r[0].score < .2) info.push_back({e.name, r});
    }
    if (!look.f.chroma_format) return;          // nothing to judge without colours
    std::map<int, std::array<double, 2>> seen;  // HDR phones shift the two colours differently
    auto see = [&](std::set<int> values) {
        std::vector<int> v;
        for (int x : values) if (!seen.count(x)) v.push_back(x);
        std::vector<std::array<double, 2>> s(v.size() * rs.size(), {std::log(9.0), std::log(9.0)});
        w.each(s.size(), [&](size_t i) {
            hevc::Config c = look;
            c.chroma_qp = c.chroma_cr = v[i / rs.size()];
            const Last l = last(c, rs[i % rs.size()].pics, 3);
            if (l.count > 2) for (int p : {0, 1}) s[i][size_t(p)] = std::log(jump(l.images[2], l.images[1], l.images[0], p + 1, p + 2));
        }, most);
        for (size_t i = 0; i < v.size(); ++i) for (size_t p : {0, 1}) {
            std::vector<double> x;
            for (size_t k = 0; k < rs.size(); ++k) x.push_back(s[i * rs.size() + k][p]);
            seen[v[i]][p] = median(x);
        }
    };
    auto best = [&](size_t p) {
        std::vector<Ranked> r;
        for (const auto &[v, s] : seen) r.push_back({rounded(s[p] + (v == (hdr && p ? -12 : 0) ? 0 : phone ? .3 : .1)), v});
        std::stable_sort(r.begin(), r.end(), [](const Ranked &a, const Ranked &b) { return a.score < b.score; });
        return r;
    };
    w.progress("picture", 4, 6);
    see({-12, -9, -6, -4, -2, -1, 0, 1, 2, 4, 6, 9, 12});
    std::set<int> close_by;
    for (size_t p : {0, 1}) for (int d : {-1, 1}) if (const int v = best(p)[0].value + d; std::abs(v) <= 12) close_by.insert(v);
    w.progress("picture", 5, 6);
    see(close_by);
    info.push_back({"chroma_qp", best(0)}); info.push_back({"chroma_cr", best(1)});
    look.chroma_qp = best(0)[0].value; look.chroma_cr = best(1)[0].value;
}

// ---- what hints and answers can change ----

void HevcVideo::report(Report &rep, const Hints &h, const Talk &talk)
{
    used = look;
    for (const std::string &s : notes) rep.uncertain.push_back(s);
    if (close) rep.uncertain.push_back(text("%zu of the reference lists lost with the header were a close call, some pictures may show wrong blocks", close));
    for (const auto &[name, value] : h.set) {
        if (accepted) break;
        const auto f = std::find_if(std::begin(FIELDS), std::end(FIELDS), [&](const Field &x) { return name == x.name; });
        if (f != std::end(FIELDS) && value >= f->from && value <= f->to) used.*f->field = value;
        else rep.uncertain.push_back(text("setting %s=%d is not possible: left out", name.c_str(), value));
    }
    const int cf = used.f.chroma_format;
    const bool guessed = !accepted && talk.crop(used.width, used.height, cf == 1 || cf == 2 ? 2 : 1, cf == 1 ? 2 : 1, used.crop_right, used.crop_bottom);
    const int width = used.width - used.crop_right, height = used.height - used.crop_bottom;
    talk.tell("video", "hevc", Sure::yes, text("The video is HEVC (H.265) with %d bits per colour.", used.bit_depth));
    talk.tell("size", text("%dx%d", width, height), guessed ? Sure::likely : Sure::yes, text("The picture is %d x %d.", width, height));
    talk.tell("pictures", text("%zu", pics.size()), Sure::yes, text("%zu pictures can be shown.", pics.size()));
    std::string harm;
    if (first) harm = text("%zu pictures at the start have to be left out: the full picture they build on is missing.", first);
    if (hurt) harm += (first ? " " : "") + text("%zu pictures are damaged and may show errors.", hurt);
    if (first + hurt) talk.tell("damage", text("%zu", first + hurt), Sure::yes, harm);
    if (guessed) rep.uncertain.push_back(text("cropping to %dx%d is a guess from common sizes", width, height));
    const Settled *colour = nullptr;
    std::vector<std::string> open;
    for (const Settled &s : info) {
        if (s.field == "chroma_qp") colour = &s;
        if (s.by[1].score - s.by[0].score >= .1 || h.set.count(s.field)) continue;
        rep.uncertain.push_back(text("%s=%d, runner-up %d", s.field.c_str(), s.by[0].value, s.by[1].value));
        open.push_back(s.field);
    }
    if (accepted) talk.stored(*accepted, width, height);
    else {
        if (!colour && cf) rep.uncertain.push_back("colour strength could not be checked (needs two keyframes)");
        if (info.empty()) open.push_back(cf ? "chroma_qp" : "scaling");
        talk.judged(open);
    }
    if (w.cb.preview) {
        const Reel r = load({pics.data(), 1});
        const Last l = last(used, r.pics, 1);
        if (!l.images.empty()) w.cb.preview("first", "The first picture", thumbnail(l.images[0], used.full_range != 0));
    }
    if (!accepted && cf && (!colour || colour->by[1].score - colour->by[0].score < .1)) {
        std::vector<int> v = {0, -2, 2, -4};
        if (colour) { v.clear(); for (size_t i = 0; i < std::min<size_t>(4, colour->by.size()); ++i) v.push_back(colour->by[i].value); }
        used.chroma_qp = talk.ask("colour", "chroma_qp", v, used.chroma_qp, [&](const std::vector<int> &values) {
            const Reel r = load(std::span(pics).first(std::min<size_t>(30, pics.size())));
            std::vector<std::optional<Rgba>> out(values.size());
            w.each(values.size(), [&](size_t i) {
                hevc::Config c = used;
                c.chroma_qp = values[i];
                const Last l = last(c, r.pics, 1);
                if (!l.images.empty()) out[i] = thumbnail(l.images[0], c.full_range != 0);
            }, crowd());
            return out;
        });
        talk.judged(open);
    }
    Report::Video v;
    v.codec = "hevc"; v.width = width; v.height = height; v.bit_depth = used.bit_depth; v.pictures = pics.size(); v.damaged = hurt; v.evidence = ev; v.config = fields(used);
    if (accepted) v.stored = accepted->from == Given::reference ? "reference" : "file";
    rep.video = std::move(v);
}

Film HevcVideo::film()
{
    Film f;
    f.codec = "hevc";
    std::vector<hevc::Stamp> stamps;
    for (const Shot &s : pics) stamps.push_back({kind(s), slices[s.first].layer, poc(s)});
    f.order = hevc::order(stamps, used.h.poc);
    hevc::Config c = used;
    c.reorder = int(std::min<int64_t>(media::reorder_delay(f.order), c.max_refs));
    f.headers = c.headers();
    auto now = std::make_shared<Reel>();
    f.picture = [this, now](size_t i, media::Picture &out) {
        *now = load({&pics[i], 1});
        out = now->pics[0];
        return true;
    };
    return f;
}

}
