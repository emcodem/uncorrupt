#include "tracks.h"
#include "pcm.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstring>
#include <numeric>

namespace uncorrupt {
namespace {

using Complex = std::complex<float>;
constexpr size_t N = 1024, BINS = 257, MOST = 8;      // samples looked at, spectrum kept, tracks
constexpr double SAME = .1;                     // what likeness counts for against following
constexpr int BANDS[] = {3, 7, 12, 18, 26, 36, 50, 70, 100, 140, 200, 280, 400}, ENV = 12, WIDE[] = {1, 9, 17, 33, 65, 129, 257};

struct Block {                                  // what is never divided further: an AAC frame, or a stretch of raw samples
    size_t gap, place;                          // place: the first gap of those that belong together, see places()
    uint64_t begin, end;
    int channels;
};

// How a block starts and ends. in: what it adds to the sound where it meets the one before, out: the one after. Only with the right
// neighbour do the two make clean sound: the halves of AAC frames are folded and unfold only together, raw samples go on without a step.
struct Look {
    int channels = 0;
    int first = 0, last = 0;                    // AAC: whether a long block may come before, and after
    bool known = false;
    std::array<Complex, BINS> in{}, out{};
    std::array<float, ENV> level_in{}, level_out{};
    std::array<float, std::size(WIDE) - 1> sum_in{}, sum_out{};
};

void transform(std::array<Complex, N> &x)
{
    static const std::vector<Complex> turn = [] {
        std::vector<Complex> t(N / 2);
        for (size_t i = 0; i < N / 2; ++i) t[i] = std::polar(1.f, float(-2 * 3.14159265358979 * double(i) / double(N)));
        return t;
    }();
    for (size_t i = 1, j = 0; i < N; ++i) {
        size_t bit = N / 2;
        for (; j & bit; bit /= 2) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(x[i], x[j]);
    }
    for (size_t n = 1; n < N; n *= 2)
        for (size_t i = 0; i < N; i += 2 * n)
            for (size_t k = 0; k < n; ++k) {
                const Complex a = x[i + k], w = turn[k * (N / 2 / n)], b = x[i + k + n];
                const Complex v(b.real() * w.real() - b.imag() * w.imag(), b.real() * w.imag() + b.imag() * w.real());
                x[i + k] = a + v; x[i + k + n] = a - v;
            }
}

// pair: samples of the start as real, of the end as imaginary part
void look(Look &l, std::array<Complex, N> &pair)
{
    transform(pair);
    std::array<Complex, 402> a, b;
    for (size_t k = 0; k < a.size(); ++k) {
        const Complex x = pair[k], y = std::conj(pair[(N - k) % N]);
        a[k] = .5f * (x + y); b[k] = Complex(0, -.5f) * (x - y);
    }
    for (size_t e = 0; e < ENV; ++e) {
        float p = 0, q = 0;
        for (int k = BANDS[e]; k < BANDS[e + 1]; ++k) p += std::norm(a[size_t(k)]), q += std::norm(b[size_t(k)]);
        const float n = float(BANDS[e + 1] - BANDS[e]);
        l.level_in[e] = std::log2(p / n + 1e-7f); l.level_out[e] = std::log2(q / n + 1e-7f);
    }
    std::copy_n(a.begin(), BINS, l.in.begin()); std::copy_n(b.begin(), BINS, l.out.begin());
    for (size_t e = 0; e + 1 < std::size(WIDE); ++e)
        for (int k = WIDE[e]; k < WIDE[e + 1]; ++k) l.sum_in[e] += std::norm(a[size_t(k)]), l.sum_out[e] += std::norm(b[size_t(k)]);
    l.known = true;
}

// How much two blocks show the same moment, as two microphones or copies do: how surprising their likeness is. A single tone is
// always like itself, so what counts is how many parts of the spectrum have a say.
float alike(const Look &a, const Look &b)
{
    float r = 0;
    if (!a.known || !b.known) return r;
    auto half = [&](const auto &x, const auto &y, float power, int from, int to) {
        float both = 0, sum = 0, square = 1e-20f;
        for (size_t i = size_t(from); i < size_t(to); ++i) {
            both += x[i].real() * y[i].real() + x[i].imag() * y[i].imag();
            const float p = std::norm(x[i]) * std::norm(y[i]);
            square += p; sum += std::sqrt(p);
        }
        const float parts = sum * sum / square;
        r -= std::max(0.f, .5f * (parts - 3)) * std::log(1 - std::min(.98f, both * both / (power + 1e-9f)));
    };
    for (size_t e = 0; e + 1 < std::size(WIDE); ++e) half(a.in, b.in, a.sum_in[e] * b.sum_in[e], WIDE[e], WIDE[e + 1]), half(a.out, b.out, a.sum_out[e] * b.sum_out[e], WIDE[e], WIDE[e + 1]);
    return std::min(r, 60.f);
}

// How badly b goes on where a ends: the loudness of each part of the spectrum, how clean the tones are across the seam, and what AAC
// allows. The weights come from comparing right and wrong neighbours in recordings.
float follow(const Look &a, const Look &b)
{
    if (a.channels != b.channels) return 12;
    if (!a.known || !b.known) return 3;
    float level = 0, clean = 0, floor = -99;    // what lies far below the rest is the skirt of a tone, or left out by the encoder at times
    for (size_t e = 0; e < ENV; ++e) floor = std::max({floor, a.level_out[e] - 10, b.level_in[e] - 10});
    for (size_t e = 0; e < ENV; ++e) level += std::min(6.f, std::fabs(std::max(floor, a.level_out[e]) - std::max(floor, b.level_in[e])));
    std::array<Complex, 134> s;
    for (size_t k = 0; k < s.size(); ++k) s[k] = a.out[k] + b.in[k];
    for (size_t k = 4; k < 132; k += 16) {
        float sum = 1e-6f, square = 1e-12f;
        for (size_t i = k; i < k + 16; ++i) {
            const float v = std::norm(.5f * s[i] - .25f * (s[i - 1] + s[i + 1]));      // seen through a smooth window
            sum += std::sqrt(v); square += v;
        }
        clean += .5f * std::log(square * 16) - std::log(sum);
    }
    return level / ENV - 7 * clean / 8 + (a.last != b.first ? 8 : 0);
}

struct Lead { bool shape = false; int first = 0, last = 0; };
Lead lead(media::Bytes b, int channels)
{
    auto bit = [&](size_t i) { return i / 8 < b.size() ? b[i / 8] >> (7 - i % 8) & 1 : 0; };
    const size_t p = channels == 1 ? 15 : bit(7) ? 8 : 16;
    const int kind = bit(p + 1) * 2 + bit(p + 2);
    return {bit(p + 3) != 0, kind == 2 || kind == 3, kind == 1 || kind == 2};
}

// Frames with nothing in them clear the decoder's memory, so that each one is heard on its own.
struct Ear {
    media::Aac dec;
    int channels;
    int shape = -1;
    Ear(int rate, int channels) : dec(rate, channels), channels(channels) {}
    std::vector<media::Sound> nothing(bool s)
    {
        const uint8_t mono[4] = {0, 0, uint8_t(s ? 0x20 : 0), 7}, stereo[7] = {0x20, 0, uint8_t(s ? 0x10 : 0), 0, 0, uint8_t(s ? 0x40 : 0), 0x0e};
        shape = s;
        return dec.feed(channels == 1 ? media::Bytes(mono) : media::Bytes(stereo)).frames;
    }
    Look hear(media::Bytes b)
    {
        Look l;
        l.channels = channels;
        const Lead h = lead(b, channels);
        l.first = h.first; l.last = h.last;
        if (shape != int(h.shape)) nothing(h.shape);
        std::array<Complex, N> x{};
        const auto in = dec.feed(b).frames;
        const auto out = nothing(h.shape);
        if (in.size() != 1 || out.size() != 1 || in[0].rows.size() != size_t(channels) || in[0].rows[0].size() != N || out[0].rows.size() != size_t(channels) || out[0].rows[0].size() != N) { shape = -1; return l; }
        for (int c = 0; c < channels; ++c) for (size_t i = 0; i < N; ++i) x[i] += Complex(in[0].rows[size_t(c)][i], out[0].rows[size_t(c)][i]) / float(channels);
        look(l, x);
        return l;
    }
};

// How the tracks take turns: with each block, once in each gap, or gap by gap.
enum class Turn { block, part, gap };

// Sound that looks like a picture by chance tears a gap in two and is missing there. It may count as one. The
// tracks take their turns from pictures to pictures, so gaps with far fewer between them than usual are one place, torn at a seam.
std::vector<size_t> places(size_t gaps, std::span<const size_t> pictures)
{
    std::vector<size_t> p(gaps);
    std::iota(p.begin(), p.end(), size_t(0));
    std::vector<size_t> steps;
    if (pictures.size() == gaps) for (size_t g = 1; g < gaps; ++g) if (pictures[g] > pictures[g - 1]) steps.push_back(pictures[g] - pictures[g - 1]);
    if (steps.empty()) return p;
    std::nth_element(steps.begin(), steps.begin() + ptrdiff_t(steps.size() / 2), steps.end());
    for (size_t g = 1; g < gaps; ++g) if ((pictures[g] - pictures[g - 1]) * 4 < steps[steps.size() / 2]) p[g] = p[g - 1];
    return p;
}

std::vector<size_t> sizes(std::span<const Block> blocks, size_t Block::*in)      // blocks in each gap or place
{
    std::vector<size_t> n;
    for (size_t i = 0; i < blocks.size(); ++i) {
        if (!i || blocks[i].*in != blocks[i - 1].*in) n.push_back(0);
        ++n.back();
    }
    return n;
}

// Goes through the blocks in file order and gives each one its track. The turns are known, but not where something is missing: there
// the sound itself has to tell. Few ideas are kept at a time; those that meet in the same state become one.
class Paths {
public:
    Paths(int n, Turn turn, bool level, size_t usual) : n(uint32_t(n)), turn(turn), level(level), usual(uint32_t(usual)) {}
    std::vector<uint8_t> tracks;                // of the blocks that are decided

    void add(std::span<const Block> blocks, std::span<const Look> more)
    {
        looks.insert(looks.end(), more.begin(), more.end());
        const auto in = turn == Turn::gap ? &Block::gap : &Block::place;
        const std::vector<size_t> size = sizes(blocks, in);
        for (size_t i = 0, g = 0, k = 0; i < blocks.size(); ++i, ++k) {
            if (k == size[g]) ++g, k = 0;
            const Block &b = blocks[i];
            if (!k) last_torn = torn, torn = turn != Turn::gap && blocks[i + size[g] - 1].gap != b.gap && (turn == Turn::part || size[g] % n);      // raw blocks that are all there need no guess
            step(!k && count && b.*in != last.*in, k && torn && b.gap != last.gap, size[g]);
            last = b;
        }
        decide(REACH);
        if (looks.size() > REACH) looks.erase(looks.begin(), looks.end() - REACH);
        seen = looks.size();
    }
    void finish() { decide(0); }

private:
    static constexpr size_t KEEP = 48, REACH = 1024;
    static constexpr double BREAK = 16;         // for a turn out of order: some places sound better the wrong way, so it takes more than one of them
    struct State {
        double cost = 0;
        uint32_t track = 0, run = 0, from = 0;  // blocks so far in this turn; the state it comes from
        std::array<int64_t, MOST> last;         // latest block of each track
    };
    struct Step { uint32_t from; uint8_t track; };
    const uint32_t n;
    const Turn turn;
    const bool level;                           // each gap starts with the first track
    int64_t count = 0;                          // blocks so far
    bool torn = false, last_torn = false, last_whole = true;      // of this gap or place; of the one before
    uint32_t usual;                             // share of a track in the latest one that was whole
    uint32_t low = 0, last_low = 0;             // the least that a track has of this one, and of the one before
    int64_t loss = -1;                          // the block before which something is known to be missing
    bool short_start = false, lossy = false;    // lossy: that is the only place in this gap or place
    Block last{};
    size_t seen = 0;                            // how many of the looks belong to them
    std::vector<Look> looks;                    // the latest ones
    std::vector<State> now, next;
    std::vector<std::vector<Step>> steps;       // not decided yet

    void step(bool fresh, bool seam, size_t size)      // fresh: first in its gap or place, which holds that many
    {
        const int64_t i = count;
        const Look &me = looks[seen];
        std::vector<std::pair<int64_t, float>> links;
        auto link = [&](int64_t a) {            // several paths ask for the same
            for (const auto &x : links) if (x.first == a) return x.second;
            const Look *l = i - a <= int64_t(seen) ? &looks[seen - size_t(i - a)] : nullptr;
            links.emplace_back(a, l ? follow(*l, me) + float(SAME) * alike(*l, me) : 3);
            return links.back().second;
        };
        next.clear();
        if (now.empty()) for (uint32_t t = 0; t < n; ++t) {
            State s;
            s.last.fill(-1);
            s.last[t] = i; s.track = t; s.run = 1; s.cost = t * (level && size % n == 0 && !torn && (turn != Turn::part || size / n + 1 >= usual) ? 4 : .01);
            next.push_back(s);
        }
        const uint32_t each = uint32_t(size / n);
        if (fresh || !count) short_start = !count && turn == Turn::part && each + 1 < usual;      // a file that starts in the middle
        const bool whole = size % n == 0 && !torn && !short_start;      // else something is missing, and the shares need not be equal
        if (whole) usual = each;
        // Frames get lost, but none are added. Where few are missing the shares are known nearly to the frame.
        if (fresh) last_low = low;
        if (fresh || !count) low = turn == Turn::part && !whole ? uint32_t(std::max<int64_t>(0, int64_t(size) - int64_t(n - 1) * usual - 1)) : 0;
        if (!count) lossy = !whole, loss = 0;
        for (uint32_t k = 0; k < now.size(); ++k)
            for (uint32_t t = 0; t < n; ++t) {
                State s = now[k];
                const bool stay = t == s.track;
                const bool next_up = t == (s.track + 1) % n;
                if ((fresh || !stay) && !seam && lossy && usual && turn == Turn::part && i - s.run > loss) s.cost += std::min(BREAK, std::fabs(double(s.run) - usual));      // a turn that lost nothing
                else if (stay && !fresh ? low && s.run > usual : s.run < (fresh ? last_low : low)) s.cost += 2 * (stay && !fresh ? 1 : std::min(8u, (fresh ? last_low : low) - s.run));
                if (seam) s.cost += turn == Turn::part ? stay ? 0 : next_up ? 1 : level && t < s.track ? BREAK : 4 : 2;      // whose turn it is after a loss is open
                else {
                    if (!stay && !next_up) s.cost += fresh && level && !t && !last_whole && !last_torn ? 4 : BREAK;      // what is missing at a seam is not missing at the end
                    if (turn == Turn::block ? stay : turn == Turn::gap ? stay == fresh : fresh ? stay : whole && stay != (s.run < each)) s.cost += BREAK;
                    else if (turn == Turn::part && !whole && !fresh && !stay) s.cost += 1;
                    if (turn == Turn::part && level && !fresh && t < s.track) s.cost += BREAK;      // one turn each
                }
                if (fresh && level && t) s.cost += whole ? 4 : 1;
                s.run = stay && !fresh ? s.run + 1 : 1;
                s.from = k; s.track = t;
                s.cost += link(s.last[t] < 0 ? i - 1 : s.last[t]);
                s.last[t] = i;
                next.push_back(s);
            }
        std::stable_sort(next.begin(), next.end(), [](const State &x, const State &y) { return x.cost < y.cost; });
        now.clear();
        for (const State &s : next) {
            if (now.size() == KEEP) break;
            if (std::none_of(now.begin(), now.end(), [&](const State &k) { return k.track == s.track && k.run == s.run && k.last == s.last; })) now.push_back(s);
        }
        last_whole = whole;
        if (fresh) lossy = torn, loss = -1;
        if (seam) loss = i;
        const double least = now[0].cost;
        steps.emplace_back();
        for (State &s : now) s.cost -= least, steps.back().push_back({s.from, uint8_t(s.track)});
        ++count; ++seen;
    }

    void decide(size_t open)                    // all but the latest blocks
    {
        if (steps.size() <= open) return;
        const size_t done = steps.size() - open, from = tracks.size();
        tracks.resize(from + done);
        uint32_t k = 0;
        for (size_t i = steps.size(); i--; k = steps[i][k].from) if (i < done) tracks[from + i] = steps[i][k].track;
        steps.erase(steps.begin(), steps.begin() + ptrdiff_t(done));
    }
};

using Seats = std::vector<std::vector<std::array<int64_t, MOST>>>;      // blocks by round, place in the turn and track; -1: none

// What speaks for so many tracks, round by round: how much better each block follows the one before in its own track than the one
// before it in the file, and how much more the tracks show the same moment within a round than from one round to the next.
struct Proof {
    double sum = 0, square = 0, follow = 0;     // follow: the first part of the sum
    size_t rounds = 0, joints = 0;              // joints: places where one track stops and another goes on
    void add(double x) { sum += x; square += x * x; ++rounds; }
    Proof &operator+=(const Proof &o) { sum += o.sum; square += o.square; follow += o.follow; rounds += o.rounds; joints += o.joints; return *this; }
    double chance() const { const double r = double(rounds); return rounds < 4 ? 1e9 : std::sqrt(std::max(0., square - sum * sum / r) * r / (r - 1)); }
    double least(double k) const { return (sum - k * chance()) / double(std::max<size_t>(1, joints)); }      // for each joint, if chance was that kind
};

Proof weigh(std::span<const Block> blocks, std::span<const Look> looks, int tracks, Turn turn, Seats *best_seats = nullptr)
{
    const size_t m = blocks.size(), n = size_t(tracks);
    const std::vector<size_t> size = sizes(blocks, turn == Turn::gap ? &Block::gap : &Block::place);
    std::vector<float> before(m);
    for (size_t i = 1; i < m; ++i) before[i] = follow(looks[i - 1], looks[i]);
    auto like = [&](int64_t a, int64_t b) { return alike(looks[size_t(a)], looks[size_t(b)]); };
    Proof best;
    for (size_t first = 0; first < (turn == Turn::part ? 1 : turn == Turn::gap ? n : n + 1); ++first) {      // whose turn it is at the start
        const bool anew = turn == Turn::block && first == n;      // or the first track's at each place, so that a loss does no harm to the rest
        // The tracks have equal shares. Where they have not, something is missing, which should not be the rule.
        std::vector<uint8_t> whole(size.size(), 1);
        for (size_t g = 0; g < size.size(); ++g) {
            if (turn == Turn::part || anew) whole[g] = size[g] % n == 0;
            if (turn == Turn::gap) for (size_t k = (g + first) / n * n; k < (g + first) / n * n + n; ++k) if (k >= first && k - first < size.size() && size[k - first] != size[g]) whole[g] = 0;
        }
        if (size_t(std::count(whole.begin(), whole.end(), 1)) * (anew ? 3 : 2) < size.size()) continue;
        Proof p;
        Seats seats;
        std::vector<double> gain;
        std::array<int64_t, MOST> last, none;
        last.fill(-1); none.fill(-1);
        for (size_t i = 0, g = 0, nth = 0, lost = 0; i < m; ++i, ++nth) {
            if (nth == size[g]) ++g, nth = 0;
            if (!whole[g]) { last.fill(-1); ++lost; continue; }
            const size_t k = anew ? i - lost : (turn == Turn::block ? i : g) + first, each = size[g] / n;
            const size_t t = turn == Turn::part ? nth / each : k % n, round = turn == Turn::part ? k : k / n, place = turn == Turn::block ? 0 : turn == Turn::gap ? nth : nth % each;
            if (seats.size() <= round) seats.resize(round + 1), gain.resize(round + 1);
            if (last[t] >= 0 && last[t] != int64_t(i) - 1) ++p.joints, gain[round] += before[i] - follow(looks[size_t(last[t])], looks[i]);
            last[t] = int64_t(i);
            if (seats[round].size() <= place) seats[round].resize(place + 1, none);
            seats[round][place][t] = int64_t(i);
        }
        p.follow = std::accumulate(gain.begin(), gain.end(), 0.);
        for (size_t r = 1; r < seats.size(); ++r) {
            for (size_t t = 1; t < n; ++t) {
                double sum = 0;
                int many = 0;
                for (size_t k = 0; k < std::min(seats[r].size(), seats[r - 1].size()); ++k) {
                    const auto &s = seats[r][k], &o = seats[r - 1][k];
                    if (s[0] < 0 || s[t] < 0 || s[t - 1] < 0 || o[n - 1] < 0 || o[t] < 0 || s[t] - s[t - 1] != s[0] - o[n - 1]) continue;
                    // tones are alike at some distances whatever the track, and music that goes on is always a little
                    sum += like(s[t - 1], s[t]) - std::max(like(o[n - 1], s[0]), like(o[t], s[t])); ++many;
                }
                if (many) gain[r] += SAME * sum / many;
            }
            p.add(gain[r]);                     // the first round has nothing before it
        }
        if (!best.rounds || p.sum > best.sum) { best = p; if (best_seats) *best_seats = std::move(seats); }
    }
    return best;
}

struct Plan {                                   // how raw sound is cut: blocks of one size, or each gap in equal parts
    uint64_t size = 0;
    int parts = 1;
};

struct Part { std::vector<Block> blocks; std::vector<Look> looks; };

class Divider {
public:
    Divider(Work &w, const media::Gaps &gaps, const media::Places &found, std::span<const size_t> pictures) : w(w), gaps(gaps), found(found), raw(pcm_format(found.codec)), place(places(gaps.sizes.size(), pictures))
    {
        const auto &r = found.runs;
        for (size_t i = 0; i < r.size(); ++i) if (!i || raw || r[i].gap != r[i - 1].gap || r[i].end - r[groups.back()].begin > 1 << 20) groups.push_back(i);
        groups.push_back(r.size());
    }

    size_t size() const { return groups.size() - 1; }      // groups of runs, each in one gap

    bool torn(size_t gap) const { return place[gap] != gap || (gap + 1 < place.size() && place[gap + 1] == gap); }

    size_t end(size_t from, size_t step) const  // so that no place is cut, unless it is huge
    {
        size_t to = std::min(size(), from + step);
        while (to < size() && to - from < 4 * step && place_of(to) == place_of(to - 1)) ++to;
        return to;
    }

    Part cut(size_t from, size_t to, Plan plan, size_t most) { return raw ? cut_raw(from, to, plan) : cut_aac(from, to, most); }

    // AAC frames, also those of the other number of channels, which the search left out.
    Part cut_aac(size_t from, size_t to, size_t most)
    {
        struct Piece { std::vector<uint8_t> data; uint64_t begin, end; };
        std::vector<Piece> in;
        const auto &runs = found.runs;
        for (size_t i = from; i < to; ++i) {
            const size_t a = groups[i], b = groups[i + 1], g = runs[a].gap;
            Piece x{{}, a && runs[a - 1].gap == g ? runs[a - 1].end : 0, b < runs.size() && runs[b].gap == g ? runs[b].begin : gaps.sizes[g]};
            if (runs[a].begin - x.begin > 1 << 16) x.begin = runs[a].begin;
            if (x.end - runs[b - 1].end > 1 << 16) x.end = runs[b - 1].end;
            x.data.resize(size_t(x.end - x.begin));
            gaps.read(g, x.begin, x.data);
            in.push_back(std::move(x));
        }
        constexpr size_t JOB = 16;              // fixed, so that the number of threads changes nothing
        std::vector<Part> out((in.size() + JOB - 1) / JOB);
        w.each(out.size(), [&](size_t j) {
            const int main = found.channels, other = main == 1 ? 2 : 1;
            media::Aac dec(found.rates[0], main), dec2(found.rates[0], other);
            Ear ear(found.rates[0], main), ear2(found.rates[0], other);
            for (size_t i = j * JOB; i < std::min(in.size(), (j + 1) * JOB); ++i) {
                const Piece &x = in[i];
                const size_t a = groups[from + i], b = groups[from + i + 1], g = runs[a].gap, full = most > ~size_t(0) - out[j].blocks.size() ? most : out[j].blocks.size() + most;
                auto bytes = [&](uint64_t p, uint64_t q) { return media::Bytes(x.data).subspan(size_t(p - x.begin), size_t(q - p)); };
                auto add = [&](uint64_t p, uint64_t q) {
                    if (out[j].blocks.size() >= full) return;
                    const int ch = x.data[size_t(p - x.begin)] >> 5 == 1 ? 2 : 1;      // the decoder takes one for the other
                    out[j].blocks.push_back({g, place[g], p, q, ch});
                    out[j].looks.push_back((ch == main ? ear : ear2).hear(bytes(p, q)));
                };
                auto hole = [&](uint64_t p, uint64_t q) {
                    std::vector<std::pair<uint64_t, uint64_t>> got;
                    for (size_t n; p < q && (bytes(p, q)[0] & 0xfe) == (other == 1 ? 0 : 0x20) && (n = dec2.length(bytes(p, q), 0, 4)) != 0; p += n) got.push_back({p, p + n});
                    if (p == q) for (const auto &h : got) add(h.first, h.second);
                };
                uint64_t p = x.begin;
                for (size_t r = a; r < b && out[j].blocks.size() < full; ++r) {
                    if (runs[r].begin > p) hole(p, runs[r].begin);
                    p = runs[r].begin;
                    size_t n;
                    for (int64_t left = runs[r].frames; left > 1 && out[j].blocks.size() < full && (n = dec.length(bytes(p, runs[r].end), 0, 1)) != 0 && p + n < runs[r].end; --left, p += n) add(p, p + n);
                    if (p < runs[r].end) add(p, runs[r].end);
                    p = runs[r].end;
                }
                if (p < x.end) hole(p, x.end);
            }
        });
        Part all;
        for (Part &p : out) all.blocks.insert(all.blocks.end(), p.blocks.begin(), p.blocks.end()), all.looks.insert(all.looks.end(), p.looks.begin(), p.looks.end());
        return all;
    }

    Part cut_raw(size_t from, size_t to, Plan plan)
    {
        const uint64_t width = uint64_t(raw->width), frame = width * uint64_t(found.channels);
        constexpr uint64_t SEEN = 512;          // samples at each end
        Part all;
        std::vector<std::vector<uint8_t>> ends;
        for (size_t i = from; i < to; ++i) {
            const media::SoundRun &r = found.runs[groups[i]];
            const uint64_t n = r.end - r.begin;
            auto add = [&](uint64_t p, uint64_t q) {
                if (q - p < 32 * frame) return;
                all.blocks.push_back({r.gap, place[r.gap], p, q, 0});
                const uint64_t k = std::min(SEEN * frame, (q - p) / frame * frame);
                std::vector<uint8_t> &b = ends.emplace_back(size_t(2 * k));
                gaps.read(r.gap, p, std::span(b).first(size_t(k))); gaps.read(r.gap, q - k, std::span(b).last(size_t(k)));
            };
            if (!plan.size) for (int k = 0; k < plan.parts; ++k) add(r.begin + n * uint64_t(k) / uint64_t(plan.parts) / width * width, r.begin + n * uint64_t(k + 1) / uint64_t(plan.parts) / width * width);
            else {
                // What comes before the next picture ends with a whole block. The end counts after the file header, and after a seam.
                const bool back = !r.gap || (place[r.gap] != r.gap && r.gap + 1 < place.size() && place[r.gap + 1] != place[r.gap]);
                uint64_t p = r.begin;
                if (back) add(p, p + n % plan.size), p += n % plan.size;
                for (uint64_t q; p < r.end; p = q) q = r.end - p < plan.size + 32 * frame ? r.end : p + plan.size, add(p, q);      // no crumbs
            }
        }
        all.looks.resize(all.blocks.size());
        w.each(ends.size(), [&](size_t i) {
            const std::vector<uint8_t> &b = ends[i];
            const size_t k = b.size() / 2 / size_t(frame);
            std::array<Complex, N> x{};
            // the start of one and the end of another meet in the middle
            for (size_t s = 0; s < k; ++s) x[N / 2 + s].real(value(&b[s * size_t(frame)])), x[N / 2 - k + s].imag(value(&b[(k + s) * size_t(frame)]));
            look(all.looks[i], x);
        });
        return all;
    }

    // Mono or stereo, judged on blocks of a single track. All tracks have blocks of one length, so one answer is right for all, except
    // that a track with two blocks in each round has twice the channels.
    void count_channels(std::span<const Part> parts, const std::vector<int> &to, std::vector<media::Places> &all) const
    {
        std::vector<double> votes[2];
        std::vector<uint8_t> b;
        for (const Part &p : parts)
            for (size_t i = 0; i < p.blocks.size(); i += std::max<size_t>(1, p.blocks.size() / 47)) {      // a prime, to meet all tracks
                const Block &x = p.blocks[i];
                b.resize(size_t(std::min<uint64_t>(24576, x.end - x.begin)));
                gaps.read(x.gap, x.begin, b);
                const auto mono = rough(b, *raw, 1), stereo = rough(b, *raw, 2);
                if (mono && stereo) votes[0].push_back(*mono), votes[1].push_back(*stereo);
            }
        if (votes[0].empty()) return;
        for (auto &v : votes) std::nth_element(v.begin(), v.begin() + ptrdiff_t(v.size() / 2), v.end());
        const double mono = votes[0][votes[0].size() / 2], stereo = votes[1][votes[1].size() / 2];
        const bool joined = all.size() < to.size();
        for (size_t t = 0; t < all.size(); ++t) {
            all[t].channels = joined ? int(std::count(to.begin(), to.end(), int(t))) : stereo < mono ? 2 : 1;
            all[t].channels_open = !joined && std::max(mono, stereo) < 1.36 * std::min(mono, stereo);      // as in find_pcm
        }
    }

    size_t place_of(size_t group) const { return place[found.runs[groups[group]].gap]; }

    float value(const uint8_t *p) const
    {
        const size_t w1 = size_t(raw->width);
        float sum = 0;
        for (int c = 0; c < found.channels; ++c, p += w1) {
            if (raw->real) {
                uint8_t b[4];
                for (size_t i = 0; i < 4; ++i) b[i] = p[raw->little ? i : 3 - i];
                float v;
                std::memcpy(&v, b, 4);
                sum += std::fabs(v) <= 4 ? v : 0;
            } else sum += float(int16_t(raw->little ? p[w1 - 2] | p[w1 - 1] << 8 : p[0] << 8 | p[1])) / 32768;
        }
        return sum / float(found.channels);
    }

    Work &w;
    const media::Gaps &gaps;
    const media::Places &found;
    const std::optional<Pcm> raw;
    const std::vector<size_t> place;            // of each gap
    std::vector<size_t> groups;                 // first run of each
};

struct Idea { int n = 1; Plan plan; Turn turn = Turn::block; Proof proof; };

// Stereo and mono side by side, seen as three tracks: one of them goes on in the next, in every round.
std::vector<int> join(std::span<const Part> parts, const Idea &g)
{
    std::vector<int> to;
    for (int t = 0, k = 0; t < g.n; ++t, ++k) {
        to.push_back(k);
        if (g.turn != Turn::block || t + 1 == g.n) continue;
        Proof p;
        for (const Part &x : parts) {
            Seats seats;
            weigh(x.blocks, x.looks, g.n, g.turn, &seats);
            auto f = [&](int64_t a, int64_t b) { return follow(x.looks[size_t(a)], x.looks[size_t(b)]); };
            for (size_t r = 1; r < seats.size(); ++r) {
                const int64_t a = seats[r - 1][0][size_t(t)], b = seats[r - 1][0][size_t(t) + 1], c = seats[r][0][size_t(t)], d = seats[r][0][size_t(t) + 1];
                if (a >= 0 && b >= 0 && c >= 0 && d >= 0) p.add(f(a, c) + f(b, d) - f(c, d) - f(b, c));
            }
        }
        if (p.least(3) > 0) to.push_back(k), ++t;
    }
    return to;
}

}

Tracks divide(Work &w, const media::Gaps &gaps, const media::Places &found, std::span<const size_t> pictures, int told)
{
    const Tracks one{{found}, true, {}};
    Divider d(w, gaps, found, pictures);
    if (told == 1 || !d.size() || (d.raw ? found.channels > 2 : found.codec != "aac" || found.channels > 2)) return one;
    if (told > int(MOST)) return {{found}, false, {told}};

    // ---- a look at some places ----
    double blocks = 0;
    for (const media::SoundRun &r : found.runs) blocks += double(r.frames);
    const double per = std::max(1., blocks / double(d.size()));
    const size_t most = 1500, span = std::min(d.size(), d.raw ? 24 : size_t(std::ceil(std::min(std::max(300., 8 * per), double(most)) / per)));
    std::vector<std::pair<size_t, size_t>> spots;
    if (d.size() <= 3 * span) spots.push_back({0, d.size()});
    else for (size_t k = 1; k <= 3; ++k) spots.push_back({(d.size() - span) * k / 4, (d.size() - span) * k / 4 + span});
    std::vector<int> numbers{2, 3, 4, 5, 6, 8};
    if (told && std::find(numbers.begin(), numbers.end(), told) == numbers.end()) numbers.push_back(told);

    std::vector<Plan> plans;
    uint64_t unit = 0;                          // what the gaps are multiples of
    if (d.raw) {
        std::vector<uint64_t> size;
        for (size_t i = 1; i + 1 < found.runs.size(); ++i) if (!d.torn(found.runs[i].gap)) size.push_back(found.runs[i].end - found.runs[i].begin);
        const uint64_t least = 512 * uint64_t(d.raw->width * found.channels);
        for (size_t i = 0; i + 1 < size.size() && i < 64; ++i) {
            const uint64_t c = std::gcd(size[i], size[size.size() - 1 - i]);
            if (c > unit && size_t(std::count_if(size.begin(), size.end(), [&](uint64_t n) { return n % c == 0; })) >= size.size() * 2 / 3) unit = c;
        }
        for (int m : {1, 2, 3, 4, 5, 6, 8, 10, 12, 16}) if (unit % uint64_t(m) == 0 && unit / uint64_t(m) >= least) plans.push_back({unit / uint64_t(m), m});
        if (told && unit % uint64_t(told) == 0 && plans.size() && plans.back().parts % told) plans.push_back({unit / uint64_t(told), told});
        if (plans.empty()) { plans.push_back({}); for (int n : numbers) plans.push_back({0, n}); }
    } else plans.push_back({});
    auto look_at = [&](const Plan &plan) {
        std::vector<Part> parts;
        for (const auto &s : spots) parts.push_back(d.cut(s.first, s.second, plan, most));
        return parts;
    };
    std::vector<Idea> ideas;
    for (const Plan &plan : plans) {
        w.check();
        const std::vector<Part> parts = look_at(plan);
        for (int n : numbers)
            for (Turn turn : {Turn::block, Turn::part, Turn::gap}) {
                // raw blocks are as large as they can be, so the other ways to take turns are the same as another size
                if (d.raw && (plan.parts == 1 ? turn != Turn::gap : turn != Turn::block || (plan.size ? plan.parts % n != 0 : plan.parts != n))) continue;
                Idea g{n, plan, turn, {}};
                for (const Part &p : parts) g.proof += weigh(p.blocks, p.looks, n, turn);
                ideas.push_back(g);
            }
    }

    // ---- which one it is ----
    // More tracks, or smaller blocks, have to explain more than what they are preferred to.
    auto pick = [&](double chance, double least) {
        std::optional<Idea> b;
        for (const Idea &g : ideas) {
            if (g.proof.least(chance) <= least || g.proof.follow < -.1 * double(g.proof.joints)) continue;      // likeness alone is not enough
            const double more = b ? std::fabs(double(g.proof.joints) - double(b->proof.joints)) : 0;
            if (!b || g.proof.follow > b->proof.follow + .1 * more + .02 * double(g.proof.joints) + 5) b = g;
        }
        return b;
    };
    std::optional<Idea> best = pick(3, 0);
    Tracks out{{}, best.has_value(), {}};
    if (!best) best = pick(2, .15);
    std::vector<Part> parts;
    std::vector<int> to;                        // the track that each one found belongs to
    if (best) {
        parts = look_at(best->plan);
        if (d.raw) to = join(parts, *best);
        else to.resize(size_t(best->n)), std::iota(to.begin(), to.end(), 0);
    }
    if (told && !(out.sure && to.back() + 1 == told)) {
        const Idea *t = nullptr;
        for (const Idea &g : ideas) if (g.n == told && g.proof.rounds && (!t || g.proof.least(0) > t->proof.least(0))) t = &g;
        // Silence and copies prove nothing, but do not speak against it either.
        if (t && t->proof.least(0) >= 0 && !(out.sure && best->proof.follow > 1.5 * std::fabs(t->proof.follow) + 5)) {
            best = *t; out.sure = true;
            parts = look_at(best->plan);
            to.resize(size_t(told)); std::iota(to.begin(), to.end(), 0);
        } else { out.sure = false; out.others.push_back(told); }
    }
    const bool several = best && to.back() > 0;
    if (!several) {                             // one track, but perhaps too short a file to tell
        if (const std::optional<Idea> hint = pick(1, .5)) out.others.push_back(hint->n);
        out.sure = out.others.empty();
    } else if (!out.sure) {
        out.others.push_back(1);
        for (const Idea &g : ideas) if (g.n != best->n && g.n != to.back() + 1 && g.proof.least(2) > 0) out.others.push_back(g.n);
    }
    std::sort(out.others.begin(), out.others.end());
    out.others.erase(std::unique(out.others.begin(), out.others.end()), out.others.end());
    if (!several) { out.all = {found}; return out; }

    // ---- the whole file ----
    size_t all = 0;
    std::vector<size_t> share{0};               // of each track, where they are equal
    for (const Part &p : parts) {
        size_t end = 0;
        for (size_t n : sizes(p.blocks, &Block::place)) {
            end += n;
            if (p.blocks[end - n].gap != p.blocks[end - 1].gap) continue;
            if (++all; n % size_t(best->n) == 0) share.push_back(n / size_t(best->n));
        }
    }
    std::nth_element(share.begin(), share.begin() + ptrdiff_t(share.size() / 2), share.end());
    Paths paths(best->n, best->turn, best->turn != Turn::gap && (share.size() - 1) * 4 > all * 3, share[share.size() / 2]);
    std::vector<Block> list;
    for (size_t from = 0, step = std::max<size_t>(1, size_t(2048 / (d.raw ? 4 : per))); from < d.size();) {
        w.check();
        w.progress("sound", from, d.size());
        const size_t to_here = d.end(from, step);
        const Part p = d.cut(from, to_here, best->plan, ~size_t(0));
        from = to_here;
        paths.add(p.blocks, p.looks);
        list.insert(list.end(), p.blocks.begin(), p.blocks.end());
    }
    paths.finish();
    media::Places empty = found;
    empty.runs.clear();
    std::fill(empty.counts.begin(), empty.counts.end(), 0.);
    out.all.assign(size_t(to.back()) + 1, empty);
    std::vector<std::array<size_t, 3>> channels(out.all.size());
    for (size_t i = 0; i < list.size(); ++i) {
        const Block &b = list[i];
        const size_t t = size_t(to[paths.tracks[i]]);
        media::Places &p = out.all[t];
        if (d.raw) {
            if (!p.runs.empty() && p.runs.back().gap == b.gap && p.runs.back().end == b.begin) p.runs.back().end = b.end;
            else p.runs.push_back({b.gap, b.begin, b.end, 0, 0});
        } else p.runs.push_back({b.gap, b.begin, b.end, 1, 1024}), p.counts[b.gap] += 1, ++channels[t][size_t(b.channels)];
    }
    if (d.raw) d.count_channels(parts, to, out.all);
    else for (size_t t = 0; t < out.all.size(); ++t) out.all[t].channels = channels[t][1] > channels[t][2] ? 1 : 2;
    return out;
}

}
