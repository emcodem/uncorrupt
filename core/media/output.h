// What everything that writes a file has in common. Only for the inside of this library.
#pragma once
#include "ffmpeg.h"
#include <algorithm>

namespace uncorrupt::media {
struct Output {                              // closes the file whatever happens
    AVFormatContext *c = nullptr;
    ~Output() {
        if (c && c->pb && !(c->flags & AVFMT_FLAG_CUSTOM_IO)) avio_closep(&c->pb);
        avformat_free_context(c);
    }
};

struct Fail { std::string what; };

struct Bridge {                              // lets FFmpeg write into a Sink
    Sink &to;
    int64_t at = 0, size = 0;
    AVIOContext *io;
    explicit Bridge(Sink &to) : to(to) {
        const int block = 1 << 18;
        void *b = av_malloc(block);
        io = b ? avio_alloc_context(static_cast<uint8_t *>(b), block, 1, this, nullptr, put, seek) : nullptr;
        if (!io) { av_free(b); throw std::bad_alloc(); }
    }
    ~Bridge() { av_freep(&io->buffer); avio_context_free(&io); }
    Bridge(const Bridge &) = delete;
    Bridge &operator=(const Bridge &) = delete;
    static int put(void *self, const uint8_t *data, int n) {
        Bridge &s = *static_cast<Bridge *>(self);
        try { if (!s.to.write(uint64_t(s.at), Bytes(data, size_t(n)))) return AVERROR(EIO); }
        catch (...) { return AVERROR(EIO); }      // must not unwind through C
        s.size = std::max(s.size, s.at += n);
        return n;
    }
    static int64_t seek(void *self, int64_t to, int whence) {
        Bridge &s = *static_cast<Bridge *>(self);
        if (whence & AVSEEK_SIZE) return s.size;
        whence &= ~AVSEEK_FORCE;
        to += whence == SEEK_CUR ? s.at : whence == SEEK_END ? s.size : 0;
        return to < 0 ? AVERROR(EINVAL) : s.at = to;
    }
};

inline int check(int r, const char *what) {
    char text[AV_ERROR_MAX_STRING_SIZE];
    if (r < 0) throw Fail{std::string(what) + ": " + av_make_error_string(text, sizeof text, r)};
    return r;
}

// Runs f(io) with the sink behind FFmpeg's interface and puts what goes wrong into words.
template <class F> std::string guard(Sink *to, F f) {
    std::vector<std::string> said;
    LogScope scope(nullptr, said);
    try {
        std::optional<Bridge> bridge;
        if (to) bridge.emplace(*to);
        f(bridge ? bridge->io : nullptr);
        if (bridge) { avio_flush(bridge->io); check(bridge->io->error, "write"); }
    } catch (const Fail &e) {
        if (said.empty()) return e.what;
        return e.what + " (" + said.back().substr(0, said.back().find_last_not_of("\r\n ") + 1) + ")";
    }
    return "";
}
}
