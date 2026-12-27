// The recovery as web/worker.js uses it. Its messages are built in messages.h.
#include "browser_file.h"
#include "messages.h"
#include <emscripten/bind.h>
#include <emscripten/val.h>
#include <optional>

using namespace uncorrupt;
using emscripten::val;

namespace {

struct Make {
    using Value = val;
    val object() const { return val::object(); }
    val array() const { return val::array(); }
    void push(val &list, const val &v) const { list.call<void>("push", v); }
    val buffer(const std::vector<uint8_t> &v) const      // a copy the page can keep
    {
        return val::global("Uint8Array").new_(val(emscripten::typed_memory_view(v.size(), v.data())))["buffer"];
    }
};

Callbacks callbacks(const val &emit) { return Messages<Make>{[=](const val &m) { emit(m); }}.callbacks(); }

Hints hints(const val &v)
{
    Hints h;
    auto number = [&](const char *name) { const val x = v[name]; return x.isNumber() ? x.as<double>() : 0; };
    h.video_only = v["videoOnly"].isTrue(); h.sound_only = v["soundOnly"].isTrue();
    if (v["codec"].isString()) h.codec = v["codec"].as<std::string>();
    if (v["container"].isString()) h.container = v["container"].as<std::string>();
    h.width = int(number("width")); h.height = int(number("height")); h.tracks = int(number("tracks")); h.channels = int(number("channels")); h.rate = int(number("rate"));
    h.fps = number("fps");
    if (const val set = v["set"]; !set.isUndefined() && !set.isNull()) {
        const val names = val::global("Object").call<val>("keys", set);
        for (int i = 0, n = names["length"].as<int>(); i < n; ++i) h.set[names[i].as<std::string>()] = int(set[names[i]].as<double>());
    }
    return h;
}

Options options(const std::string &file, const val &h)
{
    Options o;
    o.hints = hints(h); o.threads = 1; o.file = file;
    return o;
}

class Engine {
public:
    // reference: a second file, or -1
    Engine(int file, int reference, const std::string &name, const val &h, const val &emit) : in(file), r(in, with(options(name, h), reference), callbacks(emit), folder("/out")) {}
    std::string run() { return json(r.run()); }
    std::string again(const val &h) { return json(r.again(hints(h))); }
private:
    Options with(Options o, int reference) { if (reference >= 0) o.reference = &like.emplace(reference); return o; }
    BrowserFile in;
    std::optional<BrowserFile> like;
    Recovery r;
};

}

EMSCRIPTEN_BINDINGS(engine)
{
    emscripten::class_<Engine>("Engine").constructor<int, int, const std::string &, const val &, const val &>().function("run", &Engine::run).function("again", &Engine::again);
}
