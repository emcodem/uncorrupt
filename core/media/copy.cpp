// Copies streams that bring their own times into a new file, without decoding them.
#include "input.h"
#include "output.h"
#include <cmath>
#include <cstdlib>
#include <map>

namespace uncorrupt::media {
namespace {
AVStream *add(Output &out, const AVCodecParameters *par, AVRational unit) {
    AVStream *s = avformat_new_stream(out.c, nullptr);
    if (!s) throw std::bad_alloc();
    check(avcodec_parameters_copy(s->codecpar, par), "stream settings");
    s->codecpar->codec_tag = 0;
    s->time_base = unit;
    return s;
}

void start(Output &out, AVIOContext *io) {
    out.c->pb = io; out.c->flags |= AVFMT_FLAG_CUSTOM_IO;
    out.c->strict_std_compliance = FF_COMPLIANCE_UNOFFICIAL;      // MP3 below 16 kHz, as voice recorders make it, is not in the standard
    check(avformat_write_header(out.c, nullptr), "file header");
}

// A damaged packet can upset the container, which wants to know what is in it. Then the rest is still worth having. False: left out.
bool put(Output &out, AVPacket *p) {
    const int r = av_interleaved_write_frame(out.c, p);
    if ((r == AVERROR_INVALIDDATA || r == AVERROR_PATCHWELCOME) && !out.c->pb->error) return false;
    check(r, "write");
    return true;
}

struct Span {                                // counts what goes into a stream
    int64_t first = INT64_MAX, last = INT64_MIN;
    size_t n = 0;
    void add(int64_t t) { first = std::min(first, t); last = std::max(last, t); ++n; }
    double rate(AVRational unit) const { return last > first ? double(n - 1) / (double(last - first) * av_q2d(unit)) : 0; }
};
}

bool fits(const char *format, const std::string &codec) {
    const AVCodecDescriptor *d = avcodec_descriptor_get_by_name(codec.c_str());
    const AVOutputFormat *f = av_guess_format(format, nullptr, nullptr);
    return d && f && avformat_query_codec(f, d->id, FF_COMPLIANCE_NORMAL) == 1;
}

Copied copy(Sink &to, const char *format, std::span<const Stream> streams, const std::function<bool(Packed &)> &next) {
    Copied done;
    done.error = guard(&to, [&](AVIOContext *io) {
        constexpr AVRational MS{1, 1000};
        Output out;
        check(avformat_alloc_output_context2(&out.c, nullptr, format, nullptr), "container");
        for (const Stream &s : streams) {
            std::unique_ptr<AVCodecParameters, void (*)(AVCodecParameters *)> par(avcodec_parameters_alloc(), [](AVCodecParameters *p) { avcodec_parameters_free(&p); });
            const AVCodecDescriptor *d = avcodec_descriptor_get_by_name(s.codec.c_str());
            if (!par || !d) throw Fail{"unknown kind of stream"};
            par->codec_type = d->type; par->codec_id = d->id;
            par->width = s.width; par->height = s.height; if (s.width) par->format = s.format; par->sample_rate = s.rate;
            if (s.rate) av_channel_layout_default(&par->ch_layout, s.channels), par->frame_size = s.samples;
            if (!s.config.empty()) configure(par->extradata, par->extradata_size, s.config);
            add(out, par.get(), MS);
        }
        start(out, io);
        std::vector<size_t> nth;             // sound of each stream
        for (const Stream &s : streams) nth.push_back(done.samples.size()), done.samples.resize(done.samples.size() + (s.rate != 0));
        std::vector<int64_t> last(streams.size(), INT64_MIN);
        Span shown;                          // of all pictures: there is hardly ever more than one track of them
        for (Packed p; next(p);) {
            PacketPtr k = packet(p.data);
            // two blocks can carry the same time, which not every container takes
            k->pts = k->dts = last[p.stream] = std::max(p.ms, last[p.stream] + 1);
            if (streams[p.stream].rate) k->duration = av_rescale(streams[p.stream].samples, 1000, streams[p.stream].rate);
            if (p.key) k->flags |= AV_PKT_FLAG_KEY;
            k->stream_index = int(p.stream);
            av_packet_rescale_ts(k.get(), MS, out.c->streams[p.stream]->time_base);
            if (!put(out, k.get())) ++done.refused;
            if (streams[p.stream].rate) done.samples[nth[p.stream]] += streams[p.stream].samples; else ++done.pictures, shown.add(p.ms);
        }
        done.fps = shown.rate(MS);
        check(av_write_trailer(out.c), "end of file");
    });
    return done;
}

std::vector<Stream> streams_in(const Reading &from, const char *demuxer) {
    std::vector<std::string> said;
    LogScope quiet(nullptr, said);
    const Input in(from, demuxer);
    std::vector<Stream> out;
    for (unsigned i = 0; in.c && i < in.c->nb_streams; i++) {
        const AVCodecParameters &p = *in.c->streams[i]->codecpar;
        const bool video = p.codec_type == AVMEDIA_TYPE_VIDEO && p.width, sound = p.codec_type == AVMEDIA_TYPE_AUDIO && p.sample_rate;
        if (video || sound) out.push_back({avcodec_get_name(p.codec_id), {}, p.width, p.height, p.format, sound ? p.sample_rate : 0, p.ch_layout.nb_channels, p.frame_size});
    }
    return out;
}

Copied remux(const Reading &from, const char *demuxer, Sink &to, const char *format, bool pictures, bool sound, const std::function<void(uint64_t)> &progress) {
    Copied done;
    done.error = guard(&to, [&](AVIOContext *io) {
        constexpr AVRational US{1, AV_TIME_BASE};
        const Input in(from, demuxer, AVFMT_FLAG_GENPTS);
        if (!in.c) throw Fail{"cannot be read"};
        Output out;
        check(avformat_alloc_output_context2(&out.c, nullptr, format, nullptr), "container");
        struct Way { AVStream *to = nullptr; bool video = false, started = false; int64_t last = INT64_MIN, next = 0; Span span{}; size_t nth = 0; };      // decoding times, last in units of the new file
        std::vector<Way> ways(in.c->nb_streams);
        for (unsigned i = 0; i < in.c->nb_streams; i++) {
            const AVStream &s = *in.c->streams[i];
            const bool video = s.codecpar->codec_type == AVMEDIA_TYPE_VIDEO && s.codecpar->width;
            if (!(video ? pictures : sound && s.codecpar->codec_type == AVMEDIA_TYPE_AUDIO && s.codecpar->sample_rate) || !fits(format, avcodec_get_name(s.codecpar->codec_id))) continue;
            ways[i] = {add(out, s.codecpar, s.time_base), video, !video};
            ways[i].to->avg_frame_rate = s.avg_frame_rate;
            if (!video) ways[i].nth = done.samples.size(), done.samples.push_back(0);
        }
        if (!out.c->nb_streams) throw Fail{"nothing in there to copy"};
        start(out, io);
        int64_t shift = in.c->start_time == AV_NOPTS_VALUE ? 0 : -in.c->start_time, newest = AV_NOPTS_VALUE;
        PacketPtr p(av_packet_alloc());
        if (!p) throw std::bad_alloc();
        for (int r; (r = av_read_frame(in.c, p.get())) != AVERROR_EOF; av_packet_unref(p.get())) {
            if (r == AVERROR(EIO)) check(r, "read");
            if (r < 0) break;
            const size_t i = size_t(p->stream_index);
            if (i >= ways.size() || !ways[i].to) continue;
            Way &w = ways[i];
            // pictures before the first full one cannot be shown
            if (!(w.started = w.started || p->flags & AV_PKT_FLAG_KEY)) continue;
            const AVRational unit = in.c->streams[i]->time_base;
            // damaged times can be too far away to calculate with, more than 100 years
            for (int64_t *t : {&p->dts, &p->pts}) if (std::fabs(double(*t)) * av_q2d(unit) > 4e9) *t = AV_NOPTS_VALUE;
            if (p->dts == AV_NOPTS_VALUE) p->dts = p->pts != AV_NOPTS_VALUE ? p->pts : w.next - av_rescale_q(shift, US, unit);
            if (p->pts == AV_NOPTS_VALUE) p->pts = p->dts;
            // recorders start their clock anew, and damaged times point anywhere: go on where it was
            const int64_t now = av_rescale_q(p->dts, unit, US) + shift;
            if (newest != AV_NOPTS_VALUE && std::abs(now - newest) > 10 * int64_t(AV_TIME_BASE)) shift += newest - now;
            newest = av_rescale_q(p->dts, unit, US) + shift;
            const int64_t moved = av_rescale_q(shift, US, unit);
            p->dts += moved; p->pts += moved;
            w.next = p->dts + p->duration;
            w.span.add(p->pts);
            if (w.video) ++done.pictures;
            else done.samples[w.nth] += av_rescale_q(p->duration, unit, {1, in.c->streams[i]->codecpar->sample_rate});
            if (progress && p->pos >= 0) progress(uint64_t(p->pos));
            av_packet_rescale_ts(p.get(), unit, w.to->time_base);
            p->dts = w.last = std::max(p->dts, w.last + 1); p->pts = std::max(p->pts, p->dts);      // also where the new clock is coarser
            p->stream_index = w.to->index; p->pos = -1;
            if (!put(out, p.get())) ++done.refused;
        }
        check(av_write_trailer(out.c), "end of file");
        for (size_t i = 0; i < ways.size(); i++) if (ways[i].video && !done.fps) done.fps = ways[i].span.rate(in.c->streams[i]->time_base);
    });
    return done;
}
}
