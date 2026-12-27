// FFmpeg headers and small helpers, only for the inside of this library.
#pragma once
#include "media.h"
#include <cstdarg>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/pixdesc.h>
}

namespace uncorrupt::media {
struct FreeFrame { void operator()(AVFrame *f) const { av_frame_free(&f); } };
struct FreePacket { void operator()(AVPacket *p) const { av_packet_free(&p); } };
struct FreeContext { void operator()(AVCodecContext *c) const { avcodec_free_context(&c); } };
using FramePtr = std::unique_ptr<AVFrame, FreeFrame>;
using PacketPtr = std::unique_ptr<AVPacket, FreePacket>;
using ContextPtr = std::unique_ptr<AVCodecContext, FreeContext>;

// Collects what FFmpeg logs on this thread, up to level "info", while the object lives. All codecs here run
// with one thread, so their messages arrive on the thread that called them; the codec context a message
// carries is checked as well, so that nothing is charged to a codec that did not say it.
class LogScope {
public:
    LogScope(const AVCodecContext *c, std::vector<std::string> &out);      // c may be null: take everything
    ~LogScope();
    LogScope(const LogScope &) = delete;
    LogScope &operator=(const LogScope &) = delete;
private:
    static void receive(void *context, int level, const char *format, va_list args);
    const AVCodecContext *c;
    std::vector<std::string> &out;
    LogScope *before;
};

ContextPtr decoder(const char *name, Bytes extradata);
void configure(uint8_t *&data, int &size, Bytes b);      // extradata of a codec or a stream that has none yet
PacketPtr packet(Bytes b);
PacketPtr annexb(Bytes headers, const Picture &p);      // headers may be empty
// Everything that comes out for one packet (null: the rest). Opens the decoder if needed. On an error frames that
// came out before it are dropped, except when the error is invalid data: then they are returned and the error is not.
int decode(AVCodecContext *c, const AVPacket *p, std::vector<FramePtr> &out);
}
