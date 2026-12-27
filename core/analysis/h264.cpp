#include "h264.h"
#include "bits.h"
#include <algorithm>
#include <bit>
#include <cmath>

namespace uncorrupt {

void BitWriter::ue(uint64_t v) { u(2 * unsigned(std::bit_width(v + 1)) - 1, v + 1); }

void BitWriter::copy(std::span<const uint8_t> b, size_t from, size_t to)
{
    for (Bits r(b.data(), b.size() * 8, from); r.pos < to;) { const unsigned n = unsigned(std::min<size_t>(32, to - r.pos)); u(n, r.u(n)); }
}

std::vector<uint8_t> BitWriter::rbsp() const
{
    BitWriter w = *this;
    w.u(1, 1);
    return escape(w.b_);
}

std::vector<uint8_t> escape(std::span<const uint8_t> b)
{
    std::vector<uint8_t> out;
    out.reserve(b.size() + b.size() / 64 + 8);
    for (size_t i = 0; i < b.size();)
        if (i + 2 < b.size() && !b[i] && !b[i + 1] && b[i + 2] <= 3) { out.insert(out.end(), {0, 0, 3}); i += 2; }
        else out.push_back(b[i++]);
    return out;
}

static std::vector<uint8_t> unit(uint8_t header, const BitWriter &w)
{
    std::vector<uint8_t> b = w.rbsp();
    b.insert(b.begin(), header);
    return b;
}

std::vector<uint8_t> Config::sps() const
{
    BitWriter w;
    const int fields = 2 - frame_mbs_only;
    for (int v : {100, 0, 52}) w.u(8, unsigned(v));
    w.ue(0); w.ue(1); w.ue(0); w.ue(0); w.u(1, 0); w.u(1, scaling || !lists.empty());
    for (const std::vector<uint8_t> &l : lists) {
        w.u(1, !l.empty());
        for (int last = 8; uint8_t v : l) w.se(v - last), last = v;
    }
    if (scaling && lists.empty()) w.u(8, 0);
    w.ue(unsigned(log2_frame_num - 4)); w.ue(unsigned(poc_type));
    if (poc_type == 0) w.ue(unsigned(log2_poc - 4));
    else if (poc_type == 1) { w.u(1, 1); w.se(0); w.se(0); w.ue(0); }
    w.ue(unsigned(max_refs)); w.u(1, 1);
    w.ue(unsigned(width_mbs - 1)); w.ue(unsigned(height_mbs / fields - 1));
    w.u(1, unsigned(frame_mbs_only));
    if (!frame_mbs_only) w.u(1, 1);
    w.u(1, 1);
    const bool crop = crop_bottom || crop_right;
    w.u(1, crop);
    if (crop) { w.ue(0); w.ue(unsigned(crop_right / 2)); w.ue(0); w.ue(unsigned(crop_bottom / (2 * fields))); }
    // VUI: only timing and the reorder depth; without the latter decoders drop early B-frames
    w.u(1, 1); w.u(2, 0); w.u(1, 1); w.u(3, 5); w.u(1, unsigned(full_range)); w.u(1, 0); w.u(1, 0); w.u(1, fps > 0);
    if (fps > 0) { w.u(32, 1001); w.u(32, uint64_t(std::nearbyint(fps * 2002))); w.u(1, 1); }
    w.u(3, 0); w.u(1, 1); w.u(1, 1); w.ue(0); w.ue(0); w.ue(16); w.ue(16); w.ue(unsigned(reorder)); w.ue(unsigned(max_refs));
    return unit(0x67, w);
}

std::vector<uint8_t> Config::pps() const
{
    BitWriter w;
    w.ue(pps_id); w.ue(0); w.u(1, unsigned(cabac)); w.u(1, 0); w.ue(0);
    w.ue(unsigned(nref0 - 1)); w.ue(unsigned(nref1 - 1)); w.u(1, unsigned(weighted_pred)); w.u(2, unsigned(weighted_bipred));
    w.se(init_qp - 26); w.se(0); w.se(chroma_qp);
    w.u(1, unsigned(deblock_ctl)); w.u(1, unsigned(constrained_intra)); w.u(1, 0);
    w.u(1, unsigned(t8x8)); w.u(1, 0); w.se(chroma_qp);
    return unit(0x68, w);
}

std::vector<uint8_t> Config::headers() const
{
    if (!ready.empty()) return ready;
    std::vector<uint8_t> out;
    auto add = [&](const std::vector<uint8_t> &b) { out.insert(out.end(), {0, 0, 0, 1}); out.insert(out.end(), b.begin(), b.end()); };
    add(sps());
    if (!tables.empty()) { out.insert(out.end(), tables.begin(), tables.end()); return out; }
    add(pps());
    Config c = *this;
    for (uint32_t id : more_pps) { c.pps_id = id; add(c.pps()); }
    return out;
}

}
