// What the engine tells, as the messages web/PROTOCOL.md describes. Used by the web page and by the window program in gui/.
#pragma once
#include "recover.h"

namespace uncorrupt {

// M makes the values: the type Value with set(name, x), and object(), array(), push(array, value) and buffer(bytes).
template <class M> struct Messages {
    using Value = typename M::Value;
    std::function<void(const Value &)> emit;
    M make{};

    Value message(const char *type) const
    {
        Value m = make.object();
        m.set("type", std::string(type));
        return m;
    }
    void put(Value &m, const Rgba &p) const { m.set("width", p.width); m.set("height", p.height); m.set("rgba", make.buffer(p.data)); }

    Callbacks callbacks() const
    {
        const Messages &self = *this;
        Callbacks cb;
        cb.progress = [=](const char *stage, uint64_t done, uint64_t total) {
            Value m = self.message("progress");
            m.set("stage", std::string(stage)); m.set("done", double(done)); m.set("total", double(total));
            self.emit(m);
        };
        cb.found = [=](const char *key, const std::string &value, Sure sure, const std::string &text) {
            Value m = self.message("found");
            m.set("key", std::string(key)); m.set("value", value); m.set("sure", std::string(name(sure))); m.set("text", text);
            self.emit(m);
        };
        cb.preview = [=](const std::string &key, const std::string &label, const Rgba &picture) {
            Value m = self.message("preview");
            m.set("key", key); m.set("label", label);
            self.put(m, picture);
            self.emit(m);
        };
        // The search does not wait for a person: it goes on with the suggestion, and the answer comes through again().
        cb.ask = [=](const Question &q) -> std::optional<double> {
            Value m = self.message("question"), options = self.make.array();
            for (const Choice &c : q.options) {
                Value o = self.make.object();
                o.set("value", c.value); o.set("label", c.label);
                if (!c.detail.empty()) o.set("detail", c.detail);
                if (c.preview) { Value p = self.make.object(); self.put(p, *c.preview); o.set("preview", p); }
                if (!c.wav.empty()) o.set("audio", self.make.buffer(c.wav));
                self.make.push(options, o);
            }
            m.set("topic", q.topic); m.set("setting", q.setting); m.set("text", q.text); m.set("why", q.why);
            m.set("kind", std::string(q.kind == Question::number ? "number" : "choice"));
            m.set("options", options); m.set("suggested", q.suggested);
            self.emit(m);
            return std::nullopt;
        };
        return cb;
    }
};

}
