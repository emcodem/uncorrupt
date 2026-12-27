#include "clip.h"
#include "play.h"
#include <numeric>

namespace uncorrupt {

void Clip::report(Work &w, Report &rep, const Hints &h, const Talk &talk)
{
    bool guessed = false, asked = false;
    int x = width, y = height, now = value;
    if (full_width) {
        int right = full_width - width, bottom = full_height - height;
        guessed = talk.crop(full_width, full_height, 2, 2, right, bottom);
        x = full_width - right; y = full_height - bottom;
    } else for (const auto &[what, want, have] : {std::tuple{"width", h.width, width}, {"height", h.height, height}})
        if (want && want != have) rep.uncertain.push_back(text("the %s of %d does not fit the pictures, which say %d: left out", what, want, have));
    for (const auto &[name, v] : h.set) {
        if (!setting.empty() && name == setting && (v == 0 || v == 1)) now = v, asked = true;
        else rep.uncertain.push_back(text("setting %s=%d is not possible: left out", name.c_str(), v));
    }
    auto last = [&](const std::vector<uint8_t> &head, size_t most, bool first) {      // the first or last picture out of some
        media::Trial dec(codec, head);
        std::optional<Rgba> out;
        std::optional<media::Image> im;
        for (size_t i = 0; i < std::min(most, shots.size()) && !(first && im); ++i) for (media::Image &m : dec.feed(read(w.src, shots[i].begin, shots[i].end)).images) im = std::move(m);
        if (im) out = thumbnail(*im, codec == "mjpeg");
        return out;
    };
    talk.tell("video", codec, Sure::yes, "The video is " + title + ".");
    talk.tell("size", text("%dx%d", x, y), guessed ? Sure::likely : Sure::yes, text("The picture is %d x %d.", x, y));
    talk.tell("pictures", text("%zu", shots.size()), Sure::yes, text("%zu pictures can be shown.", shots.size()));
    if (first) talk.tell("damage", text("%zu", first), Sure::yes, text("%zu pictures at the start have to be left out: the full picture they build on is missing.", first));
    if (guessed) rep.uncertain.push_back(text("cropping to %dx%d is a guess from common sizes", x, y));
    if (make) headers = make(x, y, now);
    if (w.cb.preview) if (auto p = last(headers, 3, true)) w.cb.preview("first", "The first picture", *p);
    if (!setting.empty()) {
        const bool open = !sure && !asked;
        talk.judged(open ? std::vector<std::string>{setting} : std::vector<std::string>());
        if (open) {
            rep.uncertain.push_back(text("quantiser type %d was a close call: if colours or contrast drift, try the other with --set %s=%d", now, setting.c_str(), 1 - now));
            now = talk.ask("contrast", setting.c_str(), {0, 1}, now, [&](const std::vector<int> &values) {
                std::vector<std::optional<Rgba>> out;
                for (int v : values) out.push_back(last(make(x, y, v), 60, false));      // the wrong one drifts away
                return out;
            });
            headers = make(x, y, now);
        }
    }
    Report::Video v;
    v.codec = codec; v.width = x; v.height = y; v.pictures = shots.size();
    if (!setting.empty()) v.config = {{setting, {now}}};
    for (const auto &c : config) v.config.push_back({c.first, {c.second}});
    rep.video = std::move(v);
}

Film Clip::film(Work &w, const std::vector<double> &times, double pace) const
{
    Film f;
    f.codec = codec; f.headers = headers; f.whole = true; f.mov = mov;
    f.order.resize(shots.size());
    std::iota(f.order.begin(), f.order.end(), 0);
    for (const Shot &s : shots) f.keys.push_back(s.key);
    if (!times.empty()) {
        std::vector<int64_t> sorted = f.order;
        std::stable_sort(sorted.begin(), sorted.end(), [&](int64_t a, int64_t b) { return times[shots[size_t(a)].number] < times[shots[size_t(b)].number]; });
        const double start = times[shots[size_t(sorted[0])].number];
        for (size_t i = 0; i < sorted.size(); ++i) f.order[size_t(sorted[i])] = int64_t(i);
        for (const Shot &s : shots) f.times.push_back((times[s.number] - start) * pace);
    }
    auto now = std::make_shared<std::vector<uint8_t>>();
    f.picture = [this, &w, now](size_t i, media::Picture &out) {
        *now = read(w.src, shots[i].begin, shots[i].end);
        out = {*now};
        return true;
    };
    return f;
}

}
