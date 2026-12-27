// HEVC slice headers and parameter sets.
#include "hevc.h"
#include "bits.h"
#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cstring>

namespace uncorrupt::hevc {

Rbsp::Rbsp(std::span<const uint8_t> u)
{
    b.reserve(u.size());
    size_t from = 0;
    for (size_t i = 0; i + 2 < u.size(); ) {
        const auto *z = static_cast<const uint8_t *>(std::memchr(u.data() + i, 0, u.size() - 2 - i));
        if (!z) break;
        i = size_t(z - u.data());
        if (u[i + 1] || u[i + 2] != 3) { ++i; continue; }
        b.insert(b.end(), u.begin() + ptrdiff_t(from), u.begin() + ptrdiff_t(i + 2));
        cuts.push_back(uint32_t(i + 2));
        from = i += 3;
    }
    b.insert(b.end(), u.begin() + ptrdiff_t(from), u.end());
    size = b.size();
}

Settings::Settings() : vr_hevc_params{} { slice_type = 2; qp = 26; chroma_format = 1; bit_depth = 8; nref0 = nref1 = 1; max_merge = 5; }

std::optional<Header> header(const Rbsp &b, const Layout &l, int held, int npred)
{
    Bits r(std::span(b.b).first(std::min<size_t>(b.b.size(), 1500)));
    r.pos = 16;
    const int t = b.kind();
    Header o;
    const bool first = r.u(1);
    if (irap(t)) r.u(1);
    if (r.ue() > 63) return {};                 // PPS
    if (!first) {
        const bool dependent = l.dependent && r.u(1);
        o.addr = int(r.u(unsigned(l.addr)));
        if (dependent) return {};
    }
    r.u(unsigned(l.extra));
    const uint32_t st = r.ue();
    if (st > 2 || (irap(t) && st != 2)) return {};
    o.type = uint8_t(st);
    if (l.output) r.u(1);
    bool tmvp = false;
    if (!idr(t)) {
        o.poc = int(r.u(unsigned(l.poc)));
        o.rps_at = uint32_t(r.pos);
        if (r.u(1)) {                           // a list by its number
            if (!l.nsets) return {};
            o.set = int(r.u(unsigned(l.rps_bits)));
            if (o.set >= l.nsets) return {};
            const int known = l.held[size_t(o.set)];
            o.curr = held ? held : known ? known : 2;
        } else if (l.nsets && r.u(1)) {         // a list by its difference to a numbered one
            if (r.ue() >= uint32_t(l.nsets)) return {};
            r.u(1);
            if (r.ue() > 64) return {};
            if (npred < 0) { o.unsure = true; return o; }
            o.predicted = npred;
            for (int i = 0; i <= npred; ++i) if (r.u(1)) ++o.curr; else r.u(1);
        } else {
            const uint64_t neg = r.ue(), pos = r.ue();
            if (neg + pos > 16) return {};
            o.listed = true;
            for (int side = 0; side < 2; ++side) {
                int64_t d = 0;
                for (uint64_t i = 0; i < (side ? pos : neg); ++i) {
                    d += int64_t(r.ue()) + 1;
                    const bool use = r.u(1);
                    if (d > 64) return {};
                    o.curr += use;
                    o.refs[o.nrefs++] = {int16_t(side ? d : -d), use};
                }
            }
        }
        o.rps_end = uint32_t(r.pos);
        if (l.lt) {
            const uint32_t m = l.lt_sps ? r.ue() : 0, n = r.ue();
            if (m > uint32_t(l.lt_sps) || n > 8 || m + n > 8) return {};
            for (uint32_t i = 0; i < m; ++i) { r.u(unsigned(std::bit_width(unsigned(l.lt_sps - 1)))); ++o.curr; if (r.u(1)) r.ue(); }
            for (uint32_t i = 0; i < n; ++i) { r.u(unsigned(l.poc)); o.curr += r.u(1); if (r.u(1)) r.ue(); }
        }
        if (l.tmvp) tmvp = r.u(1);
    }
    if (l.sao) { o.sao_luma = int(r.u(1)); o.sao_chroma = int(r.u(1)); }
    o.n0 = l.n0; o.n1 = l.n1;
    if (st != 2) {
        if (!o.curr) return {};
        o.over = r.u(1);
        if (o.over) {
            const uint32_t a = r.ue(), c = st == 0 ? r.ue() : 0;
            if (std::max(a, c) > 15) return {};
            o.n0 = int(a) + 1;
            if (st == 0) o.n1 = int(c) + 1;
        }
        const int lists = st == 0 ? 2 : 1, n[2] = {o.n0, o.n1};
        if (l.lists_mod && o.curr > 1)
            for (int i = 0; i < lists; ++i) if (r.u(1)) for (int k = 0; k < n[i]; ++k) r.u(unsigned(std::bit_width(unsigned(o.curr - 1))));
        if (st == 0) o.mvd0 = int(r.u(1));
        if (l.cabac_init) o.cabac_init = int(r.u(1));
        if (tmvp) {
            const int k = st == 0 && !r.u(1) ? n[1] : n[0];
            if (k > 1 && r.ue() >= uint32_t(k)) return {};
        }
        if (st == 1 ? l.wp : l.wb) {
            if (r.ue() > 7 || std::abs(r.se()) > 7) return {};
            for (int i = 0; i < lists; ++i) {
                bool luma[16], chroma[16];
                for (int k = 0; k < n[i]; ++k) luma[k] = r.u(1);
                for (int k = 0; k < n[i]; ++k) chroma[k] = r.u(1);
                for (int k = 0; k < n[i]; ++k) for (int j = 0; j < 2 * luma[k] + 4 * chroma[k]; ++j) if (std::abs(r.se()) > 1024) return {};
            }
        }
        const uint32_t m = r.ue();
        if (m > 4) return {};
        o.merge = 5 - int(m);
    }
    const int64_t delta = r.se();
    if (std::abs(delta) > 51) return {};
    o.delta = int(delta);
    if (l.chroma_off && (std::abs(r.se()) > 12 || std::abs(r.se()) > 12)) return {};
    if (l.deblock_override && r.u(1) && !r.u(1) && (std::abs(r.se()) > 6 || std::abs(r.se()) > 6)) return {};
    if (l.lf) r.u(1);
    if (l.wpp) {
        o.entries = r.ue();
        if (o.entries > 600) return {};
        if (o.entries) {
            const uint32_t k = r.ue() + 1;
            if (k > 32) return {};
            uint64_t sum = 0;
            for (uint32_t i = 0; i < o.entries; ++i) { const uint64_t v = uint64_t(r.u(k)) + 1; sum += v; if (!i) o.row = uint32_t(std::min<uint64_t>(v, UINT32_MAX)); }
            if (sum >= b.size) return {};
        }
    }
    o.end = uint32_t(r.pos);
    if (r.u(1) != 1 || r.u(unsigned((8 - r.pos % 8) % 8)) || r.over || r.pos / 8 >= b.size) return {};
    o.start = uint32_t(r.pos / 8);
    return o;
}

Config::Config(const Settings &s, const Layout &l) : f(s), h(l), width(s.width), height(s.height), bit_depth(s.bit_depth), strong_intra(l.tmvp && !l.nsets) {}

static void tier(const Config &c, BitWriter &w)
{
    const bool main = c.f.chroma_format == 1 && c.bit_depth <= 10;
    const unsigned idc = !main ? 4 : c.bit_depth > 8 ? 2 : 1;
    w.u(3, 0); w.u(5, idc); w.u(32, uint64_t(1) << (31 - idc) | (idc == 1 ? uint64_t(1) << 29 : 0)); w.u(4, 9); w.u(32, 0); w.u(12, 0); w.u(8, 186);
    const unsigned n = unsigned(c.sublayers - 1);
    if (n) { w.u(2 * n, 0); w.u(2 * (8 - n), 0); }
}

std::vector<uint8_t> Config::headers() const
{
    if (!ready.empty()) return ready;
    auto ue = [](BitWriter &w, int v) { w.ue(uint64_t(std::max(0, v))); };
    auto flag = [](BitWriter &w, int v) { w.u(1, v != 0); };
    std::vector<uint8_t> out;
    auto add = [&](uint8_t kind, const BitWriter &w) { const auto b = w.rbsp(); out.insert(out.end(), {0, 0, 0, 1, kind, 1}); out.insert(out.end(), b.begin(), b.end()); };

    BitWriter v;
    v.u(4, 0); v.u(2, 3); v.u(6, 0); v.u(3, unsigned(sublayers - 1)); v.u(1, 1); v.u(16, 0xFFFF); tier(*this, v);
    v.u(1, 0); v.ue(15); ue(v, reorder); v.ue(0); v.u(6, 0); v.ue(0); v.u(1, 0); v.u(1, 0);
    add(0x40, v);

    BitWriter s;
    const int cf = f.chroma_format;
    s.u(4, 0); s.u(3, unsigned(sublayers - 1)); s.u(1, 1); tier(*this, s); s.ue(0); ue(s, cf);
    if (cf == 3) s.u(1, 0);
    ue(s, width); ue(s, height);
    const bool crop = crop_right || crop_bottom;
    s.u(1, crop);
    if (crop) { s.ue(0); ue(s, crop_right / (cf == 1 || cf == 2 ? 2 : 1)); s.ue(0); ue(s, crop_bottom / (cf == 1 ? 2 : 1)); }
    ue(s, bit_depth - 8); ue(s, bit_depth - 8); ue(s, h.poc - 4);
    s.u(1, 0); s.ue(15); ue(s, reorder); s.ue(0);
    ue(s, f.log2_min_cb - 3); ue(s, f.log2_ctb - f.log2_min_cb); ue(s, f.log2_min_tb - 2); ue(s, f.log2_max_tb - f.log2_min_tb);
    ue(s, f.depth_inter); ue(s, f.depth_intra);
    flag(s, scaling);
    if (scaling) s.u(1, 0);
    flag(s, f.amp); flag(s, h.sao); s.u(1, 0);
    ue(s, h.nsets);
    for (int i = 0; i < h.nsets; ++i) {         // never referred to, or the layout would not have fitted
        if (i) s.u(1, 0);
        s.ue(1); s.ue(0); s.ue(0); s.u(1, 1);
    }
    flag(s, h.lt);
    if (h.lt) s.ue(0);
    flag(s, h.tmvp); flag(s, strong_intra);
    s.u(1, 1); s.u(2, 0); s.u(1, 1); s.u(3, 5); flag(s, full_range); flag(s, hdr);
    if (hdr) { s.u(8, 9); s.u(8, 18); s.u(8, 9); }      // BT.2020 with HLG
    s.u(9, 0);
    add(0x42, s);

    BitWriter p;
    ue(p, pps_id); p.ue(0); flag(p, h.dependent); flag(p, h.output); p.u(3, unsigned(h.extra)); flag(p, f.sign_hiding); flag(p, h.cabac_init);
    ue(p, f.n0 - 1); ue(p, f.n1 - 1); p.se(f.init_qp - 26); p.u(1, 0); flag(p, f.transform_skip); flag(p, f.cu_qp_delta);
    if (f.cu_qp_delta) ue(p, f.qp_delta_depth);
    p.se(chroma_qp); p.se(chroma_cr); flag(p, h.chroma_off); flag(p, h.wp); flag(p, h.wb); flag(p, f.transquant_bypass);
    p.u(1, 0); flag(p, h.wpp); flag(p, h.lf);
    const bool control = h.deblock_override || deblock_off;
    p.u(1, control);
    if (control) {
        flag(p, h.deblock_override); flag(p, deblock_off);
        if (!deblock_off) { p.se(0); p.se(0); }
    }
    p.u(1, 0); flag(p, h.lists_mod); ue(p, merge_level - 2); p.u(1, 0); p.u(1, 0);
    add(0x44, p);
    return out;
}

std::vector<int64_t> order(std::span<const Stamp> pics, int log2_poc)
{
    std::vector<int64_t> pts(pics.size());
    std::vector<std::pair<int64_t, size_t>> group;
    int64_t base = 0, prev = 0;
    const int64_t m = int64_t(1) << log2_poc;
    auto flush = [&] {
        std::sort(group.begin(), group.end());
        for (const auto &g : group) pts[g.second] = base++;
        group.clear();
    };
    for (size_t i = 0; i < pics.size(); ++i) {
        const Stamp &p = pics[i];
        const bool start = idr(p.kind);
        if (start || (irap(p.kind) && !i)) { flush(); prev = start ? 0 : std::max(0, p.poc); }
        const int64_t v = p.poc >= 0 ? p.poc : start ? 0 : (prev + 1) % m;
        const int64_t poc = prev + ((v - prev + m / 2) % m + m) % m - m / 2;
        if (p.layer == 1 && !leading(p.kind) && (p.kind >= 16 || p.kind % 2)) prev = poc;
        group.push_back({poc, i});
    }
    flush();
    return pts;
}

std::vector<uint8_t> insert(const Rbsp &b, const Header &h, const Lists &l)
{
    BitWriter w;
    w.copy(b.b, 0, h.rps_at);
    w.u(1, 0); w.ue(l.neg.size()); w.ue(l.pos.size());
    for (const auto *side : {&l.neg, &l.pos}) {
        int at = 0;
        for (const Header::Ref &x : *side) { w.ue(uint64_t(x.distance - at - 1)); w.u(1, x.used); at = x.distance; }
    }
    w.copy(b.b, h.rps_end, h.end);
    w.u(1, 1);
    std::vector<uint8_t> out = w.bytes();
    out.insert(out.end(), b.b.begin() + ptrdiff_t(std::min<size_t>(h.start, b.b.size())), b.b.end());
    return escape(out);
}

}
