#include "work.h"
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <thread>

namespace uncorrupt {

size_t Watched::read(uint64_t at, uint8_t *to, size_t n)
{
    if (stage && (at < last || at - last >= 8 << 20)) {
        last = at;
        if (cb.cancelled && cb.cancelled()) throw Cancelled();
        if (cb.progress) cb.progress(stage, at, size());
    }
    return src->read(at, to, n);
}

std::vector<Slice> Index::heads() const
{
    std::vector<Slice> out;
    out.reserve(pics.size());
    for (size_t i = 0; i < pics.size(); ++i) out.push_back(head(i));
    return out;
}

Work::Work(Source &s, const Callbacks &cb, unsigned threads) : src(s, cb), cb(cb), threads(std::max(1u, threads)) {}

void Work::each(size_t n, const std::function<void(size_t)> &f, unsigned most) const
{
    std::atomic<size_t> next = 0;
    std::atomic<bool> stop = false;
    std::exception_ptr error;
    std::mutex lock;
    auto work = [&](bool caller) {
        try {
            for (size_t i; !stop && (i = next++) < n;) {
                if (caller) check();            // callbacks belong to this thread
                f(i);
            }
        } catch (...) {
            const std::lock_guard<std::mutex> hold(lock);
            if (!error) error = std::current_exception();
            stop = true;
        }
    };
    std::vector<std::thread> pool;
    const size_t count = std::min<size_t>({threads, most, n});
    try { for (size_t i = 1; i < count; ++i) pool.emplace_back(work, false); }
    catch (const std::system_error &) {}        // fewer threads, same result
    work(true);
    for (std::thread &t : pool) t.join();
    if (error) std::rethrow_exception(error);
}

Index Work::index(std::vector<Unit> units)
{
    Index ix;
    for (const Unit &u : units) {
        const Slice s = read_slice(src, u);
        if (AVC.vcl(s.header)) ix.vcl.push_back(u), ix.slices.push_back(s);
    }
    ix.units = std::move(units);
    ix.pics = pictures(ix.slices);
    return ix;
}

Loaded Work::load(const Index &ix, std::span<const Picture> pics)
{
    Loaded l;
    size_t total = 0, at = 0;
    for (const Picture &p : pics) for (size_t i = p.first; i < p.first + p.count; ++i) total += size_t(ix.vcl[i].size);
    l.store.resize(total);
    for (const Picture &p : pics) {
        l.pics.emplace_back();
        for (size_t i = p.first; i < p.first + p.count; ++i) {
            const Unit &u = ix.vcl[i];
            if (src.read(u.data(), l.store.data() + at, size_t(u.size)) != u.size) throw std::runtime_error("the input file became shorter");
            l.pics.back().push_back({l.store.data() + at, size_t(u.size)});
            at += size_t(u.size);
        }
    }
    return l;
}

media::Verdict judge(const Config &c, std::span<const media::Picture> pics, size_t keep, bool log)
{
    return media::judge(c.headers(), c.width_mbs, c.height_mbs, pics, keep, log);
}

unsigned crowd(const Config &c) { return std::max(1u, unsigned((uint64_t(1) << 30) / (uint64_t(c.width_mbs) * uint64_t(c.height_mbs) * 384 * 20))); }

std::string text(const char *format, ...)
{
    char b[600];
    va_list a;
    va_start(a, format);
    vsnprintf(b, sizeof b, format, a);
    va_end(a);
    return b;
}

}
