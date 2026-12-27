// What a file that works says about its streams.
#include "input.h"

namespace uncorrupt::media {
std::optional<Recording> describe(uint64_t size, const std::function<size_t(uint64_t at, std::span<uint8_t> to)> &read) {
    std::vector<std::string> said;
    LogScope quiet(nullptr, said);
    const Reading from{size, read};
    const Input in(from, nullptr);
    if (!in.c) return {};
    Recording r;
    for (unsigned i = 0; i < in.c->nb_streams; i++) {
        const AVStream &s = *in.c->streams[i];
        const AVCodecParameters &p = *s.codecpar;
        const char *name = avcodec_get_name(p.codec_id);
        if (p.codec_type == AVMEDIA_TYPE_VIDEO && r.video.empty() && !(s.disposition & AV_DISPOSITION_ATTACHED_PIC)) {
            r.video = name; r.width = p.width; r.height = p.height;
            r.fps = s.avg_frame_rate.num > 0 && s.avg_frame_rate.den > 0 ? av_q2d(s.avg_frame_rate) : 0;
            if (p.extradata_size > 0) r.headers.assign(p.extradata, p.extradata + p.extradata_size);
        } else if (p.codec_type == AVMEDIA_TYPE_AUDIO && ++r.tracks == 1) {
            r.audio = name; r.rate = p.sample_rate; r.channels = p.ch_layout.nb_channels;
        }
    }
    if (r.video.empty() && r.audio.empty()) return {};
    return r;
}

Stored stored(const char *codec, Bytes headers, std::span<const Picture> pictures) {
    ContextPtr c = decoder(codec, headers);
    std::vector<std::string> said;
    std::vector<FramePtr> out;
    LogScope quiet(c.get(), said);
    Stored s;
    for (size_t i = 0; i <= pictures.size(); i++) {
        PacketPtr p = i < pictures.size() ? annexb({}, pictures[i]) : nullptr;
        if (decode(c.get(), p.get(), out) < 0) continue;
        for (const FramePtr &f : out) s.full_range = f->color_range == AVCOL_RANGE_JPEG;
    }
    if (c->framerate.num > 0 && c->framerate.den > 0) s.fps = av_q2d(c->framerate);
    if (s.fps < 1 || s.fps > 1000) s.fps = 0;
    return s;
}
}
