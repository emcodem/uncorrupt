// The way from bytes to a new file. The search runs once; what an answer can change is done in finish().
#include "recover.h"
#include "camera.h"
#include "clip.h"
#include "given.h"
#include "hevc.h"
#include "known.h"
#include "mend.h"
#include "pcm.h"
#include "play.h"
#include "probe.h"
#include "search.h"
#include "streams.h"
#include "tracks.h"
#include "visual.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <new>
#include <set>
#include <stdexcept>
#include <thread>

namespace uncorrupt {
namespace {

struct Setting { const char *name; int Config::*field; int from, to; };
const Setting SETTINGS[] = {
    {"width_mbs", &Config::width_mbs, 1, 512}, {"height_mbs", &Config::height_mbs, 1, 512}, {"log2_frame_num", &Config::log2_frame_num, 4, 16},
    {"poc_type", &Config::poc_type, 0, 2}, {"log2_poc", &Config::log2_poc, 4, 16}, {"frame_mbs_only", &Config::frame_mbs_only, 0, 1},
    {"cabac", &Config::cabac, 0, 1}, {"init_qp", &Config::init_qp, 0, 51}, {"t8x8", &Config::t8x8, 0, 1}, {"deblock_ctl", &Config::deblock_ctl, 0, 1},
    {"weighted_pred", &Config::weighted_pred, 0, 1}, {"weighted_bipred", &Config::weighted_bipred, 0, 2}, {"nref0", &Config::nref0, 1, 32},
    {"nref1", &Config::nref1, 1, 32}, {"chroma_qp", &Config::chroma_qp, -12, 12}, {"constrained_intra", &Config::constrained_intra, 0, 1},
    {"max_refs", &Config::max_refs, 0, 16}, {"scaling", &Config::scaling, 0, 1}, {"full_range", &Config::full_range, 0, 1}};

const Setting *setting(const std::string &name)
{
    for (const Setting &s : SETTINGS) if (name == s.name) return &s;
    return nullptr;
}

std::vector<std::pair<std::string, std::vector<int64_t>>> fields(const Config &c)
{
    return {{"width_mbs", {c.width_mbs}}, {"height_mbs", {c.height_mbs}}, {"log2_frame_num", {c.log2_frame_num}}, {"poc_type", {c.poc_type}}, {"log2_poc", {c.log2_poc}},
            {"frame_mbs_only", {c.frame_mbs_only}}, {"cabac", {c.cabac}}, {"init_qp", {c.init_qp}}, {"t8x8", {c.t8x8}}, {"deblock_ctl", {c.deblock_ctl}},
            {"weighted_pred", {c.weighted_pred}}, {"weighted_bipred", {c.weighted_bipred}}, {"nref0", {c.nref0}}, {"nref1", {c.nref1}}, {"chroma_qp", {c.chroma_qp}},
            {"constrained_intra", {c.constrained_intra}}, {"pps_id", {c.pps_id}}, {"max_refs", {c.max_refs}}, {"crop_bottom", {c.crop_bottom}}, {"crop_right", {c.crop_right}},
            {"reorder", {c.reorder}}, {"fps", {0}}, {"scaling", {c.scaling}}, {"full_range", {c.full_range}}, {"more_pps", {c.more_pps.begin(), c.more_pps.end()}}, {"lists", {}}};
}

void put(std::vector<uint8_t> &b, uint64_t v, int n) { for (; n--; v >>= 8) b.push_back(uint8_t(v)); }

std::vector<uint8_t> wav_head(int rate, int channels, uint64_t bytes)
{
    std::vector<uint8_t> h{'R', 'I', 'F', 'F'};
    const uint64_t size = std::min<uint64_t>(bytes, 0xffffff00);
    put(h, size + 36, 4);
    for (char c : std::string("WAVEfmt ")) h.push_back(uint8_t(c));
    put(h, 16, 4); put(h, 1, 2); put(h, uint64_t(channels), 2); put(h, uint64_t(rate), 4); put(h, uint64_t(rate) * uint64_t(channels) * 2, 4); put(h, uint64_t(channels) * 2, 2); put(h, 16, 2);
    for (char c : std::string("data")) h.push_back(uint8_t(c));
    put(h, size, 4);
    return h;
}

std::string hz(int rate) { return text("%d Hz", rate); }
std::string pps(double fps) { return text("%.3f", fps); }
std::string spoken(double fps) { return text("%g", std::round(fps * 1000) / 1000); }      // 25, 23.976
std::string plain(double v) { return text("%g", v); }
std::string wide(int channels) { return channels == 1 ? "mono" : channels == 2 ? "stereo" : text("%d channels", channels); }

struct Heard { std::string kind; int channels; };      // a sound track for people: "AAC with 48000 Hz"
std::string sentence(const std::vector<Heard> &all)
{
    if (all.size() == 1) return "The sound is " + all[0].kind + ", " + wide(all[0].channels) + ".";
    const bool kind = std::all_of(all.begin(), all.end(), [&](const Heard &x) { return x.kind == all[0].kind; }), same = kind && std::all_of(all.begin(), all.end(), [&](const Heard &x) { return x.channels == all[0].channels; });
    std::string s = text("There are %zu sound tracks", all.size()) + (kind ? ", " + all[0].kind : "") + (same ? ", " + wide(all[0].channels) : "");
    for (size_t i = 0; i < all.size() && !same; ++i) s += (i ? kind ? ", " : "; " : ": ") + (kind ? "" : all[i].kind + ", ") + wide(all[i].channels);
    return s + ".";
}

}

const char *name(Sure s) { return s == Sure::yes ? "yes" : s == Sure::likely ? "likely" : "unsure"; }

struct Recovery::State {
    State(Source &src, Options o, Callbacks c, Open open)
        : opt(std::move(o)), cb(std::move(c)), create(std::move(open)), input(src), w(src, cb, workers(opt.threads)) {}
    Options opt;
    const Callbacks cb;
    const Open create;
    Source &input;
    std::unique_ptr<Source> front;              // the input without the zeros after a copy that broke off
    std::unique_ptr<Source> mended;             // the input without the damage of a transfer as text
    Work w;
    std::chrono::steady_clock::time_point start;
    // found once
    bool ran = false, searched = false, solved = false;      // searched: to the end
    Report base;                                // what the search had to say
    Index ix;                                   // from the first keyframe on
    Look look;
    std::optional<HevcVideo> hevc;              // if it is that: then ix and look are not used
    std::optional<Clip> clip;                   // or if it is one of those
    std::optional<Streams> streams;             // or if there is nothing to solve: then all of this is not used
    std::optional<Streams> beside;              // sound next to H.264 or HEVC that only these know
    std::optional<int> guess;                   // of the QP base, if nothing could be compared
    Marks marked;
    GoPro gopro;
    Sony sony;
    std::optional<Tables> tables;               // looked for only in Sony recordings
    std::optional<Accepted> accepted;           // H.264 settings that needed no search
    double stored_fps = 0;                      // from them, 0: not in there
    std::optional<media::Recording> like;       // the reference file, as long as it is believed
    bool offered[2] = {};                       // whether the file still has settings for H.264, for HEVC
    bool refused = false;                       // there were some, but not of these pictures
    Report::Evidence ev;
    size_t others = 0, first = 0, every = 0;    // other solutions; pictures left out in front; pictures before that
    std::vector<std::pair<uint64_t, uint64_t>> gaps;
    std::vector<size_t> at;                     // pictures before each gap
    bool listened = false, silent = false;      // silent: the sound is nothing but zeros
    std::optional<media::Places> whole;         // all of it, as if it were one track
    Tracks parts;                               // the same divided into the tracks it consists of
    int parted = -1;                            // the number of tracks that was asked for, 0 for as many as there seem to be
    std::optional<media::Places> track;         // the first one: the times are worked out from it alone
    int told = 0;                               // the number of channels it was looked for with, 0 for mono or stereo
    std::vector<Run> runs;
    struct Other { media::Places sound; std::vector<Run> runs; };
    std::vector<Other> rest;                    // the other tracks
    std::set<std::string> asked;                // topics
    std::set<std::string> answered;             // settings, in this run or by a hint
    std::string container, looks;               // the finding about it
    std::string seems;                          // the format, if that is all there is to say

    static unsigned workers(unsigned n)
    {
        if (n) return n;
        if (const char *e = std::getenv("UNCORRUPT_THREADS")) if (const int k = std::atoi(e); k > 0) return unsigned(std::min(k, 1024));
        return std::max(1u, std::thread::hardware_concurrency() / 2);
    }

    void tell(const char *key, const std::string &value, Sure sure, const std::string &text) const { if (cb.found) cb.found(key, value, sure, text); }

    // Runs one of the steps so that nothing gets out.
    template <class F> Report guarded(F f)
    {
        Report r;
        try {
            start = std::chrono::steady_clock::now();
            f(r);
        } catch (const Cancelled &) { r.status = "cancelled"; }
        catch (const std::bad_alloc &) { r.status = "failed"; r.error = "not enough memory"; }
        catch (const std::exception &e) { r.status = "failed"; r.error = e.what(); }
        catch (...) { r.status = "failed"; r.error = "unexpected error"; }
        w.src.stage = nullptr;
        r.file = opt.file;
        r.seconds = std::round(std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() * 10) / 10;
        return r;
    }

    // ---- the search ----

    // Settings to try before searching: those of the reference file, then what is left in the broken one.
    std::vector<Given> given(const std::vector<Unit> &units, bool h265)
    {
        std::vector<Given> out;
        if (like && like->video == (h265 ? "hevc" : "h264")) {
            Given g{parameter_sets(like->headers, h265), Given::reference};
            if (!h265) for (Nal &u : g.units) u = shown(u, like->width, like->height);
            out.push_back(std::move(g));
        }
        if (!opt.ignore_headers) for (Given &g : leftovers(w.src, units, h265 ? marked.hvcc : marked.avcc, h265)) out.push_back(std::move(g)), offered[h265] = true;
        return out;
    }

    // quick: only settings that need no search
    std::vector<Solution> attempt(std::vector<Unit> units, const char *how, bool quick = false)
    {
        w.stage("headers");
        ix = w.index(std::move(units));
        const double cover = share(ix.units);
        if (const std::vector<Given> all = given(ix.units, false); !ix.pics.empty() && !all.empty()) {
            accepted = accept(w, ix, all);
            if (accepted) {
                tell("container", container = how, Sure::yes, looks = text("%zu pieces of H.264 video, %.0f%% of the file.", ix.units.size(), cover * 100));
                return {{accepted->cfg, {}}};
            }
        }
        if (quick || ix.pics.size() < 3 || cover <= .05) return {};
        tell("container", container = how, Sure::likely, looks = text("%zu pieces that look like H.264 video, %.0f%% of the file.", ix.units.size(), cover * 100));
        w.stage("size");
        return solve(w, ix, (opt.hints.width + 15) / 16);
    }

    double share(const std::vector<Unit> &units) const      // of the file
    {
        uint64_t n = 0;
        for (const Unit &u : units) n += u.end - u.pos;
        return double(n) / double(std::max<uint64_t>(1, w.src.size()));
    }

    // Only what could be a unit of that codec.
    std::vector<Unit> plausible(std::vector<Unit> units, const Codec &codec)
    {
        std::erase_if(units, [&](const Unit &u) {
            uint8_t b[40];
            const size_t n = w.src.read(u.data(), b, size_t(std::min<uint64_t>(u.size, sizeof b)));
            return !n || !codec.header_ok[b[0]] || (codec.second_ok && (n < 2 || !(*codec.second_ok)[b[1]])) || !codec.sig({b, n});
        });
        return units;
    }

    std::vector<Unit> scan()
    {
        if (gopro) return gopro.units(w.src, AVC);
        w.src.stage = "scan";
        std::vector<Unit> units = length_prefixed(w.src);
        // raw sound can look like tiny units, which then hide real ones
        uint8_t b[4096];
        if (std::any_of(units.begin(), units.end(), [&](const Unit &u) { return sounds({b, w.src.read(u.data(), b, size_t(std::min<uint64_t>(u.size, sizeof b)))}); }))
            units = length_prefixed(w.src, AVC, 8 << 20, sounds);
        // so can the first bytes of Apple Lossless frames, only where there is such sound
        std::vector<std::pair<uint64_t, uint64_t>> holes;
        for (size_t i = 1; i < units.size(); ++i) if (units[i].pos > units[i - 1].end) holes.push_back({units[i - 1].end, units[i].pos});
        if (media::alac_kind(reading(holes))) std::erase_if(units, [&](const Unit &u) {
            const uint64_t from = u.pos - std::min<uint64_t>(3, u.pos);
            uint8_t head[4 + 3];
            const size_t n = w.src.read(from, head, sizeof head), at = size_t(u.pos - from);
            bool may = false;                   // most can be told from two bytes
            for (size_t k = 0; k <= at && at - k + 1 < n; ++k) may = may || ((head[at - k] == 0 || head[at - k] == 0x20) && !head[at - k + 1]);
            if (!may) return false;
            std::vector<uint8_t> d(1 << 16);
            d.resize(w.src.read(from, d.data(), d.size()));
            return media::alac_at(d, at);
        });
        return units;
    }

    void search()
    {
        find();
        const std::optional<Accepted> &a = hevc ? hevc->accepted : accepted;
        refused = solved && !a && offered[hevc.has_value()];
        if (!solved || !like || (a && a->from == Given::reference) || (clip && like->video == clip->codec && like->width == clip->width && like->height == clip->height)) return;
        like.reset();                           // then it is not believed about the sound either
        base.uncertain.push_back("the settings of the reference file do not fit the pictures: left out");
    }

    void find()
    {
        base.bytes = input.size();
        w.stage("scan");
        w.src.stage = "scan";
        std::string said, advice;
        if ((front = filled(input, w.src, said, advice))) w.src.use(*front);
        if (!said.empty()) base.uncertain.push_back(said), tell("copy", front ? "partial" : "empty", Sure::yes, advice);
        if ((mended = mend(front ? *front : input, w.src, said))) w.src.use(*mended), base.uncertain.push_back(said);
        w.src.stage = nullptr;
        look_around();
        const std::string &hint = opt.hints.codec;
        const bool late = gopro || sony.marked || hint == "h264" || hint == "hevc" || hint == "h265";      // the camera or the user says it is none of the others
        if (!late && find_other()) return;
        find_units();
        if (beside && !stored_fps) stored_fps = beside->units;
        if (late && !solved) find_other();
    }

    // Formats whose pictures name themselves, in an order in which none is taken for another.
    bool find_other()
    {
        const std::vector<Sign> signs = probe(w.src);
        const std::string &hint = opt.hints.codec;
        auto seen = [&](const char *name, double share) { return std::any_of(signs.begin(), signs.end(), [&](const Sign &s) { return s.name == name && s.share > share; }); };
        if (w.cb.note) for (const Sign &s : signs) w.cb.note(text("looks like %s: %.0f%%", s.name.c_str(), s.share * 100));
        if (seen("AVI", .8) && take(find_avi(w))) return true;
        if ((seen("ProRes", .2) || hint == "prores") && take(find_prores(w))) return true;
        if ((seen("Matroska", .2) || hint == "vp8" || hint == "vp9" || hint == "av1") && take(find_matroska(w, base.uncertain))) return true;
        if (((!signs.empty() && signs[0].name == "Motion JPEG") || hint == "mjpeg") && take(find_jpeg(w))) return true;
        if ((seen("MPEG-4", 0) || hint == "mpeg4") && take(find_mpeg4(w))) return true;
        if (((seen("H.263", 0) && signs[0].share < .5) || hint == "h263") && take(find_h263(w))) return true;
        for (const Sign &s : signs) if (s.demuxer && s.share > .8 && take(find_stream(w, s))) return true;
        if (!signs.empty() && signs[0].share > .2) seems = signs[0].name;
        return false;
    }

    bool take(std::optional<Clip> c)
    {
        w.src.stage = nullptr;
        if (!c) return false;
        clip = std::move(c);
        solved = true;
        every = clip->every; first = clip->first;
        gaps = clip->gaps; at = clip->at;
        tell("container", clip->container, Sure::yes, clip->looks);
        return true;
    }

    bool take(std::optional<Streams> s)
    {
        w.src.stage = nullptr;
        if (!s) return false;
        if (s->units) {                         // the usual search does that, and finds the sound if it is AAC or raw
            beside = std::move(s);
            return false;
        }
        streams = std::move(s);
        tell("container", streams->container, Sure::yes, streams->looks);
        return true;
    }

    void find_units()
    {
        bool prefixed = true;
        std::vector<Unit> units = scan();
        const bool hinted = opt.hints.codec == "hevc" || opt.hints.codec == "h265";
        bool tried = false;                     // HEVC, which goes first where it explains more of the file
        std::string why;
        auto find_hevc = [&](std::vector<Unit> u, bool prefixed) {
            tried = tried || prefixed;
            hevc.emplace(w);
            const std::vector<Given> all = given(u, true);
            if (hevc->search(std::move(u), prefixed, all, talk(base), why)) return true;
            hevc.reset();
            return false;
        };
        auto scan_hevc = [&] { w.stage("scan"); if (gopro) return gopro.units(w.src, HEVC); w.src.stage = "scan"; return length_prefixed(w.src, HEVC); };
        std::vector<Solution> sols;
        if (!hinted && share(units) < .5) sols = attempt(units, "length-prefixed", true);
        if (sols.empty() && (hinted || share(units) < .5)) {
            // a few chance hits in raw sound can cover much of a file with small pictures, and the search in them takes minutes
            std::vector<Unit> u = scan_hevc();
            if ((hinted || (share(u) > share(units) && u.size() * 4 >= units.size())) && find_hevc(std::move(u), true)) return found_hevc();
        }
        if (sols.empty()) sols = attempt(std::move(units), "length-prefixed");
        if (sols.empty()) {                     // some recorders and extracted streams use start codes
            w.src.stage = "scan";
            const std::vector<Unit> all = annexb(w.src);
            prefixed = false;
            sols = attempt(plausible(all, AVC), "start codes");
            if (sols.empty() && find_hevc(plausible(all, HEVC), false)) return found_hevc();
        }
        if (sols.empty() && !tried && find_hevc(scan_hevc(), true)) return found_hevc();
        if (!sols.empty()) settle_pictures(sols[0], prefixed);
        solved = !sols.empty() && !ix.pics.empty();
        others = sols.empty() ? 0 : sols.size() - 1;
        if (!solved) {
            gaps = {{0, w.src.size()}}; at = {0};
            if (!why.empty()) base.uncertain.push_back(why);
            return;
        }
        ev = sols[0].ev;
        if (!accepted && !ev.bad_frames) tell("container", container, Sure::yes, looks);
    }

    // What does not depend on the kind of video.
    void look_around()
    {
        marked = marks(w);
        gopro = GoPro(w.src, marked.labels);
        if (gopro) {
            base.labels = "gopro";
            if (w.cb.note) w.cb.note(text("GoPro labels: %zu pictures, %zu pieces of sound, %.0f%% of the data", gopro.video.size(), gopro.sound.size(), gopro.share * 100));
        } else {
            sony = Sony(marked, w.src.size());
            if (!sony.blocks.empty() && w.cb.note) w.cb.note(text("Sony camera data: %zu blocks, %d pictures per second", sony.blocks.size(), sony.tick));
        }
        base.camera = marked.camera;
        const bool named = !base.camera.empty() && base.camera != "Camera";
        if (gopro || !base.camera.empty()) tell("camera", named ? base.camera : "GoPro", Sure::yes, "It was recorded by a GoPro camera" + (named ? ": " + base.camera + "." : "."));
        else if (sony.marked) tell("camera", "Sony", Sure::likely, "It was probably recorded by a Sony camera.");
        if (!opt.reference) return;
        like = media::describe(opt.reference->size(), [&](uint64_t at, std::span<uint8_t> to) { return opt.reference->read(at, to.data(), to.size()); });
        if (!like) base.uncertain.push_back("the reference file cannot be read: left out");
    }

    void found_hevc()
    {
        stored_fps = hevc->stored_fps;
        solved = true;
        every = hevc->every; first = hevc->first;
        between(hevc->units, hevc->starts());
    }

    void settle_pictures(const Solution &s, bool prefixed)
    {
        Config cfg = s.cfg;
        ev = s.ev;
        const auto choice = opt.hints.set.find("tables");
        if (!accepted && sony.marked) {
            tables = sony_tables(w, ix, cfg, choice == opt.hints.set.end() ? std::nullopt : std::optional(choice->second));
            base.uncertain.insert(base.uncertain.end(), tables->doubts.begin(), tables->doubts.end());
            base.tables = tables->ranking;
            if (tables->number) cfg = tables->cfg;
        }
        w.stage("headers");
        auto tidy = [&] {                       // the labels of a GoPro leave no room for chance
            if (gopro) return;
            std::vector<Unit> stay = fitting(ix.units, ix.vcl, ix.slices, cfg);
            if (stay.size() < ix.units.size()) ix = w.index(std::move(stay));
        };
        if (prefixed) {                         // second look at the space between, now that the settings are known
            tidy();
            std::vector<Unit> more = fill(w.src, ix.units, AVC, [&](const Unit &u) { return readable(w.src, u, cfg); });
            more = missing(w.src, ix.units, more, cfg);
            if (more.size() > ix.units.size()) ix = w.index(std::move(more)), tidy();
        }
        const std::vector<size_t> kept = consistent(ix.heads(), cfg);
        if (kept.size() < ix.pics.size()) {
            std::vector<Picture> pics;
            std::set<uint64_t> lost;
            for (const Picture &p : ix.pics) lost.insert(ix.vcl[p.first].pos);
            for (size_t k : kept) pics.push_back(ix.pics[k]), lost.erase(ix.vcl[ix.pics[k].first].pos);
            ix.pics = std::move(pics);
            std::erase_if(ix.units, [&](const Unit &u) { return lost.count(u.pos) != 0; });
        }
        if (ix.pics.empty()) return;
        std::vector<uint64_t> starts;
        for (size_t i = 0; i < ix.vcl.size(); ++i) if (ix.slices[i].starts) starts.push_back(ix.vcl[i].pos);
        between(ix.units, starts);
        if (!sony.blocks.empty() && !gaps.empty()) {      // the picture that was being written when it all stopped is not sound
            const auto [from, to] = gaps.back();
            uint8_t b[300];
            size_t n = w.src.read(from, b, size_t(std::min<uint64_t>(sizeof b, to - from)));
            if (n > 5 && (uint64_t(b[0]) << 24 | b[1] << 16 | b[2] << 8 | b[3]) > to - from - 4) {
                while (n > 5 && !b[n - 1]) --n;
                if (readable(w.src, {from, from + n, n - 4, 4}, cfg)) gaps.pop_back(), at.pop_back();
            }
        }

        w.stage("picture");
        if (!accepted) {
            const std::optional<bool> range = full_range(w, ix, cfg, sony.marked);
            // GoPro telemetry: these cameras record the full range
            cfg.full_range = range.value_or(!base.camera.empty() || (tables && tables->number && tables->full_range));
            if (!range) base.uncertain.push_back(std::string(cfg.full_range ? "full" : "limited") + " brightness range assumed, the pictures fit both");
        }
        every = ix.pics.size();
        while (first < every && !ix.key(first)) ++first;
        if (first == every) first = 0;          // no such picture at all
        ix.pics.erase(ix.pics.begin(), ix.pics.begin() + ptrdiff_t(first));
        look.cfg = cfg;
        if (accepted) {
            const media::Stored have = media::stored("h264", cfg.ready, w.load(ix, std::span(ix.pics).first(std::min<size_t>(3, ix.pics.size()))).pics);
            look.cfg.full_range = have.full_range; stored_fps = have.fps;
        }
        if (fixed()) return;
        const std::vector<int> fits = references(w, ix, cfg, s.ev.nref0_clean);
        if (!fits.empty() && std::find(fits.begin(), fits.end(), cfg.nref0) == fits.end()) cfg.nref0 = *std::min_element(fits.begin(), fits.end());
        look = settle(w, ix, cfg, fits);
        if (look.info.empty() && !cfg.cabac) guess = contrast(w, ix, look.cfg);
        if (guess) look.cfg.init_qp = *guess;
    }

    // Whether the settings of H.264 video leave nothing to judge by eye.
    bool fixed() const { return accepted || (tables && tables->number); }

    // What lies between the units, and how many pictures come before it.
    void between(const std::vector<Unit> &units, const std::vector<uint64_t> &starts)
    {
        if (gopro) {
            for (const Label &l : gopro.sound) gaps.push_back({l.begin, l.end}), at.push_back(size_t(std::lower_bound(starts.begin(), starts.end(), l.begin) - starts.begin()));
            return;
        }
        uint64_t p = 0;
        size_t seen = 0;
        auto gap = [&](uint64_t to) { if (to > p) gaps.push_back({p, to}), at.push_back(seen); };
        auto block = sony.blocks.begin();
        auto skip = [&](uint64_t to) { for (; block != sony.blocks.end() && block->begin < to; ++block) gap(block->begin), p = std::max(p, block->end); };
        for (const Unit &u : units) {
            skip(u.pos); gap(u.pos);
            p = std::max(p, u.end); seen += std::binary_search(starts.begin(), starts.end(), u.pos);
        }
        skip(w.src.size()); gap(w.src.size());
    }

    // where must outlive the answer
    media::Gaps reading(const std::vector<std::pair<uint64_t, uint64_t>> &where, const char *stage = nullptr)
    {
        media::Gaps g;
        for (const auto &x : where) g.sizes.push_back(x.second - x.first);
        g.read = [this, &where, stage, polled = uint64_t(0)](size_t i, uint64_t from, std::span<uint8_t> to) mutable {
            const uint64_t p = where[i].first + from;
            if (stage && (p < polled || p > polled + (8 << 20))) polled = p, w.check(), w.progress(stage, p, w.src.size());
            if (w.src.read(p, to.data(), to.size()) != to.size()) throw std::runtime_error("the input file became shorter");
        };
        return g;
    }

    // Sound without a single sample to judge by, if there is as much of it as Sony stores: 48 kHz, 16 bits, stereo.
    bool quiet(const media::Gaps &g) const
    {
        uint64_t all = 0, zeros = 0, between = 0;
        std::vector<size_t> with;
        for (size_t i = 0; i < g.sizes.size(); ++i) if (g.sizes[i] >= 256) with.push_back(i), all += g.sizes[i];
        if (with.size() < 3 || at[with.back()] == at[with[0]]) return false;
        for (size_t i : with) if (at[i] < at[with.back()]) between += g.sizes[i];
        if (std::fabs(double(between) / double(at[with.back()] - at[with[0]]) * sony.tick / 192000 - 1) >= .02) return false;
        std::vector<uint8_t> b(1 << 16);
        for (size_t i : with) for (uint64_t p = 0; p < g.sizes[i]; p += b.size()) {
            const std::span<uint8_t> part = std::span(b).first(size_t(std::min<uint64_t>(b.size(), g.sizes[i] - p)));
            g.read(i, p, part);
            zeros += uint64_t(std::count(part.begin(), part.end(), uint8_t(0)));
        }
        return double(zeros) >= .99 * double(all);
    }

    void listen()
    {
        const int said = opt.hints.channels ? opt.hints.channels : like ? like->channels : 0, many = said > 2 && said <= 8 ? said : 0;      // of these the sound itself shows nothing
        const bool again = listened && many == told;
        if (!again) listened = false, find_sound(many);
        // several tracks of a reference file count as long as the sound goes along with them
        const int sure = std::max(0, opt.hints.tracks), want = sure ? sure : like && whole && like->tracks > 1 && like->audio == whole->codec ? like->tracks : 0;
        if (want == parted) return;
        if (again) w.stage("sound");
        parted = -1;                            // in case it is cancelled
        adopt(divided(want));
        if (!sure && want && int(parts.all.size()) != want) adopt(divided(0));
        listened = true; parted = want;
    }

    void find_sound(int many)
    {
        w.stage("sound");
        parted = -1; told = many;
        silent = false;
        whole.reset();
        if (const auto known = known_tracks(); !known.empty()) { whole = known[0]; return; }
        const media::Gaps g = reading(gaps, "sound");
        // the kinds whose frames prove themselves come first
        whole = media::find_phone(g);
        if (!whole) whole = media::find_alac(g);
        // a few chance frames of Apple Lossless can cover most of a short AAC sound
        if (!whole || (whole->codec == "alac" && whole->clean < .9)) if (auto t = media::find_aac(g); t && (!whole || t->clean > whole->clean)) whole = std::move(t);
        if (!whole) {
            whole = find_pcm(g);
            // Read with twice the channels, sound moves up to twice as far per step. What moves further is not what the user said.
            if (many) if (auto t = find_pcm(g, many); t && (!whole || 1 - t->clean < 2.2 * (1 - whole->clean))) whole = std::move(t);
        }
        silent = !whole && sony.tick && quiet(g);
        if (silent) {
            whole.emplace();
            whole->codec = "pcm_s16be"; whole->channels = 2; whole->rates = {48000}; whole->clean = 1;
            for (size_t i = 0; i < g.sizes.size(); ++i) if (g.sizes[i] >= 256) whole->runs.push_back({i, 0, g.sizes[i], 0, 0});
        }
    }

    // Matroska says of every frame which track it belongs to.
    std::vector<media::Places> known_tracks() const
    {
        std::vector<media::Places> all;
        if (!beside) return all;
        for (const Streams::Row &row : beside->aac) {
            media::Places &p = all.emplace_back();
            p.codec = "aac"; p.channels = row.channels; p.rates = {row.rate}; p.clean = 1; p.counts.resize(gaps.size());
            for (const auto &[from, to, ms] : row.frames) {
                const auto g = std::upper_bound(gaps.begin(), gaps.end(), std::pair(from, UINT64_MAX));
                if (g == gaps.begin()) continue;
                const size_t i = size_t(g - gaps.begin()) - 1;
                p.runs.push_back({i, from - gaps[i].first, to - gaps[i].first, 1, 1024}); ++p.counts[i];
            }
        }
        return all;
    }

    // It also says when each block is shown: sound before the first picture that can be shown, negative if it starts later.
    std::optional<int64_t> known_skip(size_t nth) const
    {
        if (!beside || nth >= beside->aac.size()) return {};
        const std::optional<uint64_t> p = hevc ? hevc->begin() : ix.pics.empty() ? std::nullopt : std::optional(ix.vcl[ix.pics[0].first].pos);
        const Streams::Row &row = beside->aac[nth];
        const auto shown = std::find_if(beside->shown.begin(), beside->shown.end(), [&](const Streams::Piece &x) { return p && x.begin <= *p && *p < x.end; });
        if (shown == beside->shown.end() || row.frames.empty()) return {};
        const size_t near = size_t(std::min_element(row.frames.begin(), row.frames.end(), [&](const auto &a, const auto &b) { return std::abs(a.ms - shown->ms) < std::abs(b.ms - shown->ms); }) - row.frames.begin());
        std::vector<double> skip;               // from several frames, because the times are only good to a millisecond
        for (size_t i = near - std::min<size_t>(8, near); i < std::min(row.frames.size(), near + 9); ++i) skip.push_back(double(i) * 1024 + double(shown->ms - row.frames[i].ms) * row.rate / 1000);
        std::nth_element(skip.begin(), skip.begin() + ptrdiff_t(skip.size() / 2), skip.end());
        // FFmpeg, and with it OBS, shifts sound by the frame that encoders put in front, and says so only in the lost header
        return std::llrint(skip[skip.size() / 2]) + 1024;
    }

    Tracks divided(int number)
    {
        if (!whole) return {};
        if (auto known = known_tracks(); !known.empty()) return {std::move(known), true, {}};
        if (silent) return {{*whole}, true, {}};
        return divide(w, reading(gaps, "sound"), *whole, at, number);
    }

    void adopt(Tracks t)
    {
        parts = std::move(t);
        track.reset(); runs.clear(); rest.clear();
        for (const media::Places &p : parts.all) {
            std::vector<Run> r;
            for (const media::SoundRun &x : p.runs) r.push_back({gaps[x.gap].first + x.begin, gaps[x.gap].first + x.end, x.frames, x.samples});
            if (track) rest.push_back({p, std::move(r)}); else track = p, runs = std::move(r);
        }
    }

    // Where the sound leaves the number of tracks open, the user may know.
    void count_tracks(Report &rep)
    {
        auto wrong = [&](int n) { rep.uncertain.push_back(text("the sound does not divide into %d tracks: left out", n)); };
        const int said = opt.hints.tracks, now = int(parts.all.size());
        if (said > 0 && said != now) wrong(said);
        if (parts.sure || said == now) return;
        std::set<int> all(parts.others.begin(), parts.others.end());
        all.insert(now);
        if (all.size() < 2) return;
        Question q;
        q.topic = "tracks"; q.suggested = now;
        q.text = "How many sound tracks were recorded?"; q.why = "Only the lost part of the file told the sound tracks apart. Most recordings have one.";
        std::string list;
        for (int n : all) {
            q.options.push_back({double(n), text("%d sound track%s", n, n == 1 ? "" : "s"), "", {}, {}});
            if (n != now) list += (list.empty() ? "" : " or ") + text("%d", n);
        }
        const int n = int(std::clamp(ask(rep, std::move(q)), 0.0, 99.0));
        if (!answered.count("tracks")) rep.uncertain.push_back(text("number of sound tracks taken as %d, could also be ", now) + list);
        else if (n > 0 && n != now) {
            Tracks before = parts;
            adopt(divided(n));
            parted = n;
            if (int(parts.all.size()) != n) wrong(n), adopt(std::move(before));
        }
    }

    // Tracks that were not told apart make one that is far too long, or one that only goes with a strange picture rate.
    void doubt_tracks(Report &rep, double fps, int rate, int channels) const
    {
        if (!solved || silent || every <= 30 || opt.hints.tracks == int(parts.all.size())) return;
        if (track->codec == "amrnb" || track->codec == "amrwb" || track->codec == "qcelp") return;      // old phones have one, and few pictures per second
        const double said = clip && clip->fps ? clip->fps : stored_fps ? stored_fps : gopro.fps() ? *gopro.fps() : sony.tick ? sony.tick : opt.hints.fps > 0 ? opt.hints.fps : like && like->fps > 0 ? like->fps : 0;
        const double seconds = double(samples_in(*track, runs, channels)) / rate, shown = double(every) / (said ? said : fps);
        const std::string may = rest.empty() ? ": there may be several sound tracks" : ": there may be more sound tracks";
        if (seconds > 1.8 * shown) rep.uncertain.push_back(text("the sound is %.1f times as long as the pictures", seconds / shown) + may);
        else if (const double slow = double(every) / seconds; !said && slow < 16) rep.uncertain.push_back("with this sound there are only " + text("%.3g", slow) + " pictures per second" + may);
        else if (pcm_format(track->codec) && rate > 48000) rep.uncertain.push_back(text("%d Hz is unusual", rate) + may);
    }

    // The rate is the same for all tracks. Raw ones share the sample format too, so their amount tells the number of channels.
    int channels_of(const Other &o, int channels) const      // channels: of the first
    {
        if (!pcm_format(o.sound.codec)) return o.sound.channels;
        const double k = double(samples_in(o.sound, o.runs, 1)) / double(std::max<int64_t>(1, samples_in(*track, runs, 1))) * channels, n = std::round(k);
        return n >= 1 && n <= 8 && std::fabs(k / n - 1) < .05 ? int(n) : o.sound.channels;
    }

    // ---- questions ----

    double ask(Report &rep, Question q)
    {
        Report::Alternatives &a = rep.choices[q.setting.empty() ? q.topic : q.setting];
        for (const Choice &c : q.options) a.values.push_back(c.value);
        a.used = q.suggested;
        if (!cb.ask || !asked.insert(q.topic).second) return a.used;
        const std::optional<double> v = cb.ask(q);
        w.check();
        if (v && std::isfinite(*v)) a.used = *v, answered.insert(q.setting.empty() ? q.topic : q.setting);
        return a.used;
    }

    // Which value of a setting looks right. topic: colour or contrast.
    int ask_look(Report &rep, const char *topic, const char *name, std::vector<int> values, int now, const Talk::Show &show)
    {
        if (opt.hints.set.count(name)) return now;
        if (std::find(values.begin(), values.end(), now) == values.end()) values.insert(values.begin(), now);
        const bool colour = topic == std::string("colour");
        Question q;
        q.topic = topic; q.setting = name; q.suggested = now;
        q.text = colour ? "Which picture has the right colours?" : "Which picture has the right brightness and contrast?";
        q.why = std::string("The ") + (colour ? "strength of the colours" : "contrast") + " was stored in the lost part of the file, and the pictures fit several values.";
        for (int v : values) q.options.push_back({double(v), std::string("Picture ") + char('A' + q.options.size()), text("%d", v), {}, {}});
        if (cb.ask && !asked.count(topic)) {
            std::vector<std::optional<Rgba>> pictures = show(values);
            for (size_t i = 0; i < values.size(); ++i) q.options[i].preview = std::move(pictures[i]);
        }
        const int v = int(std::clamp(ask(rep, std::move(q)), -100.0, 100.0));
        const Setting *s = setting(name);
        return s ? v >= s->from && v <= s->to ? v : now : std::find(values.begin(), values.end(), v) != values.end() ? v : now;
    }

    // open: settings the pictures did not decide. Whatever the user has answered is no close call any more.
    void judged(const std::vector<std::string> &open)
    {
        const auto n = std::count_if(open.begin(), open.end(), [&](const std::string &s) { return answered.count(s) != 0; });
        if (size_t(n) < open.size()) tell("settings", "guessed", Sure::likely, "The missing decoder settings were worked out, but some were a close call.");
        else tell("settings", "judged", Sure::yes, n ? "The missing decoder settings were worked out, some of them with your help." : "The missing decoder settings were worked out from the pictures.");
    }

    void ask_setting(Report &rep, Config &cfg, const char *topic, const char *name, std::vector<int> values)
    {
        int Config::*field = setting(name)->field;
        cfg.*field = ask_look(rep, topic, name, std::move(values), cfg.*field, [&](const std::vector<int> &all) {
            const Loaded l = w.load(ix, std::span(ix.pics).first(std::min<size_t>(30, ix.pics.size())));
            std::vector<std::optional<Rgba>> out(all.size());
            w.each(all.size(), [&](size_t i) {
                Config c = cfg;
                c.*field = all[i];
                const std::vector<media::Image> im = judge(c, l.pics, 1).images;
                if (!im.empty()) out[i] = thumbnail(im[0], c.full_range != 0);
            }, crowd(cfg));
            return out;
        });
    }

    Talk talk(Report &rep)
    {
        Talk t;
        t.tell = [this](const char *key, const std::string &value, Sure sure, const std::string &text) { tell(key, value, sure, text); };
        t.ask = [this, &rep](const char *topic, const char *name, std::vector<int> values, int now, const Talk::Show &show) { return ask_look(rep, topic, name, std::move(values), now, show); };
        t.judged = [this](const std::vector<std::string> &open) { judged(open); };
        t.stored = [this, &rep](const Accepted &a, int width, int height) { stored(rep, a, width, height); };
        t.crop = [this, &rep](int width, int height, int x, int y, int &right, int &bottom) { return size_hints(rep, width, height, x, y, right, bottom); };
        return t;
    }

    std::vector<uint8_t> sample(int rate, int channels)      // some seconds from the middle to listen to
    {
        const int64_t want = 7 * int64_t(rate) * channels;
        Player p(w, *track, runs, channels);
        p.frames.skip(std::max<int64_t>(0, samples_in(*track, runs, channels) - want / channels) / 2);
        std::vector<uint8_t> b;
        for (std::vector<int32_t> x; int64_t(b.size()) < want * 2 && p.next(x);) for (int32_t v : x) put(b, uint32_t(v), 2);
        std::vector<uint8_t> h = wav_head(rate, channels, b.size());
        h.insert(h.end(), b.begin(), b.end());
        return h;
    }

    // ---- what hints and answers can change ----

    // Whether the common sizes still had a say.
    bool size_hints(Report &rep, int width, int height, int unit_x, int unit_y, int &right, int &bottom)
    {
        const Hints &h = opt.hints;
        auto cut = [&](const char *what, int want, int have, int unit, int &crop) {
            const int limit = hevc ? 64 : 8 * unit;      // the size of a block
            const int c = have - want;
            if (want > 0 && c >= 0 && c < limit && c % unit == 0) { crop = c; return false; }
            if (want > 0) rep.uncertain.push_back(text("the %s of %d does not fit the pictures, which say %d: left out", what, want, have - crop));
            return crop != 0;
        };
        const bool across = cut("width", h.width, width, unit_x, right);
        const bool down = cut("height", h.height, height, unit_y, bottom);
        return across || down;
    }

    // Settings that needed no search, and what of the hints they contradict.
    void stored(Report &rep, const Accepted &a, int width, int height) const
    {
        const Hints &h = opt.hints;
        const std::string from = a.from == Given::reference ? "reference file" : "file";
        if (h.width && h.width != width) rep.uncertain.push_back(text("the width of %d does not fit the settings in the ", h.width) + from + text(", which say %d: left out", width));
        if (h.height && h.height != height) rep.uncertain.push_back(text("the height of %d does not fit the settings in the ", h.height) + from + text(", which say %d: left out", height));
        for (const auto &x : h.set) rep.uncertain.push_back("setting " + x.first + " left out, because the " + from + " has settings that fit" + (a.from == Given::reference ? "" : ": --ignore-headers works them out instead"));
        if (!a.compared && a.from != Given::stream) rep.uncertain.push_back("the pictures read with the settings in the " + from + ", but the colours could not be checked (needs two keyframes)");
        const Sure sure = a.compared || a.from == Given::stream ? Sure::yes : Sure::likely;
        if (a.from == Given::reference) tell("settings", "reference", sure, "The decoder settings of the other recording fit this one too.");
        else tell("settings", "stored", sure, "The decoder settings are still in the file, so nothing had to be worked out.");
    }

    Config pictures(Report &rep)
    {
        Config cfg = look.cfg;
        for (const auto &[name, value] : opt.hints.set) {
            if (accepted || name == "tables") continue;      // tables are chosen during the search
            const Setting *s = setting(name);
            if (s && value >= s->from && value <= s->to) cfg.*s->field = value;
            else rep.uncertain.push_back(text("setting %s=%d is not possible: left out", name.c_str(), value));
        }
        const bool fix = fixed(), seen = fix || !look.info.empty(), x264 = cfg.weighted_pred || cfg.chroma_qp == -2;
        if (!seen && cfg.weighted_pred && !opt.hints.set.count("chroma_qp")) cfg.chroma_qp = -2;      // what this encoder does unless told otherwise
        if (!fix && !cfg.weighted_bipred && x264) cfg.weighted_bipred = opt.ignore_headers ? 2 : told_weights(w.src, ix.units).value_or(2);
        if (!accepted) cfg = display_crop(cfg);
        const bool guessed = !accepted && size_hints(rep, cfg.width_mbs * 16, cfg.height_mbs * 16, 2, cfg.frame_mbs_only ? 2 : 4, cfg.crop_right, cfg.crop_bottom);
        const int width = cfg.width_mbs * 16 - cfg.crop_right, height = cfg.height_mbs * 16 - cfg.crop_bottom;
        tell("video", "h264", Sure::yes, "The video is H.264.");
        tell("size", text("%dx%d", width, height), guessed ? Sure::likely : Sure::yes, text("The picture is %d x %d.", width, height));
        tell("pictures", text("%zu", ix.pics.size()), Sure::yes, text("%zu pictures can be shown.", ix.pics.size()));
        if (first) tell("damage", text("%zu", first), Sure::yes, text("%zu pictures at the start have to be left out: the full picture they build on is missing.", first));
        if (guessed) rep.uncertain.push_back(text("cropping to %dx%d is a guess from common sizes", width, height));
        if (!seen) rep.uncertain.push_back(std::string("colour strength") + (cfg.cabac ? "" : " and brightness/contrast") + " could not be checked (needs two keyframes)");
        std::vector<std::string> close;
        if (!seen) { close.push_back("chroma_qp"); if (!cfg.cabac) close.push_back("init_qp"); }
        for (const Settled &s : look.info) {
            if (s.by[1].score - s.by[0].score >= .35 || answered.count(s.field)) continue;
            rep.uncertain.push_back(text("%s=%d, runner-up %d", s.field.c_str(), s.by[0].value, s.by[1].value));
            close.push_back(s.field);
        }
        if (accepted) stored(rep, *accepted, width, height);
        else if (!fix) judged(close);
        else tell("settings", tables->model, tables->doubts.empty() ? Sure::yes : Sure::likely, "I used the picture settings known from the Sony " + tables->model + (tables->doubts.empty() ? ", and they fit." : ". It is not certain that they are right for this recording."));
        if (cb.preview) {
            const Loaded l = w.load(ix, {ix.pics.data(), 1});
            const std::vector<media::Image> im = judge(cfg, l.pics, 1).images;
            if (!im.empty()) cb.preview("first", "The first picture", thumbnail(im[0], cfg.full_range != 0));
        }
        auto open = [&](const char *field) { const Settled *s = look.find(field); return !s || s->by[1].score - s->by[0].score < .35; };
        auto best = [&](const char *field, std::vector<int> v) {
            if (const Settled *s = look.find(field)) { v.clear(); for (size_t i = 0; i < std::min<size_t>(4, s->by.size()); ++i) v.push_back(s->by[i].value); }
            return v;
        };
        if (!fix && open("chroma_qp")) ask_setting(rep, cfg, "colour", "chroma_qp", best("chroma_qp", {0, -2, 2, -4}));
        if (!fix && !cfg.cabac && open("init_qp")) {
            std::vector<int> v = {20, 23, 26, 29, 32, 35};
            if (guess) { v.clear(); for (int d : {0, 1, -1, 2, -2, -3}) v.push_back(*guess + d); }
            ask_setting(rep, cfg, "contrast", "init_qp", best("init_qp", v));
        }
        if (std::any_of(close.begin(), close.end(), [&](const std::string &s) { return answered.count(s) && !opt.hints.set.count(s); })) judged(close);      // just now
        Report::Video v;
        v.width = width; v.height = height; v.pictures = ix.pics.size(); v.evidence = ev; v.config = fields(cfg); v.alternatives = others;
        if (accepted) v.stored = accepted->from == Given::reference ? "reference" : "file";
        else if (tables) v.tables = tables->model, v.config.push_back({"tables", {tables->number}});
        rep.video = std::move(v);
        return cfg;
    }

    // A picture rate the user gave, as the usual fraction if it is close to one.
    static double usual(double fps)
    {
        for (double f : FPS) if (std::fabs(f / fps - 1) < 4e-4) return f;
        return fps;
    }

    struct Timing { int rate = 0; double fps = 25; int64_t skip = 0; int channels = 0; std::vector<double> clock{}; std::vector<int64_t> skips{}; };      // clock: like Clip's, if that one is of no use; skips: of the other tracks

    Timing timing(Report &rep)
    {
        Hints h = opt.hints;
        if (like) {                             // it counts like something the user knows
            if (h.fps <= 0) h.fps = like->fps;
            if (track && !like->audio.empty()) {
                const std::vector<int> &r = track->rates;
                if (like->audio != track->codec || (like->channels != track->channels && !pcm_format(track->codec)) || std::find(r.begin(), r.end(), like->rate) == r.end())
                    rep.uncertain.push_back("the sound differs from the reference file (" + like->audio + text(" %d Hz %d ch)", like->rate, like->channels));
                else { if (!h.rate) h.rate = like->rate; if (!h.channels) h.channels = like->channels; }
            }
        }
        const bool said = h.fps > 0 && h.fps < 1000;
        if (clip && clip->fps && !said) return stored_timing(rep, h);
        const double want = said ? usual(h.fps) : track && stored_fps ? usual(stored_fps) : 0;      // what is stored narrows the search too
        if (track && pcm_format(track->codec)) if (const auto t = pcm_timing(rep, h, want, said)) return *t;
        const int channels = track ? pcm_channels(rep, h) : 0;
        if (!solved) {                          // sound alone
            const std::vector<int> &r = track->rates;
            Timing t{std::find(r.begin(), r.end(), 44100) != r.end() ? 44100 : r[0], want ? want : 25, 0, channels};
            if (std::find(r.begin(), r.end(), h.rate) != r.end()) t.rate = h.rate;
            else if (h.rate) rep.uncertain.push_back(text("the sound does not fit %d Hz: left out", h.rate));
            if (t.rate != h.rate) {
                rep.uncertain.push_back(text("sample rate %d, could be any of [", t.rate) + list(r) + "]: listen for pitch");
                t.rate = ask_rate(rep, r, t.rate, channels);
            }
            return t;
        }
        if (!track) {
            if (want) return {0, want, 0, 0};
            if (sony.tick) {
                const auto [fps, doubt] = sony.rate();
                if (!doubt.empty()) rep.uncertain.push_back(doubt);
                return {0, fps, 0, 0};
            }
            if (stored_fps) {
                rep.uncertain.push_back("frame rate " + spoken(stored_fps) + " as the file says: no audio to compare with");
                return {0, usual(stored_fps), 0, 0};
            }
            const double usual = hevc ? hevc->usual_fps() : 25;
            rep.uncertain.push_back("frame rate assumed " + plain(usual) + ": no audio to compare with");
            return {0, ask_fps(rep, usual), 0, 0};
        }
        // the labels say it, and this make always records 48 kHz
        if (const auto f = gopro.fps(); f && std::find(track->rates.begin(), track->rates.end(), 48000) != track->rates.end() && (!h.rate || h.rate == 48000) && (!want || std::fabs(want / *f - 1) < 1e-3))
            return {48000, *f, std::llrint(double(first) / *f * 48000), channels};
        // so do the times of Matroska
        if (const double fps = beside && !beside->aac.empty() ? usual(beside->units) : 0; std::find(FPS.begin(), FPS.end(), fps) != FPS.end()) {
            if (h.rate && h.rate != track->rates[0]) rep.uncertain.push_back(text("the sound does not fit %d Hz: left out", h.rate));
            if (said && std::fabs(want / fps - 1) > 1e-3) rep.uncertain.push_back("pictures and sound do not fit " + pps(want) + " pictures per second: left out");
            return {track->rates[0], fps, std::llrint(double(first) / fps * track->rates[0]), channels};
        }
        const std::vector<Point> points = laid();
        const double total = points.empty() ? double(samples_in(*track, runs, channels)) / 1024 : points.back().frames;
        const bool counted = every > 30 && points.size() > 1;
        // the hints narrow the search as long as the data goes along with them
        const bool rate_known = std::find(track->rates.begin(), track->rates.end(), h.rate) != track->rates.end();
        Pick p;
        bool use_rate = false, use_fps = false;
        for (int drop = 0; drop < 4 && (p.how != Pick::exact && p.how != Pick::pieces); ++drop) {
            use_rate = rate_known && !(drop & 2); use_fps = want && !(drop & 1);
            if ((drop & 2 && !rate_known) || (drop & 1 && !want)) continue;      // the same as before
            p = pick(points, total * 1024, every, counted, use_rate ? std::vector<int>{h.rate} : track->rates, use_fps ? std::vector<double>{want} : FPS);
        }
        // a reference whose settings fit the pictures is better evidence than a pair that fits only roughly
        const bool rough = p.how == Pick::exact && p.fits[0].error > .008, fits = (p.how == Pick::exact || p.how == Pick::pieces) && !(like && rough && ((rate_known && !use_rate) || (want && !use_fps)));
        if (h.rate && !(fits ? use_rate : rate_known)) rep.uncertain.push_back(text("the sound does not fit %d Hz: left out", h.rate));
        if (said && fits && !use_fps) rep.uncertain.push_back("pictures and sound do not fit " + pps(want) + " pictures per second: left out");
        Timing t{track->rates[0], 25, 0, channels};
        if (!fits && (want || rate_known)) {    // the data cannot tell, so the user's word counts
            t.rate = rate_known ? h.rate : p.how != Pick::none ? p.rate : t.rate;
            t.fps = want ? want : p.how != Pick::none ? p.fps : 25;
            rep.uncertain.push_back(text("%d Hz at ", t.rate) + pps(t.fps) + " fps as " + (like ? "in the reference file" : "given") + ", the data neither confirms nor excludes it");
        } else if (p.how == Pick::none) {
            rep.uncertain.push_back("frame rate and sample rate: durations fit no common pair");
            t.rate = ask_rate(rep, track->rates, t.rate, channels);
            t.fps = ask_fps(rep, 25);
            return t;
        } else {
            t.rate = p.rate; t.fps = p.fps;
            const std::string pair = text("%d Hz at ", t.rate) + pps(t.fps) + " fps";
            if (p.how == Pick::exact) {
                if (counted && p.fits.size() > 1 && p.fits[1].score - p.fits[0].score < .1) {
                    rep.uncertain.push_back(pair + text(", runner-up %d Hz at ", p.fits[1].rate) + pps(p.fits[1].fps));
                    ask_pair(rep, p.fits, t);
                }
                if (rough) rep.uncertain.push_back(pair + " fits only roughly, data is missing");
                for (const Fit &f : p.fits) rep.rate_candidates.push_back({f.rate, f.fps, f.score});
            } else if (p.how == Pick::pieces) rep.uncertain.push_back(pair + " judged from few pieces of sound");
            else rep.uncertain.push_back("variable frame rate, about " + plain(t.fps) + text(" fps with %d Hz sound: check the pitch", t.rate));
        }
        t.skip = std::llrint(double(first) / t.fps * t.rate);      // sound before the first usable picture
        return t;
    }

    // The pictures say how fast they are meant to be shown, so only the speed of the sound is open.
    Timing stored_timing(Report &rep, const Hints &h)
    {
        const double fps = clip->fps;
        Timing t{0, fps, 0, 0};
        if (!track) return t;
        t.channels = pcm_channels(rep, h); t.rate = track->rates[0];
        const bool known = std::find(track->rates.begin(), track->rates.end(), h.rate) != track->rates.end();
        if (h.rate && !known) rep.uncertain.push_back(text("the sound does not fit %d Hz: left out", h.rate));
        const std::vector<double> near = {fps};
        if (known) t.rate = h.rate;
        else if (const auto p = pcm_format(track->codec) ? pcm_timing(rep, h, fps, false) : std::nullopt; p && std::fabs(p->fps / fps - 1) < .002) t.rate = p->rate, t.channels = p->channels;
        else if (std::vector<Point> points = laid(); every > 30 && points.size() > 1) t.rate = staircase(points, track->rates, near)[0].rate;
        else t.rate = durations(double(samples_in(*track, runs, t.channels)), double(every), track->rates, near)[0].rate;
        hear_clock(rep, t);
        t.skip = std::llrint(double(first) / t.fps * t.rate);
        return t;
    }

    // Some phones only number their pictures. Then the sound between them is the clock.
    void hear_clock(Report &rep, Timing &t) const
    {
        const std::vector<double> &c = clip->clock;
        std::vector<Point> p;                   // pictures, seconds
        double heard = 0;
        for (size_t i = 0; i < track->counts.size(); ++i) if (track->counts[i] > 0) heard += track->counts[i] * 1024 / t.rate, p.push_back({double(at[i]), heard});
        if (every <= 20 || c.empty() || p.size() < 5 || p.back().pictures - p[0].pictures <= .5 * double(every)) return;
        std::vector<double> shown;
        size_t even = 0;
        for (const Clip::Shot &s : clip->shots) shown.push_back(c[s.number]);
        std::sort(shown.begin(), shown.end());
        for (size_t i = 1; i < shown.size(); ++i) even += std::fabs(shown[i] - shown[i - 1] - 1 / clip->fps) < 1e-3;
        if (double(even) <= .97 * double(shown.size() - 1)) return;
        auto when = [&](double n) { const double x = c[size_t(std::clamp(n, 0.0, double(c.size() - 1)))]; return std::isnan(x) ? 0 : x; };
        const double real = p.back().frames - p[0].frames, said = when(p.back().pictures - 1) - when(p[0].pictures), per = real / (p.back().pictures - p[0].pictures);
        if (std::fabs(real / std::max(.01, said) - 1) <= .08) return;
        for (size_t i = 0, k = 0; i < c.size(); ++i) {
            const double n = double(i);
            while (k + 2 < p.size() && n > p[k + 1].pictures) ++k;
            const Point &a = p[k], &b = p[k + 1];
            t.clock.push_back(n <= p[0].pictures ? p[0].frames + (n - p[0].pictures) * per : n >= p.back().pictures ? p.back().frames + (n - p.back().pictures) * per
                              : a.frames + (n - a.pictures) / std::max(1e-9, b.pictures - a.pictures) * (b.frames - a.frames));
        }
        t.fps = 1 / per;
        rep.uncertain.push_back("the pictures carry no usable clock: their times are taken from the sound between them");
    }

    std::vector<Point> laid() const             // sound up to each picture, empty for raw sound
    {
        std::vector<Point> points;
        double total = 0;
        for (size_t i = 0; i < track->counts.size(); ++i) total += track->counts[i], points.push_back({double(at[i]), total});
        return points;
    }

    // Raw sound is timed by its bytes per picture. Nothing if they fit no usual rates.
    std::optional<Timing> pcm_timing(Report &rep, const Hints &h, double want, bool said)
    {
        if (!solved) return {};
        const int width = pcm_format(track->codec)->width;
        std::vector<uint64_t> bytes(every);     // in front of each picture
        for (const media::SoundRun &r : track->runs) if (at[r.gap] < every) bytes[at[r.gap]] += r.end - r.begin;
        // the hints narrow the search as long as the data goes along with them
        std::vector<Layout> fits;
        int drop = 0;
        for (; drop < 8 && fits.empty(); ++drop) {
            if ((drop & 1 && !want) || (drop & 2 && !h.rate) || (drop & 4 && !h.channels)) continue;      // the same as before
            const std::vector<int> channels = h.channels && !(drop & 4) ? std::vector<int>{h.channels} : track->channels > 2 ? std::vector<int>{track->channels} : std::vector<int>{track->channels, 3 - track->channels};
            fits = layouts(bytes, width, channels, h.rate && !(drop & 2) ? std::vector<int>{h.rate} : track->rates, want && !(drop & 1) ? std::vector<double>{want} : FPS, track->channels_open ? .0005 : .02);
        }
        if (fits.empty()) return {};
        --drop;
        if (sony.tick) {                        // the camera counted the pictures, 24 also meaning 23.976
            auto off = [&](const Layout &f) { return std::fabs(f.fps / sony.tick - 1) >= .002; };
            if (!std::all_of(fits.begin(), fits.end(), off)) std::erase_if(fits, off);
        }
        if (said && drop & 1) rep.uncertain.push_back("pictures and sound do not fit " + pps(want) + " pictures per second: left out");
        if (drop & 2) rep.uncertain.push_back(text("the sound does not fit %d Hz: left out", h.rate));
        Timing t{0, 25, 0, fits[0].channels};
        auto only = [&] { std::erase_if(fits, [&](const Layout &f) { return f.channels != t.channels; }); };
        if (const auto k = std::find_if(fits.begin(), fits.end(), [&](const Layout &f) { return f.channels != t.channels; }); track->channels_open && k != fits.end())
            t.channels = ask_channels(rep, {{fits[0].channels, fits[0].rate}, {k->channels, k->rate}}, t.channels);
        only();
        t.rate = fits[0].rate;
        std::vector<int> rates;
        std::vector<std::string> details;
        for (const Layout &f : fits) if (rates.size() < 4 && std::find(rates.begin(), rates.end(), f.rate) == rates.end()) rates.push_back(f.rate), details.push_back(spoken(f.fps) + " pictures per second");
        if (rates.size() > 1) {
            t.rate = ask_rate(rep, rates, t.rate, t.channels, details);
            if (!answered.count("rate")) rep.uncertain.push_back(text("raw sound taken as %d Hz, could be any of [", t.rate) + list(rates) + "]: listen for pitch");
        }
        t.fps = std::find_if(fits.begin(), fits.end(), [&](const Layout &f) { return f.rate == t.rate; })->fps;
        if (!want || drop & 1) t.fps = exact_fps(bytes, width * t.channels, t.rate, t.fps);
        t.skip = std::llrint(double(first) / t.fps * t.rate);
        return t;
    }

    // Raw sound does not say how many channels it has, so the user's word counts.
    int pcm_channels(Report &rep, const Hints &h)
    {
        if (!pcm_format(track->codec)) return track->channels;
        if (h.channels > 0 && h.channels <= 8) return h.channels;
        return track->channels_open ? ask_channels(rep, {{track->channels, track->rates[0]}, {3 - track->channels, track->rates[0]}}, track->channels) : track->channels;
    }

    int ask_channels(Report &rep, const std::map<int, int> &rates, int now)      // rates: by channels, for listening
    {
        Question q;
        q.topic = "channels"; q.suggested = now;
        q.text = "Which one sounds right?"; q.why = "Raw sound does not say how many channels it has, and here one and two sound possible.";
        for (const auto &[c, rate] : rates) q.options.push_back({double(c), c == 1 ? "Mono" : "Stereo", hz(rate), {}, cb.ask && !asked.count("channels") ? sample(rate, c) : std::vector<uint8_t>()});
        const int c = int(std::clamp(ask(rep, std::move(q)), 0.0, 9.0));
        if (!answered.count("channels")) rep.uncertain.push_back(std::string("raw sound taken as ") + (now == 1 ? "mono" : "stereo") + ", but it could be the other");
        return c == 1 || c == 2 ? c : now;
    }

    static std::string list(const std::vector<int> &v)
    {
        std::string s;
        for (int x : v) s += (s.empty() ? "" : ", ") + text("%d", x);
        return s;
    }

    int ask_rate(Report &rep, const std::vector<int> &rates, int now, int channels, const std::vector<std::string> &details = {})
    {
        if (rates.size() < 2) return now;
        Question q;
        q.topic = "rate"; q.suggested = now;
        q.text = "Which one sounds right?"; q.why = "The sound itself does not say how fast it has to be played.";
        for (size_t i = 0; i < rates.size(); ++i) q.options.push_back({double(rates[i]), hz(rates[i]), details.empty() ? "" : details[i], {}, cb.ask && !asked.count("rate") ? sample(rates[i], channels) : std::vector<uint8_t>()});
        const double v = ask(rep, std::move(q));
        return std::find(rates.begin(), rates.end(), int(std::clamp(v, 0.0, 1e6))) != rates.end() ? int(v) : now;
    }

    double ask_fps(Report &rep, double now)
    {
        Question q;
        q.topic = "fps"; q.kind = Question::number; q.suggested = now;
        q.text = "How many pictures per second did the camera record?"; q.why = "The pictures carry no usable clock. A wrong value only makes the film run too fast or too slow.";
        for (double f : {24, 25, 30, 50, 60}) q.options.push_back({f, plain(f), "", {}, {}});
        const double v = ask(rep, std::move(q));
        return v > 0 && v < 1000 ? usual(v) : now;
    }

    // Several pairs of rates explain the file equally well.
    void ask_pair(Report &rep, const std::vector<Fit> &fits, Timing &t)
    {
        std::vector<Fit> close;
        for (const Fit &f : fits) if (f.score - fits[0].score < .1) close.push_back(f);
        const bool rate = close[1].rate != close[0].rate;
        Question q;
        q.topic = rate ? "rate" : "fps"; q.suggested = rate ? t.rate : t.fps;
        q.text = rate ? "Which one sounds right?" : "How many pictures per second did the camera record?";
        q.why = "Pictures and sound fit together in more than one way.";
        for (const Fit &f : close) {
            const double v = rate ? f.rate : f.fps;
            if (std::any_of(q.options.begin(), q.options.end(), [&](const Choice &c) { return c.value == v; })) continue;
            q.options.push_back({v, rate ? hz(f.rate) : spoken(f.fps), rate ? spoken(f.fps) + " pictures per second" : hz(f.rate), {}, {}});
            if (rate && cb.ask && !asked.count("rate")) q.options.back().wav = sample(f.rate, t.channels);
        }
        const double v = ask(rep, std::move(q));
        for (const Fit &f : close) if (std::fabs((rate ? f.rate : f.fps) / v - 1) < 4e-4) { t.rate = f.rate; t.fps = f.fps; return; }
    }

    // ---- output ----

    bool failed(Report &rep, const std::string &error) { rep.status = "failed"; rep.error = error; return false; }

    // What the new file should be: as told, or like the input. Empty if neither says. web/app.js asks for all names not known here.
    std::string wanted() const
    {
        if (!opt.hints.container.empty()) return opt.hints.container;
        std::string end = opt.file.substr(opt.file.rfind('.') + 1);
        for (char &c : end) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        return end == "mp4" || end == "m4v" || end == "m4a" ? "mp4" : end == "mov" || end == "qt" ? "mov" : end == "mkv" || end == "webm" || end == "mka" ? "mkv" : "";
    }

    // The wanted kind of file if it has a place for what was found, or else the one that has. `not_in`: what does not fit there
    Into settle_kind(const std::string &other, const std::function<std::string(const std::string &)> &not_in)
    {
        const std::string want = wanted(), odd = want.empty() ? "" : not_in(want), use = want.empty() || !odd.empty() ? other : want;
        auto upper = [](std::string s) { for (char &c : s) if (c >= 'a') c -= 'a' - 'A'; return s; };
        tell("output", use, Sure::yes, "The new file is an " + upper(use) + (odd.empty() ? "." : ", because " + odd + " does not belong into an " + upper(want) + "."));
        return use == "mp4" ? Into::mp4 : use == "mov" ? Into::mov : Into::mkv;
    }
    static std::string named(Into i, bool pictures) { return pictures ? i == Into::mp4 ? "recovered.mp4" : i == Into::mov ? "recovered.mov" : "recovered.mkv" : i == Into::mkv ? "recovered.mka" : "recovered.m4a"; }
    static const char *format(Into i) { return i == Into::mp4 ? "mp4" : i == Into::mov ? "mov" : "matroska"; }

    bool write_media(Report &rep, Config cfg, const Timing &t)
    {
        w.stage("write");
        Film film;
        Loaded now;
        media::VideoSource v;
        const bool video = rep.video.has_value();
        if (video && hevc) film = hevc->film();
        else if (video && clip) film = t.clock.empty() ? clip->film(w, clip->clock, clip->fps / t.fps) : clip->film(w, t.clock, 1);
        else if (video) {
            film.codec = "h264";
            for (size_t p : order(ix.heads(), cfg)) film.order.push_back(int64_t(p));
            cfg.reorder = int(std::min<int64_t>(media::reorder_delay(film.order), cfg.max_refs));
            film.headers = cfg.headers();
            film.picture = [&](size_t i, media::Picture &out) {
                now = w.load(ix, {&ix.pics[i], 1});
                out = now.pics[0];
                return true;
            };
        }
        if (video) {
            v.codec = film.codec; v.headers = film.headers; v.order = film.order; v.fps = media::Rate::of(t.fps);
            v.whole = film.whole; v.keys = film.keys; v.times = film.times;
            v.picture = [&](size_t i, media::Picture &out) {
                if (i % 64 == 0) w.check(), w.progress("write", i, film.order.size());
                return film.picture(i, out);
            };
        }
        const Into into = !video ? wanted() == "mkv" ? Into::mkv : Into::mp4 : settle_kind(film.mov ? "mov" : "mkv", [&](const std::string &x) {
            return (x == "mkv" && film.mov) || (x == "mp4" && clip && clip->codec != "mpeg4") ? clip->title : std::string();
        });
        std::deque<Feed> sounds;
        std::vector<media::SoundSource> sources;
        if (rep.audio) sounds.emplace_back(w, *track, runs, t.rate, t.channels, t.skip, into);
        if (rep.audio) for (size_t i = 0; i < rest.size(); ++i) sounds.emplace_back(w, rest[i].sound, rest[i].runs, t.rate, channels_of(rest[i], t.channels), t.skips[i], into);
        for (const Feed &f : sounds) sources.push_back(f.source);
        Output o = create(named(into, video));
        if (!o.to) return failed(rep, "cannot write " + o.name);
        const media::Written done = media::write(*o.to, format(into), v, sources);
        if (!done.error.empty()) return failed(rep, "writing " + o.name + " failed: " + done.error);
        int64_t dropped = 0;
        for (size_t i = 0; i < sounds.size(); ++i) {
            Report::Audio &a = i ? rep.more_audio[i - 1] : *rep.audio;
            a.samples = std::max<int64_t>(0, a.samples - sounds[i].dropped() * 1024);
            dropped += sounds[i].dropped();
        }
        if (dropped) rep.uncertain.push_back(text("%lld pieces looked like sound but were not: left out", static_cast<long long>(dropped)));
        rep.outputs.push_back(o.name);
        return true;
    }

    bool write_wav(Report &rep, const Timing &t)
    {
        Output o = create("audio.wav");
        if (!o.to) return failed(rep, "cannot write " + o.name);
        const size_t ch = size_t(t.channels);
        uint64_t bytes = 0;
        bool ok = o.to->write(0, wav_head(t.rate, t.channels, 0));
        Player p(w, *track, runs, t.channels);
        size_t skip = size_t(p.frames.skip(t.skip)) * ch;
        for (std::vector<int32_t> x; p.next(x);) {
            const size_t cut = std::min(skip, x.size());
            skip -= cut;
            std::vector<uint8_t> b;
            for (size_t i = cut; i < x.size(); ++i) put(b, uint32_t(x[i]), 2);
            ok = ok && o.to->write(44 + bytes, b);
            bytes += b.size();
        }
        ok = ok && o.to->write(0, wav_head(t.rate, t.channels, bytes));
        if (!ok) return failed(rep, "cannot write " + o.name);
        rep.outputs.push_back(o.name);
        if (!rest.empty()) rep.uncertain.push_back("audio.wav holds only the first of the sound tracks");
        return true;
    }

    // All sound tracks of what is copied.
    static std::vector<Report::Audio> tracks_of(const Streams &s)
    {
        std::vector<Report::Audio> all{{s.sound, s.channels, s.rate, 0, 1}};
        all.insert(all.end(), s.more.begin(), s.more.end());
        return all;
    }
    void copied(Report &rep, const Streams &s, const char *format, const media::Copied &c) const
    {
        size_t k = 0;
        for (Report::Audio &a : tracks_of(s)) {
            const bool in = media::fits(format, a.codec);
            if (in && k < c.samples.size()) a.samples = c.samples[k++];
            if (!rep.audio) rep.audio = a;
            else if (in) rep.more_audio.push_back(a);
            else rep.uncertain.push_back("a sound track with " + title(a.codec) + " has no place in the new file: left out");
        }
    }

    // Everything is in there already, so hints can only leave something out.
    void finish_streams(Report &rep)
    {
        const Hints &h = opt.hints;
        const Streams &s = *streams;
        const bool pictures = !s.picture.empty() && !h.sound_only, sound = !s.sound.empty() && (!h.video_only || h.sound_only);
        if (!pictures && !sound) { rep.status = "nothing found"; return; }
        auto check = [&](const char *what, double want, double have) { if (want > 0 && have > 0 && std::fabs(want / have - 1) > .002) rep.uncertain.push_back(std::string("the file itself says that the ") + what + " is " + spoken(have) + ", not " + spoken(want) + ": left out"); };
        if (pictures) {
            tell("video", s.picture, Sure::yes, "The video is " + title(s.picture) + ".");
            tell("size", text("%dx%d", s.width, s.height), Sure::yes, text("The picture is %d x %d.", s.width, s.height));
            check("width", h.width, s.width); check("height", h.height, s.height);
            if (s.first) tell("damage", text("%zu", s.first), Sure::yes, text("%zu pictures at the start have to be left out: the full picture they build on is missing.", s.first));
        }
        if (sound) {
            std::vector<Heard> all;
            for (const Report::Audio &a : tracks_of(s)) all.push_back({title(a.codec) + text(" with %d Hz", a.rate), a.channels});
            tell("sound", s.sound, Sure::yes, sentence(all));
            check("sample rate", h.rate, s.rate); check("number of channels", h.channels, s.channels); check("number of sound tracks", h.tracks, double(all.size()));
        }
        auto not_in = [&](const std::string &x) {
            const char *f = x == "mkv" ? "matroska" : x.c_str();
            if (pictures && !media::fits(f, s.picture)) return title(s.picture);
            if (sound) for (const Report::Audio &a : tracks_of(s)) if (!media::fits(f, a.codec)) return title(a.codec);
            return std::string();
        };
        const Into into = pictures ? settle_kind("mkv", not_in) : wanted() != "mkv" && not_in("mp4").empty() ? Into::mp4 : Into::mkv;
        w.stage("write");
        Output o = create(named(into, pictures));
        if (!o.to) { failed(rep, "cannot write " + o.name); return; }
        const media::Copied c = s.write(*o.to, format(into), pictures, sound);
        if (!c.error.empty()) { failed(rep, "writing " + o.name + " failed: " + c.error); return; }
        rep.outputs.push_back(o.name);
        if (c.refused) rep.uncertain.push_back(text("%zu damaged piece%s had to be left out", c.refused, c.refused == 1 ? "" : "s"));
        if (pictures) {
            Report::Video v;
            v.codec = s.picture; v.width = s.width; v.height = s.height; v.pictures = c.pictures; v.fps = c.fps;
            tell("pictures", text("%zu", v.pictures), Sure::yes, text("%zu pictures can be shown.", v.pictures));
            tell("fps", pps(v.fps), Sure::yes, spoken(v.fps) + " pictures per second.");
            check("picture rate", h.fps, v.fps);
            rep.video = std::move(v);
        }
        if (sound) copied(rep, s, format(into), c);
        if (opt.wav && sound) rep.uncertain.push_back("no audio.wav written: the sound was copied as it is");
        rep.status = "recovered";
    }

    // Sound that cannot be put between the pictures here, but that brings its own times.
    bool write_beside(Report &rep)
    {
        if (!beside || beside->sound.empty() || (opt.hints.video_only && !opt.hints.sound_only)) return true;
        if (track) {                            // AAC, which goes with the pictures
            for (const Report::Audio &a : tracks_of(*beside)) if (a.codec != "aac") rep.uncertain.push_back("there is also a sound track with " + title(a.codec) + ": left out");
            return true;
        }
        Output o = create("sound.mkv");
        if (!o.to) return failed(rep, "cannot write " + o.name);
        const media::Copied c = beside->write(*o.to, "matroska", false, true);
        if (!c.error.empty()) return failed(rep, "writing " + o.name + " failed: " + c.error);
        rep.outputs.push_back(o.name);
        copied(rep, *beside, "matroska", c);
        tell("sound", beside->sound, Sure::yes, (beside->more.empty() ? "The sound is " : text("There are %zu sound tracks, the first is ", beside->more.size() + 1)) + title(beside->sound) + text(" with %d Hz. It is in a file of its own.", beside->rate));
        return true;
    }

    bool write_telemetry(Report &rep)
    {
        if (!gopro || gopro.telemetry.empty()) return true;
        Output o = create("telemetry.gpmf");
        uint64_t size = 0;
        bool ok = o.to != nullptr;
        std::vector<uint8_t> b;
        for (const auto &[from, to] : gopro.telemetry) {
            b.resize(size_t(to - from));
            ok = ok && w.src.read(from, b.data(), b.size()) == b.size() && o.to->write(size, b);
            size += b.size();
        }
        if (!ok) return failed(rep, "cannot write " + o.name);
        rep.outputs.push_back(o.name);
        return true;
    }

    void finish(Report &rep)
    {
        const Hints &h = opt.hints;
        rep = base;
        if (refused) rep.uncertain.push_back("the decoder settings stored in the file do not fit its pictures, probably they belong to another recording: left out");
        answered.clear();
        for (const auto &x : h.set) answered.insert(x.first);
        if (streams) return finish_streams(rep);
        const std::string codec = h.codec == "h265" ? "hevc" : h.codec;
        if (solved && !codec.empty() && codec != (clip ? clip->codec : hevc ? "hevc" : "h264")) rep.uncertain.push_back("the video is " + (clip ? clip->title : hevc ? "HEVC" : "H.264") + ", not " + h.codec + " as given");
        Config cfg;
        if (solved && !h.sound_only) { if (hevc) hevc->report(rep, h, talk(rep)); else if (clip) clip->report(w, rep, h, talk(rep)); else cfg = pictures(rep); }
        if (!h.video_only || h.sound_only) listen();
        const bool sound = track && (!h.video_only || h.sound_only);
        if (!sound && listened && solved && !h.video_only && !(beside && !beside->sound.empty())) {
            uint64_t other = 0;
            for (const auto &g : gaps) other += g.second - g.first;
            if (other > rep.bytes / 100) {
                rep.uncertain.push_back(text("%.0f%% of the file lies between the pictures and is no sound I know", 100 * double(other) / double(rep.bytes)));
                tell("sound", "unknown", Sure::unsure, "There is other data between the pictures, but it is not a kind of sound I can read yet.");
                rep.missing = "sound";
            }
        }
        if (!sound && !rep.video && beside && !beside->sound.empty() && !h.video_only) {
            if (!h.sound_only) rep.missing = "pictures", rep.uncertain.push_back("there are H.264 or HEVC pictures, but their settings could not be worked out");
            if (write_beside(rep)) rep.status = "recovered";
            return;
        }
        if (!sound && !rep.video) {
            rep.status = seems.empty() ? "nothing found" : "identified only";
            if (!seems.empty()) tell("container", seems, Sure::likely, rep.looks = "This looks like " + seems + ", but I found nothing in it that I could recover.");
            return;
        }
        if (!solved && !container.empty()) rep.missing = "pictures";
        if (!solved) rep.uncertain.push_back("no pictures found that I know, only sound");
        if (sound) count_tracks(rep);
        // the rates belong together, so the sound is used for the picture rate even if only the pictures are wanted
        Timing t = timing(rep);
        t.skips.assign(rest.size(), t.skip);
        if (sound) for (size_t i = 0; i <= rest.size(); ++i) if (auto s = known_skip(i)) (i ? t.skips[i - 1] : t.skip) = rep.video ? *s : std::max<int64_t>(0, *s);
        if (sound && silent) rep.uncertain.push_back("the sound is nothing but silence, its format is what this make always uses");
        if (sound && h.channels && h.channels != t.channels) rep.uncertain.push_back(text("the sound does not fit %d channels, it has %d: left out", h.channels, t.channels));
        if (rep.video) {
            rep.video->fps = t.fps;
            tell("fps", pps(t.fps), sound ? Sure::likely : Sure::unsure, spoken(t.fps) + " pictures per second.");
        }
        if (sound) {
            const bool open = (rep.choices.count("rate") && !answered.count("rate")) || (rep.choices.count("channels") && !answered.count("channels"));
            auto entry = [&](const media::Places &s, const std::vector<Run> &r, int channels, int64_t skip) { return Report::Audio{s.codec, channels, t.rate, std::max<int64_t>(0, samples_in(s, r, channels) - std::max<int64_t>(0, skip)), s.clean}; };
            rep.audio = entry(*track, runs, t.channels, t.skip);
            std::vector<Heard> all{{spoken(*track) + text(" with %d Hz", t.rate), t.channels}};
            for (const Other &o : rest) rep.more_audio.push_back(entry(o.sound, o.runs, channels_of(o, t.channels), t.skips[rep.more_audio.size()])), all.push_back({all[0].kind, rep.more_audio.back().channels});
            tell("sound", track->codec, (pcm_format(track->codec) && open) || (rep.choices.count("tracks") && !answered.count("tracks")) ? Sure::likely : Sure::yes, sentence(all));
            doubt_tracks(rep, t.fps, t.rate, t.channels);
        }
        if (!write_media(rep, cfg, t) || (sound && opt.wav && !write_wav(rep, t)) || !write_beside(rep) || !write_telemetry(rep)) return;
        rep.status = "recovered";
    }
};

Recovery::Recovery(Source &src, Options options, Callbacks callbacks, Open open) : state(new State(src, std::move(options), std::move(callbacks), std::move(open))) {}
Recovery::~Recovery() = default;

Report Recovery::run()
{
    return state->guarded([&](Report &r) {
        if (state->ran) { r.status = "failed"; r.error = "already done: use again()"; return; }
        state->ran = true;
        state->search();
        state->searched = true;
        state->finish(r);
    });
}

Report Recovery::again(const Hints &hints)
{
    return state->guarded([&](Report &r) {
        if (!state->searched || !state->base.bytes) { r.status = "failed"; r.error = "nothing to go on with"; return; }
        state->opt.hints = hints;
        state->finish(r);
    });
}

}
