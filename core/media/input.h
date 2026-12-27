// Lets FFmpeg read through a function. Only for the inside of this library.
#pragma once
#include "ffmpeg.h"
#include <algorithm>

namespace uncorrupt::media {
class Input {
public:
    // format: FFmpeg's name of the demuxer, or null to find out. c stays null if the input cannot be read as that.
    Input(const Reading &from, const char *format, int flags = 0) : from(from) {
        constexpr int BUFFER = 1 << 16;
        uint8_t *buffer = static_cast<uint8_t *>(av_malloc(BUFFER));
        io = buffer ? avio_alloc_context(buffer, BUFFER, 0, this, more, nullptr, seek) : nullptr;
        if (!io) { av_free(buffer); throw std::bad_alloc(); }
        c = avformat_alloc_context();
        if (!c) { close(); throw std::bad_alloc(); }
        c->pb = io; c->flags |= flags;
        const AVInputFormat *f = format ? av_find_input_format(format) : nullptr;
        if (format && !f) avformat_free_context(c), c = nullptr;
        else if (avformat_open_input(&c, nullptr, f, nullptr) >= 0) avformat_find_stream_info(c, nullptr);      // the first frees c if it fails, the second only adds
    }
    ~Input() { close(); }
    Input(const Input &) = delete;
    Input &operator=(const Input &) = delete;
    AVFormatContext *c = nullptr;
private:
    const Reading &from;
    AVIOContext *io = nullptr;
    uint64_t at = 0;
    void close() { avformat_close_input(&c); if (io) av_freep(&io->buffer); avio_context_free(&io); }
    static int more(void *self, uint8_t *to, int n) {
        Input &s = *static_cast<Input *>(self);
        if (s.at >= s.from.size) return AVERROR_EOF;
        try {                                    // must not unwind through C
            const size_t k = s.from.read(s.at, {to, size_t(std::min<uint64_t>(uint64_t(n), s.from.size - s.at))});
            s.at += k;
            return k ? int(k) : AVERROR_EOF;
        } catch (...) { return AVERROR(EIO); }
    }
    static int64_t seek(void *self, int64_t to, int whence) {
        Input &s = *static_cast<Input *>(self);
        whence &= ~AVSEEK_FORCE;
        if (whence & AVSEEK_SIZE) return int64_t(s.from.size);
        to += whence == SEEK_CUR ? int64_t(s.at) : whence == SEEK_END ? int64_t(s.from.size) : 0;
        if (to < 0) return AVERROR(EINVAL);
        s.at = uint64_t(to);
        return to;
    }
};
}
