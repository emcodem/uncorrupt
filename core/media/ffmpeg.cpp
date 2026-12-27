#include "ffmpeg.h"
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>

namespace uncorrupt::media {
namespace { thread_local LogScope *current = nullptr; }

LogScope::LogScope(const AVCodecContext *c, std::vector<std::string> &out) : c(c), out(out), before(current) {
    static std::once_flag once;
    std::call_once(once, [] { av_log_set_callback(receive); });
    current = this;
}

LogScope::~LogScope() { current = before; }

void LogScope::receive(void *context, int level, const char *format, va_list args) {
    LogScope *s = current;
    if (level > AV_LOG_INFO || !s) return;
    if (s->c && context && context != s->c && *static_cast<const AVClass *const *>(context) == avcodec_get_class()) return;
    char text[1024];
    vsnprintf(text, sizeof text - 1, format, args);
    try { s->out.emplace_back(text); } catch (const std::bad_alloc &) {}      // must not unwind through C
}

void configure(uint8_t *&data, int &size, Bytes b) {
    data = static_cast<uint8_t *>(av_mallocz(b.size() + AV_INPUT_BUFFER_PADDING_SIZE));
    if (!data) throw std::bad_alloc();
    if (!b.empty()) memcpy(data, b.data(), b.size());
    size = static_cast<int>(b.size());
}

ContextPtr decoder(const char *name, Bytes extra) {
    const AVCodec *codec = avcodec_find_decoder_by_name(name);
    ContextPtr c(codec ? avcodec_alloc_context3(codec) : nullptr);
    if (!c) throw std::bad_alloc();
    c->thread_count = 1;
    configure(c->extradata, c->extradata_size, extra);
    return c;
}

static PacketPtr sized(size_t n) {
    PacketPtr p(av_packet_alloc());
    if (!p || n > INT_MAX - AV_INPUT_BUFFER_PADDING_SIZE || av_new_packet(p.get(), static_cast<int>(n)) < 0) throw std::bad_alloc();
    return p;
}

PacketPtr packet(Bytes b) {
    PacketPtr p = sized(b.size());
    if (!b.empty()) memcpy(p->data, b.data(), b.size());
    return p;
}

PacketPtr annexb(Bytes headers, const Picture &nals) {
    size_t n = headers.size();
    for (Bytes u : nals) n += 4 + u.size();
    PacketPtr p = sized(n);
    uint8_t *d = p->data;
    if (!headers.empty()) memcpy(d, headers.data(), headers.size()), d += headers.size();
    for (Bytes u : nals) {
        *d++ = 0; *d++ = 0; *d++ = 0; *d++ = 1;
        if (!u.empty()) memcpy(d, u.data(), u.size()), d += u.size();
    }
    return p;
}

int decode(AVCodecContext *c, const AVPacket *p, std::vector<FramePtr> &out) {
    out.clear();
    int r = avcodec_is_open(c) ? 0 : avcodec_open2(c, c->codec, nullptr);
    if (r < 0 || (r = avcodec_send_packet(c, p)) < 0) return r;
    for (;;) {
        FramePtr f(av_frame_alloc());
        if (!f) throw std::bad_alloc();
        r = avcodec_receive_frame(c, f.get());
        if (r == AVERROR(EAGAIN) || r == AVERROR_EOF || (r == AVERROR_INVALIDDATA && !out.empty())) return 0;
        if (r < 0) { out.clear(); return r; }
        out.push_back(std::move(f));
    }
}
}
