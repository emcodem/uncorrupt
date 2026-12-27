// Shared by the steps: worker threads, cancelling, and pictures loaded only while they are looked at.
#pragma once
#include "recover.h"
#include "../analysis/infer.h"
#include <atomic>

namespace uncorrupt {

struct Cancelled {};

// The input, reporting how far a pass over it has come.
class Watched : public Source {
public:
    Watched(Source &src, const Callbacks &cb) : src(&src), cb(cb) {}
    uint64_t size() const override { return src->size(); }
    size_t chunk() const override { return src->chunk(); }
    void use(Source &other) { src = &other; }
    size_t read(uint64_t at, uint8_t *to, size_t n) override;
    const char *stage = nullptr;                // what is reported, if anything
private:
    Source *src;
    const Callbacks &cb;
    uint64_t last = 0;
};

struct Loaded {                                 // the bytes of some pictures
    std::vector<uint8_t> store;
    std::vector<media::Picture> pics;
};

struct Index {                                  // the slices among some units
    std::vector<Unit> units, vcl;
    std::vector<Slice> slices;                  // of vcl
    std::vector<Picture> pics;                  // ranges in vcl
    const Slice &head(size_t pic) const { return slices[pics[pic].first]; }
    bool key(size_t pic) const { return head(pic).idr; }
    std::vector<Slice> heads() const;
};

class Work {
public:
    Work(Source &src, const Callbacks &cb, unsigned threads);
    Watched src;
    const Callbacks &cb;
    const unsigned threads;
    void check() const { if (cb.cancelled && cb.cancelled()) throw Cancelled(); }
    void progress(const char *stage, uint64_t done, uint64_t total) const { if (cb.progress) cb.progress(stage, done, total); }
    void stage(const char *name) { src.stage = nullptr; check(); progress(name, 0, 0); }
    // f(0) ... f(n - 1) in any order, on at most `most` threads including this one. Exceptions come out here.
    void each(size_t n, const std::function<void(size_t)> &f, unsigned most = ~0u) const;
    Index index(std::vector<Unit> units);
    Loaded load(const Index &ix, std::span<const Picture> pics);
};

media::Verdict judge(const Config &c, std::span<const media::Picture> pics, size_t keep = 0, bool log = false);
// A decoder holds up to 16 reference pictures, which counts for large ones: keep all decoders together near 1 GB.
unsigned crowd(const Config &c);

std::string text(const char *format, ...);      // printf into a string

}
