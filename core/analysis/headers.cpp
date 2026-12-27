#include "headers.h"
#include "bits.h"
#include <algorithm>
#include <cstdlib>

namespace uncorrupt {
namespace {

struct Place { size_t at = 0, size = 0; };      // of a field, in bits

Nal plain(const Nal &u)                         // without emulation prevention
{
    Nal b;
    b.reserve(u.size());
    for (size_t i = 0; i < u.size();) {
        if (i + 2 < u.size() && !u[i] && !u[i + 1] && u[i + 2] == 3) { b.insert(b.end(), 2, uint8_t(0)); i += 3; }
        else b.push_back(u[i++]);
    }
    return b;
}

size_t content(const Nal &b)                    // bits before the last one that is set, which only marks the end
{
    size_t n = b.size() * 8;
    while (n && !(b[(n - 1) / 8] >> (7 - (n - 1) % 8) & 1)) --n;
    return n ? n - 1 : 0;
}

// The unit with w in place of a field.
Nal replaced(const Nal &unit, Place p, const BitWriter &w)
{
    const Nal b = plain(unit);
    const size_t end = content(b);
    if (end < p.at + p.size) return unit;
    BitWriter out;
    out.copy(b, 0, p.at); out.copy(w.bytes(), 0, w.size()); out.copy(b, p.at + p.size, end);
    return out.rbsp();
}

struct Signed { Place at; int value = 0; };
Signed se(Bits &r) { Signed s; s.at.at = r.pos; s.value = int(std::clamp<int64_t>(r.se(), -9999, 9999)); s.at.size = r.pos - s.at.at; return s; }

Nal with(const Nal &u, const Signed &s, int by)
{
    BitWriter w;
    w.se(s.value + by);
    return replaced(u, s.at, w);
}

int kind(const Nal &u, bool hevc) { return u.size() < 3 ? -1 : hevc ? u[0] >> 1 & 63 : u[0] & 31; }

std::vector<uint8_t> stream(std::span<const Nal> units)
{
    std::vector<uint8_t> b;
    for (const Nal &u : units) { b.insert(b.end(), {0, 0, 0, 1}); b.insert(b.end(), u.begin(), u.end()); }
    return b;
}

// ---- H.264 ----

struct AvcSps { uint32_t id = 0; int unit_x = 2, unit_y = 2; bool cropped = false; Place scaling, crop; Config c; };
struct AvcPps { uint32_t sps = 0; Config::Pps p; int t8x8 = 0, constrained_intra = 0; Signed qp, cb, cr; Place scaling; bool second = false; };      // second: cr is stored by itself

void scaling_lists(Bits &r, int small, int large)
{
    for (int i = 0; i < small + large; ++i) {
        if (!r.u(1)) continue;
        int64_t last = 8, next = 8;
        for (int k = 0; k < (i < small ? 16 : 64); ++k) {
            if (next) next = ((last + r.se()) % 256 + 256) % 256;
            if (next) last = next;
        }
    }
}

std::optional<AvcSps> avc_sps(const Nal &u)
{
    static const uint32_t HIGH[] = {100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134, 135};
    const Nal b = plain(u);
    Bits r(b);
    AvcSps s;
    r.u(8);
    const uint32_t profile = r.u(8);
    r.u(16);
    s.id = r.ue();
    uint32_t chroma = 1;
    if (std::find(std::begin(HIGH), std::end(HIGH), profile) != std::end(HIGH)) {
        chroma = r.ue();
        if (chroma > 3 || (chroma == 3 && r.u(1))) return {};      // planes coded separately: nobody does that
        r.ue(); r.ue(); r.u(1);
        s.scaling.at = r.pos;
        if (r.u(1)) scaling_lists(r, 6, chroma == 3 ? 6 : 2);
        s.scaling.size = r.pos - s.scaling.at;
    }
    const uint32_t frame_num = r.ue(), type = r.ue();
    uint32_t poc = 0;
    if (type == 0) poc = r.ue();
    else if (type == 1) {
        r.u(1); r.se(); r.se();
        const uint32_t n = r.ue();
        for (uint32_t i = 0; i < n && !r.over; ++i) r.se();
    }
    const uint32_t refs = r.ue();
    r.u(1);
    const uint32_t w = r.ue(), h = r.ue();
    if (r.over || frame_num > 12 || type > 2 || poc > 12 || refs > 16 || w > 1023 || h > 1023) return {};
    Config &c = s.c;
    c.log2_frame_num = int(frame_num) + 4; c.poc_type = int(type); c.log2_poc = int(poc) + 4; c.max_refs = int(refs);
    c.frame_mbs_only = int(r.u(1));
    if (!c.frame_mbs_only) r.u(1);
    r.u(1);
    c.width_mbs = int(w) + 1; c.height_mbs = (int(h) + 1) * (2 - c.frame_mbs_only);
    s.unit_x = chroma == 1 || chroma == 2 ? 2 : 1; s.unit_y = (chroma == 1 ? 2 : 1) * (2 - c.frame_mbs_only);
    s.crop.at = r.pos;
    if (r.u(1)) {
        const uint64_t left = r.ue(), right = r.ue(), top = r.ue(), low = r.ue();
        const uint64_t x = (left + right) * uint64_t(s.unit_x), y = (top + low) * uint64_t(s.unit_y);
        if (x >= uint64_t(c.width_mbs) * 16 || y >= uint64_t(c.height_mbs) * 16) return {};
        c.crop_right = int(x); c.crop_bottom = int(y); s.cropped = x || y;
    }
    s.crop.size = r.pos - s.crop.at;
    if (r.over) return {};
    return s;
}

std::optional<AvcPps> avc_pps(const Nal &u)
{
    const Nal b = plain(u);
    Bits r(b);
    AvcPps o;
    r.u(8);
    o.p.id = r.ue(); o.sps = r.ue(); o.p.cabac = int(r.u(1)); o.p.poc_delta = int(r.u(1));
    if (r.ue()) return {};                      // slice groups: nobody uses them
    const uint32_t n0 = r.ue(), n1 = r.ue();
    if (o.p.id > 255 || n0 > 31 || n1 > 31) return {};
    o.p.nref0 = int(n0) + 1; o.p.nref1 = int(n1) + 1; o.p.weighted_pred = int(r.u(1)); o.p.weighted_bipred = int(r.u(2));
    o.qp = se(r); r.se(); o.cb = o.cr = se(r);
    o.p.deblock_ctl = int(r.u(1)); o.constrained_intra = int(r.u(1)); r.u(1);
    if (r.over) return {};
    if (r.pos < content(b)) {                   // the part only newer profiles have
        o.t8x8 = int(r.u(1));
        o.scaling.at = r.pos;
        if (r.u(1)) scaling_lists(r, 6, 2 * o.t8x8);      // more of them in 4:4:4, which second then rules out
        o.scaling.size = r.pos - o.scaling.at;
        o.cr = se(r); o.second = !r.over && r.pos == content(b);
    }
    return o;
}

// ---- HEVC ----

struct HevcSps { hevc::Config c; Place scaling, smooth; };
struct HevcPps { uint32_t id = 0; Signed cb, cr; hevc::Config c; };

void tier(Bits &r, unsigned sub)
{
    auto skip = [&](unsigned n) { for (; n > 32; n -= 32) r.u(32); r.u(n); };
    bool profile[8], level[8];
    skip(96);
    for (unsigned i = 0; i < sub; ++i) profile[i] = r.u(1), level[i] = r.u(1);
    if (sub) skip(2 * (8 - sub));
    for (unsigned i = 0; i < sub; ++i) skip(88u * profile[i]), skip(8u * level[i]);
}

void hevc_lists(Bits &r)
{
    for (int size = 0; size < 4; ++size)
        for (int m = 0; m < 6; m += size == 3 ? 3 : 1) {
            if (!r.u(1)) { r.ue(); continue; }
            if (size > 1) r.se();
            for (int k = 0; k < std::min(64, 1 << (4 + 2 * size)); ++k) r.se();
        }
}

// How many pictures each of the stored reference lists uses.
bool reference_lists(Bits &r, hevc::Layout &h)
{
    unsigned last = 0;                          // length of the list before
    for (int i = 0; i < h.nsets; ++i) {
        unsigned used = 0, all = 0;
        if (i && r.u(1)) {
            r.u(1); r.ue();
            for (unsigned k = 0; k <= last; ++k) { const bool u = r.u(1); used += u; all += u || r.u(1); }
        } else {
            const uint64_t n = uint64_t(r.ue()) + r.ue();
            if (n > 16) return false;
            for (; all < n; ++all) r.ue(), used += r.u(1);
        }
        if (all > 16 || r.over) return false;
        last = all; h.held[size_t(i)] = uint8_t(used);
    }
    return true;
}

std::optional<HevcSps> hevc_sps(const Nal &u)
{
    const Nal b = plain(u);
    Bits r(b);
    HevcSps o;
    hevc::Config &c = o.c;
    r.u(20);
    const unsigned sub = r.u(3);
    if (sub > 6) return {};
    r.u(1); tier(r, sub); r.ue();
    const uint32_t cf = r.ue();
    if (cf > 3 || (cf == 3 && r.u(1))) return {};
    const uint32_t w = r.ue(), h = r.ue();
    if (w < 8 || h < 8 || w > 16384 || h > 16384) return {};
    c.f.chroma_format = int(cf); c.width = c.f.width = int(w); c.height = c.f.height = int(h);
    if (r.u(1)) {
        const uint64_t left = r.ue(), right = r.ue(), top = r.ue(), low = r.ue(), x = (left + right) * (cf == 1 || cf == 2 ? 2 : 1), y = (top + low) * (cf == 1 ? 2 : 1);
        if (x >= w || y >= h) return {};
        c.crop_right = int(x); c.crop_bottom = int(y);
    }
    const uint32_t depth = r.ue();
    r.ue();
    const uint32_t poc = r.ue();
    for (unsigned i = r.u(1) ? 0 : sub; i <= sub; ++i) r.ue(), r.ue(), r.ue();
    const uint32_t cb = r.ue(), ctb = r.ue(), tb = r.ue(), top = r.ue(), inter = r.ue(), intra = r.ue();
    if (r.over || depth > 8 || poc > 12 || cb > 3 || ctb > 3 || cb + ctb < 1 || cb + ctb > 3 || tb > 3 || top > 3 || tb + top > 3 || inter > 4 || intra > 4) return {};
    c.bit_depth = c.f.bit_depth = 8 + int(depth); c.h.poc = int(poc) + 4;
    c.f.log2_min_cb = int(cb) + 3; c.f.log2_ctb = c.f.log2_min_cb + int(ctb); c.f.log2_min_tb = int(tb) + 2; c.f.log2_max_tb = c.f.log2_min_tb + int(top);
    c.f.depth_inter = int(inter); c.f.depth_intra = int(intra);
    o.scaling.at = r.pos;
    c.scaling = int(r.u(1));
    if (c.scaling && r.u(1)) hevc_lists(r);
    o.scaling.size = r.pos - o.scaling.at;
    c.f.amp = int(r.u(1)); c.h.sao = int(r.u(1)); c.f.pcm = int(r.u(1));
    if (c.f.pcm) {
        c.f.pcm_bits_luma = int(r.u(4)) + 1; c.f.pcm_bits_chroma = int(r.u(4)) + 1;
        const uint32_t from = r.ue(), more = r.ue();
        if (from > 2 || from + more > 2) return {};
        c.f.pcm_log2_min = int(from) + 3; c.f.pcm_log2_max = int(from + more) + 3; r.u(1);
    }
    const uint32_t sets = r.ue();
    if (sets > 64) return {};
    c.h.nsets = int(sets);
    for (int n = c.h.nsets - 1; n > 0; n >>= 1) ++c.h.rps_bits;
    if (!reference_lists(r, c.h)) return {};
    c.h.lt = int(r.u(1));
    if (c.h.lt) {
        const uint32_t n = r.ue();
        if (n > 32) return {};
        c.h.lt_sps = int(n);
        for (uint32_t i = 0; i < n; ++i) r.u(unsigned(c.h.poc)), r.u(1);
    }
    c.h.tmvp = int(r.u(1)); o.smooth = {r.pos, 1}; c.strong_intra = int(r.u(1)); c.sublayers = int(sub) + 1;
    if (r.over) return {};
    return o;
}

std::optional<HevcPps> hevc_pps(const Nal &u, const hevc::Config &sps)
{
    const Nal b = plain(u);
    Bits r(b);
    HevcPps o;
    hevc::Config &c = o.c = sps;
    r.u(16); o.id = r.ue(); r.ue();
    c.h.dependent = int(r.u(1)); c.h.output = int(r.u(1)); c.h.extra = int(r.u(3)); c.f.sign_hiding = int(r.u(1)); c.h.cabac_init = int(r.u(1));
    const uint32_t n0 = r.ue(), n1 = r.ue();
    const Signed qp = se(r);
    if (o.id > 63 || n0 > 14 || n1 > 14 || qp.value < -74 || qp.value > 25) return {};
    c.pps_id = int(o.id); c.f.n0 = c.h.n0 = int(n0) + 1; c.f.n1 = c.h.n1 = int(n1) + 1; c.f.init_qp = 26 + qp.value; r.u(1);
    c.f.transform_skip = int(r.u(1)); c.f.cu_qp_delta = int(r.u(1));
    const uint32_t deep = c.f.cu_qp_delta ? r.ue() : 0;
    if (deep > 3) return {};
    c.f.qp_delta_depth = int(deep);
    o.cb = se(r); o.cr = se(r); c.chroma_qp = o.cb.value; c.chroma_cr = o.cr.value;
    c.h.chroma_off = int(r.u(1)); c.h.wp = int(r.u(1)); c.h.wb = int(r.u(1)); c.f.transquant_bypass = int(r.u(1)); c.tiles = r.u(1); c.h.wpp = int(r.u(1));
    if (c.tiles) {
        const uint32_t x = r.ue(), y = r.ue();
        if (x > 64 || y > 64) return {};
        if (!r.u(1)) for (uint32_t i = 0; i < x + y; ++i) r.ue();
        r.u(1);
    }
    c.h.lf = int(r.u(1));
    if (r.u(1)) {
        c.h.deblock_override = int(r.u(1)); c.deblock_off = int(r.u(1));
        if (!c.deblock_off) r.se(), r.se();
    }
    if (r.u(1)) hevc_lists(r);
    c.h.lists_mod = int(r.u(1));
    const uint32_t merge = r.ue();
    if (r.over || merge > 4) return {};
    c.merge_level = int(merge) + 2;
    return o;
}

}

std::vector<Nal> parameter_sets(std::span<const uint8_t> b, bool hevc)
{
    std::vector<Nal> out;
    auto add = [&](size_t from, size_t to) { out.emplace_back(b.begin() + ptrdiff_t(from), b.begin() + ptrdiff_t(to)); };
    if (b.empty()) return out;
    if (b[0] != 1) {                            // start codes
        size_t from = 0;                        // 0: none seen yet
        auto close = [&](size_t to) { while (to > from && !b[to - 1]) --to; if (from && to > from) add(from, to); };
        for (size_t i = 0; i + 2 < b.size(); ++i) if (!b[i] && !b[i + 1] && b[i + 2] == 1) close(i), from = i + 3;
        close(b.size());
        return out;
    }
    size_t p = hevc ? 23 : 5;
    auto take = [&](int n) {
        for (; n > 0; --n) {
            const size_t k = p + 2 <= b.size() ? size_t(b[p] << 8 | b[p + 1]) : 0;
            if (!k || p + 2 + k > b.size()) return false;
            add(p + 2, p + 2 + k);
            p += 2 + k;
        }
        return true;
    };
    if (b.size() < p) return out;
    if (!hevc) { if (p < b.size() && take(b[p++] & 31) && p < b.size()) take(b[p++]); }
    else for (int n = b[22]; n > 0 && p + 3 <= b.size(); --n) { p += 3; if (!take(b[p - 2] << 8 | b[p - 1])) break; }
    return out;
}

std::map<uint32_t, Config> avc_configs(std::span<const Nal> units)
{
    std::map<uint32_t, AvcSps> sps;
    std::map<uint32_t, AvcPps> pps;
    for (const Nal &u : units) {
        if (kind(u, false) == 7) if (const auto s = avc_sps(u)) sps[s->id] = *s;
        if (kind(u, false) == 8) if (const auto p = avc_pps(u)) pps[p->p.id] = *p;
    }
    std::map<uint32_t, Config> out;
    for (const auto &[id, p] : pps) {
        const auto s = sps.find(p.sps);
        if (s == sps.end()) continue;
        Config &c = out[id] = s->second.c;
        c.ready = stream(units); c.pps_id = id;
        c.cabac = p.p.cabac; c.deblock_ctl = p.p.deblock_ctl; c.weighted_pred = p.p.weighted_pred; c.weighted_bipred = p.p.weighted_bipred;
        c.nref0 = p.p.nref0; c.nref1 = p.p.nref1; c.poc_delta = p.p.poc_delta; c.t8x8 = p.t8x8; c.constrained_intra = p.constrained_intra;
        c.init_qp = 26 + p.qp.value; c.chroma_qp = p.cb.value; c.scaling = s->second.scaling.size > 1;
        for (const auto &[other, q] : pps) if (q.sps == p.sps) { c.each.push_back(q.p); if (other != id) c.more_pps.push_back(other); }
    }
    return out;
}

std::map<uint32_t, hevc::Config> hevc_configs(std::span<const Nal> units)
{
    std::map<uint32_t, hevc::Config> out;
    std::optional<HevcSps> sps;
    for (const Nal &u : units) if (!sps && kind(u, true) == 33) sps = hevc_sps(u);
    if (!sps) return out;
    sps->c.ready = stream(units);
    for (const Nal &u : units) if (kind(u, true) == 34) if (const auto p = hevc_pps(u, sps->c)) out[p->id] = p->c;
    return out;
}

std::optional<std::vector<Nal>> alter(std::span<const Nal> units, bool hevc, Alter what, int by)
{
    std::vector<Nal> out(units.begin(), units.end());
    bool any = false;
    auto beyond = [&](const Signed &s) { return std::abs(s.value + by) > 12; };
    auto put = [&](Nal &u, const Place &at, unsigned n, uint64_t v) { BitWriter w; w.u(n, v); u = replaced(u, at, w); any = true; };
    if (what == Alter::scaling) {
        std::vector<Place> at;                  // of the matrices in each unit
        bool there = false;
        for (const Nal &u : out) {
            at.push_back({});
            if (hevc) { if (const auto s = kind(u, true) == 33 ? hevc_sps(u) : std::nullopt) at.back() = s->scaling; }
            else if (const auto s = kind(u, false) == 7 ? avc_sps(u) : std::nullopt) at.back() = s->scaling;
            else if (const auto p = kind(u, false) == 8 ? avc_pps(u) : std::nullopt) at.back() = p->scaling;
            there = there || at.back().size > 1;
        }
        for (size_t i = 0; i < out.size(); ++i) {
            if (!at[i].size || (!there && kind(out[i], hevc) == 8)) continue;      // a profile without them, or the SPS is enough
            const unsigned n = there ? 1 : hevc ? 2 : 9;      // none, or there but without values
            if (at[i].size > 1 || !there) put(out[i], at[i], n, n > 1 ? uint64_t(1) << (n - 1) : 0);
        }
        if (any) return out;
        return {};
    }
    for (Nal &u : out) {
        if (what == Alter::smoothing) {
            if (const auto s = hevc && kind(u, true) == 33 ? hevc_sps(u) : std::nullopt) put(u, s->smooth, 1, !s->c.strong_intra);
        } else if (kind(u, hevc) == (hevc ? 34 : 8)) {
            if (hevc) {
                const auto p = hevc_pps(u, {});
                if (what == Alter::luma_qp || !p || beyond(p->cb) || beyond(p->cr)) return {};
                u = with(with(u, p->cr, by), p->cb, by); any = true;      // the one further back first, so that the other stays in its place
            } else if (const auto p = avc_pps(u)) {
                if (what == Alter::luma_qp ? std::abs(p->qp.value + by) > 25 : beyond(p->cb) || beyond(p->cr)) return {};
                if (what == Alter::luma_qp) u = with(u, p->qp, by);
                else { if (p->second) u = with(u, p->cr, by); u = with(u, p->cb, by); }
                any = true;
            }
        }
    }
    if (!any) return {};
    return out;
}

Nal shown(const Nal &u, int width, int height)
{
    const auto s = kind(u, false) == 7 ? avc_sps(u) : std::nullopt;
    if (!s || s->cropped) return u;
    const int right = s->c.width_mbs * 16 - width, low = s->c.height_mbs * 16 - height;
    if (right < 0 || right >= 16 || low < 0 || low >= 32 || !(right + low) || right % s->unit_x || low % s->unit_y) return u;
    BitWriter w;
    w.u(1, 1); w.ue(0); w.ue(uint64_t(right / s->unit_x)); w.ue(0); w.ue(uint64_t(low / s->unit_y));
    return replaced(u, s->crop, w);
}

}
