// Reads the symbols of an HEVC slice without reconstructing anything, to test whether assumed
// parameter sets are right: only then does the slice end exactly on its last bit.
#include "uncorrupt.h"
#include "hevc_tables.h"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <thread>
#include <tuple>
#include <vector>

namespace {
enum { SAO_MERGE = 0, SAO_TYPE = 1, SPLIT_CU = 2, TQ_BYPASS = 5, SKIP = 6, QP_DELTA = 9, PRED_MODE = 12, PART_MODE = 13,
       PREV_INTRA = 17, CHROMA_MODE = 18, MERGE_FLAG = 20, MERGE_IDX = 21, INTER_IDC = 22, REF_L0 = 27, MVD_G0 = 31, MVD_G1 = 34,
       MVP = 35, ROOT_CBF = 36, SPLIT_TU = 37, CBF_LUMA = 40, CBF_C = 42, TSKIP = 47, LAST_X = 53, LAST_Y = 71, SIG_CG = 89,
       SIG = 93, G1 = 137, G2 = 161, NCTX = 179 };

const uint8_t LPS[64][4] = {
{128,176,208,240},{128,167,197,227},{128,158,187,216},{123,150,178,205},{116,142,169,195},{111,135,160,185},{105,128,152,175},{100,122,144,166},
{95,116,137,158},{90,110,130,150},{85,104,123,142},{81,99,117,135},{77,94,111,128},{73,89,105,122},{69,85,100,116},{66,80,95,110},
{62,76,90,104},{59,72,86,99},{56,69,81,94},{53,65,77,89},{51,62,73,85},{48,59,69,80},{46,56,66,76},{43,53,63,72},
{41,50,59,69},{39,48,56,65},{37,45,54,62},{35,43,51,59},{33,41,48,56},{32,39,46,53},{30,37,43,50},{29,35,41,48},
{27,33,39,45},{26,31,37,43},{24,30,35,41},{23,28,33,39},{22,27,32,37},{21,26,30,35},{20,24,29,33},{19,23,27,31},
{18,22,26,30},{17,21,25,28},{16,20,23,27},{15,19,22,25},{14,18,21,24},{14,17,20,23},{13,16,19,22},{12,15,18,21},
{12,14,17,20},{11,14,16,19},{11,13,15,18},{10,12,15,17},{10,12,14,16},{9,11,13,15},{9,11,12,14},{8,10,12,14},
{8,9,11,13},{7,9,11,12},{7,9,10,12},{7,8,10,11},{6,8,9,11},{6,7,9,10},{6,7,8,9},{2,2,2,2}};
const uint8_t NEXT_LPS[64] = {0,0,1,2,2,4,4,5,6,7,8,9,9,11,11,12,13,13,15,15,16,16,18,18,19,19,21,21,22,22,23,24,24,25,26,26,27,27,28,29,29,30,30,30,31,32,32,33,33,33,34,34,35,35,35,36,36,36,37,37,37,38,38,63};

struct Moves {                   // next state after the more (0) and the less (1) probable symbol, and how far a range has to be shifted
    uint8_t to[2][128], shift[64];
    Moves() {
        for (int s = 0; s < 128; s++) {
            int st = s >> 1;
            to[0][s] = (uint8_t)(st < 62 ? s + 2 : s);
            to[1][s] = (uint8_t)(NEXT_LPS[st] << 1 | (st ? s & 1 : !(s & 1)));
        }
        for (int i = 0; i < 64; i++) { shift[i] = 0; for (int v = i << 3 | 7; v < 256; v <<= 1) shift[i]++; }
    }
};
const Moves MOVES;

struct Scan {                    // positions in coding order, and the inverse
    uint8_t x[3][4][64], y[3][4][64], inv[3][4][8][8];
    Scan() {
        for (int l = 0; l < 4; l++) {
            int n = 1 << l, k = 0;
            for (int d = 0; d < 2 * n - 1; d++)          // up-right diagonal
                for (int yy = std::min(d, n - 1); yy >= 0 && d - yy < n; yy--) set(0, l, k++, d - yy, yy);
            for (k = 0; k < n * n; k++) set(1, l, k, k % n, k / n), set(2, l, k, k / n, k % n);
        }
    }
    void set(int s, int l, int k, int a, int b) { x[s][l][k] = (uint8_t)a; y[s][l][k] = (uint8_t)b; inv[s][l][b][a] = (uint8_t)k; }
};
const Scan SCAN;
const uint8_t CTX4[16] = {0,1,4,5,2,3,4,5,6,6,8,8,7,7,8,8};

struct Stop { int status; };

struct Parser {
    const uint8_t *d; int64_t end; const vr_hevc_params &p;
    int64_t pos = 0; uint32_t range = 0, offset = 0;
    uint8_t ctx[NCTX], saved[NCTX];                      // state << 1 | most probable symbol
    int bins = 0, bypasses = 0, ctus = 0;
    // expected and actual less-probable symbols per context; ones per kind of uncoded bit
    float dev[NCTX] = {}, var[NCTX] = {}; int ones[32] = {}, seen[32] = {};
    // what the neighbours above and to the left were, in units of 4 samples; older blocks never matter again
    struct Edge { uint8_t depth = 0, skip = 0, mode = 1; };
    std::vector<Edge> above; Edge left[16];
    bool qp_coded = false, bypass_cu = false, has_left = false, has_up = false; int cw, ch;
    // neighbours in other blocks only count when they belong to this slice
    bool left_ok(int x) const { return (x & ((1 << p.log2_ctb) - 1)) || has_left; }
    bool up_ok(int y) const { return (y & ((1 << p.log2_ctb) - 1)) || has_up; }

    Parser(const uint8_t *data, int n, const vr_hevc_params &q) : d(data), end((int64_t)n * 8), p(q) {
        above.resize((size_t)(p.width >> 2) + 32);
        cw = (p.width + (1 << p.log2_ctb) - 1) >> p.log2_ctb; ch = (p.height + (1 << p.log2_ctb) - 1) >> p.log2_ctb;
    }
    [[noreturn]] void bad() { throw Stop{VR_ILLEGAL}; }
    int bit() {
        if (pos >= end) { if (pos++ > end + 16) throw Stop{VR_OVERRUN}; return 0; }
        int b = d[pos >> 3] >> (7 - (pos & 7)) & 1; pos++; return b;
    }
    uint32_t bits(int n) {                               // n < 8
        if (pos + 40 > end) { uint32_t v = 0; while (n--) v = v << 1 | (uint32_t)bit(); return v; }
        const uint8_t *q = d + (pos >> 3);
        uint32_t v = (uint32_t)q[0] << 8 | q[1];
        v = (v << (pos & 7) & 0xffff) >> 1 >> (15 - n); pos += n; return v;
    }
    void start(int64_t at) { pos = at; range = 510; offset = 0; for (int i = 0; i < 9; i++) offset = offset << 1 | bit(); if (offset >= 510) bad(); }
    void init() {
        int t = p.slice_type == 2 ? 0 : p.slice_type == 1 ? (p.cabac_init_flag ? 2 : 1) : (p.cabac_init_flag ? 1 : 2);
        int qp = std::clamp(p.qp, 0, 51);
        for (int i = 0; i < NCTX; i++) {
            int v = HEVC_INIT[t][i], m = (v >> 4) * 5 - 45, n = ((v & 15) << 3) - 16, s = std::clamp(((m * qp) >> 4) + n, 1, 126);
            ctx[i] = (uint8_t)(s <= 63 ? (63 - s) << 1 : (s - 64) << 1 | 1);
        }
    }
    // Without branches where the data decides, because nothing can predict those.
    int dec(int c) {
        bins++;
        uint8_t &state = ctx[c]; const uint8_t s = state; uint32_t r = range, o = offset, l = LPS[s >> 1][r >> 6 & 3]; float q = (float)l / (float)r; r -= l;
        const uint32_t less = o >= r, mask = 0 - less;
        var[c] += q * (1 - q); dev[c] = dev[c] - q + (float)less;
        o -= r & mask; r = (r & ~mask) | (l & mask); state = MOVES.to[less][s];
        const int n = MOVES.shift[r >> 3]; range = r << n; offset = o << n | bits(n);
        return (int)((s & 1) ^ less);
    }
    int byp() { bypasses++; offset = offset << 1 | bits(1); uint32_t one = offset >= range; offset -= range & (0 - one); return (int)one; }
    int kind(int k, int v) { seen[k]++; ones[k] += v; return v; }   // remember what an uncoded bit was for
    int32_t signal() const {
        double x = 0;
        for (int i = 0; i < NCTX; i++) if (var[i] > 2) x += dev[i] * dev[i] / var[i] - 1;
        for (int i = 0; i < 32; i++) if (seen[i] > 8) { double e = ones[i] - seen[i] * .5; x += e * e / (seen[i] * .25) - 1; }
        return (int32_t)std::min(x * 16, 2e9);
    }
    int byps(int n) { int v = 0; while (n--) v = v << 1 | byp(); return v; }
    int term() {
        range -= 2;
        if (offset >= range) return 1;
        while (range < 256) { range <<= 1; offset = offset << 1 | bit(); }
        return 0;
    }
    // after a terminating symbol the last bit read is the stop bit; the rest of its byte must be zero
    int64_t stop_bit() const { return pos - 1; }
    void restart() {
        int64_t q = stop_bit();
        if (q >= end || !(d[q >> 3] >> (7 - (q & 7)) & 1)) bad();
        for (q++; q & 7; q++) if (q >= end || d[q >> 3] >> (7 - (q & 7)) & 1) bad();
        start(q);
    }

    // Rows coded separately have known sizes, so a right hypothesis meets its row end to the bit, whatever the width
    bool row_ends() {
        int64_t stop = (int64_t)p.row_end * 8;
        if (pos > stop + 8) throw Stop{VR_OVERRUN};
        if (pos + 16 < stop) return false;
        auto was = std::make_tuple(range, offset, pos); bool ok = false;
        if (term()) {
            int64_t q = stop_bit(); ok = q < std::min(stop, end) && q >= stop - 8 && (d[q >> 3] >> (7 - (q & 7)) & 1);
            for (q++; ok && q & 7; q++) ok = !(d[q >> 3] >> (7 - (q & 7)) & 1);
        }
        if (!ok) std::tie(range, offset, pos) = was;
        return ok;
    }

    void sao() {
        if (!p.sao_luma && !p.sao_chroma) return;
        if (has_left && dec(SAO_MERGE)) return;
        if (has_up && dec(SAO_MERGE)) return;
        int type = 0, cmax = (1 << (std::min(p.bit_depth, 10) - 5)) - 1;
        for (int c = 0; c < (p.chroma_format ? 3 : 1); c++) {
            if (!(c ? p.sao_chroma : p.sao_luma)) continue;
            if (c < 2) type = dec(SAO_TYPE) ? 1 + byp() : 0;
            if (!type) continue;
            int a[4];
            for (int &v : a) for (v = 0; v < cmax && byp();) v++;
            if (type == 1) { for (int v : a) if (v) byp(); byps(5); }
            else if (c != 2) byps(2);
        }
    }

    int remaining(int rice) {
        int pre = 0;
        while (kind(std::min(pre, 5) + 6 * std::min(rice, 3), byp())) if (++pre > 31) bad();
        if (pre <= 3) return (pre << rice) + byps(rice);
        if (pre - 3 + rice > 22) bad();
        return (((1 << (pre - 3)) + 3 - 1) << rice) + byps(pre - 3 + rice);
    }
    void residual(int log2, int scan, int c) {
        if (p.transform_skip && log2 == 2 && !bypass_cu) dec(TSKIP + !!c);
        int off = c ? 15 : 3 * (log2 - 2) + ((log2 - 1) >> 2), sh = c ? log2 - 2 : (log2 + 1) >> 2, mx = (log2 << 1) - 1, lx = 0, ly = 0;
        while (lx < mx && dec(LAST_X + off + (lx >> sh))) lx++;
        while (ly < mx && dec(LAST_Y + off + (ly >> sh))) ly++;
        if (lx > 3) lx = (1 << ((lx >> 1) - 1)) * (2 + (lx & 1)) + byps((lx >> 1) - 1);
        if (ly > 3) ly = (1 << ((ly >> 1) - 1)) * (2 + (ly & 1)) + byps((ly >> 1) - 1);
        if (scan == 2) std::swap(lx, ly);
        int cg = log2 - 2, w = 1 << cg;
        int last = SCAN.inv[scan][cg][ly >> 2][lx >> 2], lastpos = SCAN.inv[scan][2][ly & 3][lx & 3];
        uint8_t coded[9][9] = {}; int g1 = 1;
        for (int i = last; i >= 0; i--) {
            int xg = SCAN.x[scan][cg][i], yg = SCAN.y[scan][cg][i], right = xg + 1 < w ? coded[yg][xg + 1] : 0, below = yg + 1 < w ? coded[yg + 1][xg] : 0;
            bool infer = false;
            if (i < last && i > 0) { coded[yg][xg] = (uint8_t)dec(SIG_CG + (right || below) + (c ? 2 : 0)); infer = true; }
            else coded[yg][xg] = 1;
            if (!coded[yg][xg]) continue;
            int sig[16], n = 0, from = 15;
            if (i == last) { sig[n++] = lastpos; from = lastpos - 1; }
            for (int k = from; k >= 0; k--) {
                if (k == 0 && infer) { sig[n++] = 0; break; }
                int xp = SCAN.x[scan][2][k], yp = SCAN.y[scan][2][k], s;
                if (log2 == 2) s = CTX4[yp * 4 + xp];
                else if (!k && !i) s = 0;
                else {
                    int prev = right + 2 * below;
                    if (prev == 0) s = xp + yp == 0 ? 2 : xp + yp < 3 ? 1 : 0;
                    else if (prev == 1) s = yp == 0 ? 2 : yp == 1 ? 1 : 0;
                    else if (prev == 2) s = xp == 0 ? 2 : xp == 1 ? 1 : 0;
                    else s = 2;
                    if (!c) { if (i) s += 3; s += log2 == 3 ? (scan ? 15 : 9) : 21; }
                    else s += log2 == 3 ? 9 : 12;
                }
                if (dec(SIG + s + (c ? 27 : 0))) { sig[n++] = k; infer = false; }
            }
            if (!n) continue;
            int set = (i > 0 && !c) ? 2 : 0; if (i != last && g1 == 0) set++;
            g1 = 1; int lev[16], first = -1;
            for (int m = 0; m < n; m++) {
                lev[m] = 1;
                if (m >= 8) continue;
                int f = dec(G1 + (c ? 16 : 0) + set * 4 + g1); lev[m] += f;
                if (f) { g1 = 0; if (first < 0) first = m; } else if (g1 > 0 && g1 < 3) g1++;
            }
            if (first >= 0) lev[first] += dec(G2 + (c ? 4 : 0) + set);
            bool hide = p.sign_hiding && !bypass_cu && sig[0] - sig[n - 1] > 3;
            byps(n - hide);
            int rice = 0;
            for (int m = 0; m < n; m++) {
                int base = m >= 8 ? 1 : m == first ? 3 : 2;
                if (lev[m] != base) continue;
                int v = lev[m] + remaining(rice);
                if (v > 3 * (1 << rice)) rice = std::min(rice + 1, 4);
                if (v > 32768) bad();
            }
        }
    }

    void transform(int x0, int y0, int log2, int td, int blk, int maxd, bool intra, bool nxn, bool part2N, int pcb, int pcr, const int *lm, const int *cm) {
        if (td == 1) quarter = blk;
        int split;
        if (log2 <= p.log2_max_tb && log2 > p.log2_min_tb && td < maxd && !(nxn && td == 0)) split = dec(SPLIT_TU + 5 - log2);
        else split = log2 > p.log2_max_tb || (nxn && td == 0) || (p.depth_inter == 0 && !intra && !part2N && td == 0);
        int cf = p.chroma_format, cb = pcb, cr = pcr;        // bit 0 first, bit 1 second (4:2:2) chroma block
        if (cf && (log2 > 2 || cf == 3)) {
            bool two = cf == 2 && (!split || log2 == 3);
            if (pcb) { cb = dec(CBF_C + td); if (two) cb |= dec(CBF_C + td) << 1; } else cb = 0;
            if (pcr) { cr = dec(CBF_C + td); if (two) cr |= dec(CBF_C + td) << 1; } else cr = 0;
        }
        if (split) {
            int h = 1 << (log2 - 1);
            for (int i = 0; i < 4; i++) transform(x0 + (i & 1) * h, y0 + (i >> 1) * h, log2 - 1, td + 1, i, maxd, intra, nxn, part2N, cb, cr, lm, cm);
            return;
        }
        int luma = intra || td || cb || cr ? dec(CBF_LUMA + !td) : 1;
        if (!(luma || cb || cr)) return;
        if (p.cu_qp_delta && !qp_coded) {
            int v = 0; while (v < 5 && dec(QP_DELTA + (v > 0))) v++;
            if (v == 5) { int k = 0; while (byp()) { v += 1 << k; if (++k > 6) bad(); } v += byps(k); }
            int neg = v ? byp() : 0, half = (p.bit_depth - 8) * 3;
            if (v > (neg ? 26 : 25) + half) bad();
            qp_coded = true;
        }
        int m = intra ? lm[nxn ? quarter : 0] : 0, sl = 0, sc = 0;
        if (intra) {
            auto pick = [](int q) { return q >= 6 && q <= 14 ? 2 : q >= 22 && q <= 30 ? 1 : 0; };
            if (log2 == 2 || log2 == 3) sl = pick(m);
            if (log2 <= 3) sc = pick(cm[nxn && cf == 3 ? quarter : 0]);
        }
        if (luma) residual(log2, sl, 0);
        int lc = cf == 3 ? log2 : log2 - 1;
        if (cf && (log2 > 2 || cf == 3)) {
            for (int i = 0; i < (cf == 2 ? 2 : 1); i++) if (cb >> i & 1) residual(lc, sc, 1);
            for (int i = 0; i < (cf == 2 ? 2 : 1); i++) if (cr >> i & 1) residual(lc, sc, 2);
        } else if (cf && blk == 3) {
            for (int i = 0; i < (cf == 2 ? 2 : 1); i++) if (cb >> i & 1) residual(2, sc, 1);
            for (int i = 0; i < (cf == 2 ? 2 : 1); i++) if (cr >> i & 1) residual(2, sc, 2);
        }
    }
    int quarter = 0;                                     // which of four intra partitions is being coded

    void mvd() {
        int x = dec(MVD_G0), y = dec(MVD_G0); if (x) x += dec(MVD_G1); if (y) y += dec(MVD_G1);
        for (int v : {x, y}) { if (v == 2) { int k = 1; while (kind(26 + std::min(k, 3), byp())) if (++k > 15) bad(); byps(k); } if (v) byp(); }
    }
    bool prediction(int w, int h, int cd, bool skipped) {
        bool merge = skipped || dec(MERGE_FLAG);
        if (merge) { if (p.max_merge > 1 && dec(MERGE_IDX)) for (int i = 1; i < p.max_merge - 1 && byp();) i++; return true; }
        int idc = 0;                                     // 0 list 0, 1 list 1, 2 both
        if (p.slice_type == 0) idc = (w + h != 12 && dec(INTER_IDC + cd)) ? 2 : dec(INTER_IDC + 4);
        for (int l = 0; l < 2; l++) {
            if (idc != 2 && idc != l) continue;
            int n = l ? p.nref1 : p.nref0, i = 0, mx = n - 1;
            while (i < std::min(mx, 2) && dec(REF_L0 + i)) i++;
            if (i == 2) while (i < mx && byp()) i++;
            if (!(l && idc == 2 && p.mvd_l1_zero)) mvd();
            dec(MVP);
        }
        return false;
    }

    void unit(int x0, int y0, int log2, int cd) {
        int size = 1 << log2;
        bypass_cu = p.transquant_bypass && dec(TQ_BYPASS);
        bool intra = true, sk = false;
        if (p.slice_type != 2) {
            int c = (left_ok(x0) && left[y0 >> 2 & 15].skip) + (up_ok(y0) && above[x0 >> 2].skip);
            sk = dec(SKIP + c);
        }
        for (int j = 0; j < size >> 2; j++) for (Edge *e : {&above[(x0 >> 2) + j], &left[(y0 >> 2 & 15) + j]}) e->depth = (uint8_t)cd, e->skip = (uint8_t)sk;
        auto setmode = [&](int x, int y, int n, int v) { for (int j = 0; j < std::max(1, n >> 2); j++) above[(x >> 2) + j].mode = left[(y >> 2 & 15) + j].mode = (uint8_t)v; };
        if (sk) { prediction(size, size, cd, true); setmode(x0, y0, size, 1); return; }
        if (p.slice_type != 2) intra = dec(PRED_MODE);
        int pm = 0;                                      // 0 whole, 1 2NxN, 2 Nx2N, 3 NxN, 4.. asymmetric
        if (!intra || log2 == p.log2_min_cb) {
            if (dec(PART_MODE)) pm = 0;
            else if (log2 == p.log2_min_cb) {
                if (intra) pm = 3;
                else if (dec(PART_MODE + 1)) pm = 1;
                else if (log2 == 3) pm = 2;
                else pm = dec(PART_MODE + 2) ? 2 : 3;
            } else {
                bool hor = dec(PART_MODE + 1);
                if (!p.amp || dec(PART_MODE + 3)) pm = hor ? 1 : 2;
                else pm = (hor ? 4 : 6) + byp();
            }
        }
        int lm[4] = {1, 1, 1, 1}, cm[4] = {1, 1, 1, 1}; bool merged = false;
        if (intra) {
            if (!pm && p.pcm && log2 >= p.pcm_log2_min && log2 <= p.pcm_log2_max && term()) {
                int64_t q = (pos + 5) & ~(int64_t)7;
                int c = p.chroma_format; int64_t s = (int64_t)size * size;
                q += s * p.pcm_bits_luma + (c == 0 ? 0 : c == 1 ? s / 2 : c == 2 ? s : 2 * s) * p.pcm_bits_chroma;
                if (q > end) throw Stop{VR_OVERRUN};
                start(q); setmode(x0, y0, size, 1); return;
            }
            int side = pm ? 2 : 1, pb = size / side, prev[4];
            for (int i = 0; i < side * side; i++) prev[i] = dec(PREV_INTRA);
            for (int i = 0; i < side * side; i++) {
                int x = x0 + (i & 1) * pb, y = y0 + (i >> 1) * pb, idx = 0;
                if (prev[i]) { while (idx < 2 && kind(24 + idx, byp())) idx++; } else idx = byps(5);
                int a = left_ok(x) ? left[y >> 2 & 15].mode : 1;
                int b = (y & ((1 << p.log2_ctb) - 1)) ? above[x >> 2].mode : 1, c[3];
                if (a == b) { if (a < 2) c[0] = 0, c[1] = 1, c[2] = 26; else c[0] = a, c[1] = 2 + ((a + 29) & 31), c[2] = 2 + ((a - 1) & 31); }
                else { c[0] = a; c[1] = b; c[2] = a && b ? 0 : a != 1 && b != 1 ? 1 : 26; }
                int v;
                if (prev[i]) v = c[idx]; else { std::sort(c, c + 3); v = idx; for (int k : c) if (v >= k) v++; }
                lm[i] = v; setmode(x, y, pb, v);
            }
            static const uint8_t T[4] = {0, 26, 10, 1};
            static const uint8_t T422[35] = {0,1,2,2,2,2,3,5,7,8,10,11,13,15,16,18,19,20,21,22,23,23,24,24,25,25,26,27,27,28,28,29,29,30,31};
            for (int i = 0; i < (p.chroma_format == 3 ? side * side : p.chroma_format ? 1 : 0); i++) {
                int k = dec(CHROMA_MODE) ? byps(2) : 4, v = k == 4 ? lm[i] : T[k] == lm[i] ? 34 : T[k];
                cm[i] = p.chroma_format == 2 ? T422[v] : v;
            }
        } else {
            setmode(x0, y0, size, 1);
            int h = size / 2, q = size / 4;
            switch (pm) {
            case 0: merged = prediction(size, size, cd, false); break;
            case 1: prediction(size, h, cd, false); prediction(size, h, cd, false); break;
            case 2: prediction(h, size, cd, false); prediction(h, size, cd, false); break;
            case 3: for (int i = 0; i < 4; i++) prediction(h, h, cd, false); break;
            case 4: case 5: prediction(size, q, cd, false); prediction(size, size - q, cd, false); break;
            default: prediction(q, size, cd, false); prediction(size - q, size, cd, false);
            }
        }
        if (!intra && !(pm == 0 && merged) && !dec(ROOT_CBF)) return;
        transform(x0, y0, log2, 0, 0, intra ? p.depth_intra + (pm == 3) : p.depth_inter, intra, intra && pm == 3, pm == 0, 1, 1, lm, cm);
    }
    void tree(int x0, int y0, int log2, int cd) {
        int s = 1 << log2, split;
        if (x0 + s <= p.width && y0 + s <= p.height && log2 > p.log2_min_cb) {
            int c = (left_ok(x0) && left[y0 >> 2 & 15].depth > cd) + (up_ok(y0) && above[x0 >> 2].depth > cd);
            split = dec(SPLIT_CU + c);
        } else split = log2 > p.log2_min_cb;
        if (p.cu_qp_delta && log2 >= p.log2_ctb - p.qp_delta_depth) qp_coded = false;
        if (!split) { unit(x0, y0, log2, cd); return; }
        int h = s >> 1;
        for (int i = 0; i < 4; i++) { int x = x0 + (i & 1) * h, y = y0 + (i >> 1) * h; if (x < p.width && y < p.height) tree(x, y, log2 - 1, cd + 1); }
    }
    int run() {
        init(); start((int64_t)p.start * 8);
        for (int a = p.first_ctu;; a++) {
            if (a >= cw * ch) return VR_PICTURE_FULL;
            if (p.max_ctus && ctus >= p.max_ctus) return VR_LIMIT;
            int rx = a % cw, ry = a / cw;
            if (p.wpp && rx == 0 && a != p.first_ctu) { if (a - cw + (cw > 1) >= p.first_ctu) memcpy(ctx, saved, NCTX); else init(); }
            has_left = rx > 0 && a - 1 >= p.first_ctu; has_up = ry > 0 && a - cw >= p.first_ctu;
            sao(); tree(rx << p.log2_ctb, ry << p.log2_ctb, p.log2_ctb, 0);
            int e = term(); ctus++;
            if (p.wpp && (rx == 1 || cw == 1)) memcpy(saved, ctx, NCTX);
            if (e) return VR_END;
            if (p.row_end && row_ends()) return VR_END;
            if (p.wpp && rx == cw - 1) { if (!term()) bad(); restart(); }
        }
    }
};
}

VR_API void vr_hevc_parse(const uint8_t *rbsp, int32_t size, const vr_hevc_params *p, int32_t count, vr_hevc_result *out, int32_t threads) {
    int64_t total = (int64_t)size * 8;              // a unit may be as large as the file
    while (total > 0 && !(rbsp[(total - 1) >> 3] >> (7 - ((total - 1) & 7)) & 1)) total--;
    std::atomic<int> next{0};
    auto work = [&] {
        for (int i; (i = next++) < count;) {
            Parser s(rbsp, size, p[i]); int st;
            try { st = s.run(); } catch (const Stop &e) { st = e.status; }
            out[i] = {s.ctus, st, (int32_t)s.stop_bit(), (int32_t)(total - 1), s.bins, s.bypasses, s.signal()};
        }
    };
    std::vector<std::thread> t;
    for (int i = 1; i < std::min(threads, count); i++) t.emplace_back(work);
    work();
    for (auto &x : t) x.join();
}
