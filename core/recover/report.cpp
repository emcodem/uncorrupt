// report.json with the field names of the prototype.
#include "recover.h"
#include <cmath>
#include <cstdio>

namespace uncorrupt {
namespace {

std::string quoted(const std::string &s)        // plain ASCII, so that it does not matter how the file is read
{
    std::string out = "\"";
    char b[16];
    auto unit = [&](unsigned v) { snprintf(b, sizeof b, "\\u%04x", v); out += b; };
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i++]);
        if (c == '"' || c == '\\') { out += '\\'; out += char(c); continue; }
        if (c < 32) { unit(c); continue; }
        if (c < 128) { out += char(c); continue; }
        int more = c >= 0xf0 && c < 0xf5 ? 3 : c >= 0xe0 && c < 0xf0 ? 2 : c >= 0xc2 && c < 0xe0 ? 1 : 0;
        uint32_t v = more ? c & (0x3f >> more) : 0xfffd;
        for (; more; --more) {
            if (i == s.size() || (static_cast<unsigned char>(s[i]) & 0xc0) != 0x80) { v = 0xfffd; break; }
            v = v << 6 | (static_cast<unsigned char>(s[i++]) & 0x3f);
        }
        if (v < 0x10000) unit(v); else unit(0xd800 + ((v - 0x10000) >> 10)), unit(0xdc00 + ((v - 0x10000) & 0x3ff));
    }
    return out + '"';
}

std::string number(double v, int digits)
{
    if (!std::isfinite(v)) return "null";
    char b[64];
    snprintf(b, sizeof b, "%.*f", digits, v);
    std::string s = b;
    if (s.find('.') != std::string::npos) while (s.back() == '0' && s[s.size() - 2] != '.') s.pop_back();
    return s;
}

template <class V, class F> std::string array(const V &v, F f)
{
    std::string s;
    for (const auto &x : v) s += (s.empty() ? "" : ", ") + f(x);
    return "[" + s + "]";
}

}

std::string json(const Report &r)
{
    auto integer = [](int64_t v) { return std::to_string(v); };
    auto value = [](double v) { return v == std::floor(v) && std::fabs(v) < 1e9 ? std::to_string(int64_t(v)) : number(v, 3); };
    std::string s = "{\n \"file\": " + quoted(r.file) + ",\n \"bytes\": " + std::to_string(r.bytes) + ",\n \"uncertain\": " + array(r.uncertain, quoted) + ",\n \"outputs\": " + array(r.outputs, quoted);
    if (r.video) {
        const Report::Video &v = *r.video;
        const Report::Evidence &e = v.evidence;
        s += ",\n \"video\": {\n  \"codec\": " + quoted(v.codec) + ",\n  \"width\": " + integer(v.width) + ",\n  \"height\": " + integer(v.height) + ",\n  \"pictures\": " + std::to_string(v.pictures);
        if (v.codec == "hevc") s += ",\n  \"bit_depth\": " + integer(v.bit_depth) + ",\n  \"damaged\": " + std::to_string(v.damaged) + ",\n  \"evidence\": {\"inter\": " + quoted(e.inter) + ", \"keys\": " + quoted(e.keys) + ", \"exact\": " + quoted(e.exact) + "}";
        else if (v.codec == "h264") s += ",\n  \"evidence\": {\"header_bits\": " + integer(e.header_bits) + ", \"reach\": " + integer(e.reach) + ", \"nref0_clean\": " + array(e.nref0_clean, integer) + ", \"keyframes\": " + integer(e.keyframes)
           + ", \"test_frames\": " + integer(e.test_frames) + ", \"bad_frames\": " + integer(e.bad_frames) + ", \"errors\": " + integer(e.errors) + "}";
        if (!v.stored.empty()) s += ",\n  \"stored\": " + quoted(v.stored) + (v.stored == "reference" ? ",\n  \"reference\": true" : "");
        if (!v.tables.empty()) s += ",\n  \"tables\": " + quoted(v.tables);
        s += ",\n  \"config\": {";
        for (size_t i = 0; i < v.config.size(); ++i) s += (i ? ", " : "") + quoted(v.config[i].first) + ": " + (v.config[i].first == "more_pps" || v.config[i].first == "lists" ? array(v.config[i].second, integer) : integer(v.config[i].second[0]));
        s += "},\n  \"alternatives\": " + std::to_string(v.alternatives) + ",\n  \"fps\": " + number(v.fps, 3) + "\n }";
    }
    auto sound = [&](const Report::Audio &a) { return "{\"codec\": " + quoted(a.codec) + ", \"channels\": " + integer(a.channels) + ", \"rate\": " + integer(a.rate) + ", \"samples\": " + integer(a.samples) + ", \"clean\": " + number(a.clean, 3) + "}"; };
    if (r.audio) s += ",\n \"audio\": " + sound(*r.audio);
    if (!r.more_audio.empty()) s += ",\n \"more_audio\": " + array(r.more_audio, sound);
    if (!r.camera.empty()) s += ",\n \"camera\": " + quoted(r.camera);
    if (!r.labels.empty()) s += ",\n \"labels\": " + quoted(r.labels);
    if (!r.tables.empty()) s += ",\n \"tables\": " + array(r.tables, [&](const Report::TableFit &f) { return "{\"tables\": " + quoted(f.tables) + ", \"jump\": " + number(f.jump, 3) + ", \"step\": " + number(f.step, 2) + "}"; });
    if (!r.rate_candidates.empty()) s += ",\n \"rate_candidates\": " + array(r.rate_candidates, [&](const Report::RateFit &f) { return "{\"rate\": " + integer(f.rate) + ", \"fps\": " + number(f.fps, 3) + ", \"score\": " + number(f.score, 3) + "}"; });
    if (!r.choices.empty()) {
        s += ",\n \"choices\": {";
        bool first = true;
        for (const auto &[name, a] : r.choices) {
            s += (first ? "" : ", ") + quoted(name) + ": {\"used\": " + value(a.used) + ", \"values\": " + array(a.values, value) + "}";
            first = false;
        }
        s += "}";
    }
    if (!r.missing.empty()) s += ",\n \"missing\": " + quoted(r.missing);
    if (!r.looks.empty()) s += ",\n \"looks\": " + quoted(r.looks);
    if (!r.error.empty()) s += ",\n \"error\": " + quoted(r.error);
    return s + ",\n \"status\": " + quoted(r.status) + ",\n \"seconds\": " + number(r.seconds, 1) + "\n}\n";
}

}
