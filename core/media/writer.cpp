// Puts recovered pictures and sound into a new file.
#include "output.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>

namespace uncorrupt::media {
int64_t reorder_delay(std::span<const int64_t> order) {
    int64_t d = 0;                           // some picture has i <= order[i], so never negative
    for (size_t i = 0; i < order.size(); i++) d = std::max(d, int64_t(i) - order[i]);
    return d;
}

Rate Rate::of(double fps) {
    if (!(fps > 1e-3 && fps < 1e6)) return {};
    const uint64_t limit = 1001;
    int e;
    uint64_t n = uint64_t(std::ldexp(std::frexp(fps, &e), 53)), d = 1;
    for (e -= 53; e < 0 && n % 2 == 0; e++) n /= 2;
    if (e < -62) return {};                  // cannot be: fps is above 1/1000
    if (e < 0) d <<= -e; else n <<= e;
    if (d <= limit) return {int(n), int(d)};
    // continued fraction; the last step may stop halfway
    uint64_t p0 = 0, q0 = 1, p1 = 1, q1 = 0, a = n, b = d;
    for (;;) {
        uint64_t k = a / b, q2 = q0 + k * q1;
        if (q2 > limit) break;
        uint64_t p2 = p0 + k * p1, r = a - k * b;
        p0 = p1; q0 = q1; p1 = p2; q1 = q2; a = b; b = r;
    }
    uint64_t k = (limit - q0) / q1, p = p0 + k * p1, q = q0 + k * q1;
    double x = std::abs(double(p1) / double(q1) - fps), y = std::abs(double(p) / double(q) - fps);
    return x <= y ? Rate{int(p1), int(q1)} : Rate{int(p), int(q)};
}

namespace {
class Writer {
public:
    // to: null to open the path
    Writer(const char *path, const char *format, AVIOContext *to, const VideoSource &v, std::span<const SoundSource> sounds, Written &done)
        : v(v), done(done), tb{v.fps.den, v.fps.num}, delay(reorder_delay(v.order)) {
        if (v.fps.num <= 0 || v.fps.den <= 0) throw Fail{"no picture rate"};
        if (!v.times.empty() && v.times.size() != v.order.size()) throw Fail{"not one time for each picture"};
        sorted.assign(v.times.begin(), v.times.end());
        std::sort(sorted.begin(), sorted.end());
        check(avformat_alloc_output_context2(&out.c, nullptr, format, path), "container");
        if (!v.order.empty() || sounds.empty()) add_video();
        done.samples.resize(sounds.size());
        for (const SoundSource &s : sounds) tracks.emplace_back(s, done.samples[tracks.size()]), add_sound(tracks.back());
        if (tracks.size() > 1) tracks[0].to->disposition |= AV_DISPOSITION_DEFAULT;
        if (to) out.c->pb = to, out.c->flags |= AVFMT_FLAG_CUSTOM_IO;
        else check(avio_open(&out.c->pb, path, AVIO_FLAG_WRITE), "open");
        check(avformat_write_header(out.c, nullptr), "file header");
    }

    void run() {
        // Sound goes in as soon as it falls behind the pictures; the muxer sorts out the rest.
        for (bool video = vs != nullptr;;) {
            Track *t = nullptr;              // the one furthest behind
            for (Track &x : tracks) if (x.more && (!t || av_compare_ts(x.samples, {1, x.s.rate}, t->samples, {1, t->s.rate}) < 0)) t = &x;
            if (!video && !t) break;
            const bool due = !t || (v.times.empty() || done.pictures >= v.times.size() ? av_compare_ts(int64_t(done.pictures) - delay, tb, t->samples, {1, t->s.rate}) <= 0
                                                                                       : av_compare_ts(ticks(sorted[done.pictures]), TICK, t->samples, {1, t->s.rate}) <= 0);
            if (video && due) video = put_picture();
            else t->more = put_sound(*t);
        }
        check(av_write_trailer(out.c), "end of file");
    }

private:
    struct Track {                           // of sound
        Track(const SoundSource &s, int64_t &samples) : s(s), samples(samples) {}
        const SoundSource &s;
        int64_t &samples;                    // written so far
        bool more = true;
        AVStream *to = nullptr;
        ContextPtr flac;
        std::vector<int32_t> block;
        int64_t shift = 0, trim = 0;         // sound starts together with the first picture shown
        Bytes ahead;                         // the next frame to copy
        int ahead_samples = 0;
    };
    const VideoSource &v;
    Written &done;
    AVRational tb;                           // one picture
    int64_t delay;
    static constexpr AVRational TICK{1, 90000};      // for pictures with times of their own
    std::vector<double> sorted;              // these times
    int64_t before = INT64_MIN;              // the last decoding time in ticks
    static int64_t ticks(double seconds) { return std::llround(seconds * TICK.den); }
    Output out;
    AVStream *vs = nullptr;
    std::deque<PacketPtr> ahead;             // pictures already fetched to look at
    size_t fetched = 0;
    std::vector<Track> tracks;

    PacketPtr fetch() {
        Picture p;
        if (fetched >= v.order.size() || !v.picture(fetched, p) || p.empty()) return nullptr;
        bool key = v.whole ? fetched < v.keys.size() && v.keys[fetched] : !p[0].empty() && (v.codec == "hevc" ? (p[0][0] >> 4) == 2 : (p[0][0] & 31) == 5);      // HEVC: types 16 to 23
        PacketPtr k = v.whole ? packet(p[0]) : annexb(key ? v.headers : Bytes(), p);
        k->dts = int64_t(fetched); k->pts = v.order[fetched] + delay; k->duration = 1;
        if (!v.times.empty()) {              // decoded as early as the pictures shown before allow, shown later by the delay
            k->pts = ticks(v.times[fetched]) + av_rescale_q(delay, tb, TICK); k->duration = av_rescale_q(1, tb, TICK);
            before = k->dts = std::max(before + 1, std::min(k->pts, ticks(sorted[fetched])));
            k->pts = std::max(k->pts, k->dts);
        }
        if (key) k->flags |= AV_PKT_FLAG_KEY;
        fetched++;
        return k;
    }

    // The muxer wants size, colour range and so on. The decoder reads them from the parameter sets with the first picture.
    void add_video() {
        ContextPtr c = decoder(v.codec.c_str(), v.headers);
        std::vector<FramePtr> got;
        for (int i = 0; i < 3 && !c->width; i++) {
            PacketPtr p = fetch();
            if (!p) break;
            decode(c.get(), p.get(), got);
            ahead.push_back(std::move(p));
        }
        if (!c->width) throw Fail{"no picture could be decoded"};
        vs = avformat_new_stream(out.c, nullptr);
        if (!vs) throw std::bad_alloc();
        check(avcodec_parameters_from_context(vs->codecpar, c.get()), "video settings");
        // Apple's players only take HEVC under this name
        vs->codecpar->codec_tag = v.codec == "hevc" && std::strcmp(out.c->oformat->name, "matroska") ? MKTAG('h', 'v', 'c', '1') : 0;
        // the frames do not say which of the ProRes qualities they are, and decoders do not mind
        if (v.codec == "prores") vs->codecpar->codec_tag = av_pix_fmt_desc_get(c->pix_fmt)->log2_chroma_w ? MKTAG('a', 'p', 'c', 'n') : MKTAG('a', 'p', '4', 'h');
        vs->codecpar->framerate = vs->avg_frame_rate = {v.fps.num, v.fps.den};
        vs->time_base = v.times.empty() ? tb : TICK;
    }

    void add_sound(Track &t) {
        const SoundSource &s = t.s;
        if (s.rate <= 0 || s.channels <= 0 || !s.frame == !s.pcm) throw Fail{"incomplete sound settings"};
        t.to = avformat_new_stream(out.c, nullptr);
        if (!t.to) throw std::bad_alloc();
        AVCodecParameters *par = t.to->codecpar;
        t.shift = av_rescale_q_rnd(delay, tb, {1, s.rate}, AV_ROUND_DOWN);
        if (s.frame) {
            std::vector<uint8_t> config = s.config;
            const AVCodec *codec = avcodec_find_decoder_by_name(s.codec.c_str());
            if (!codec) throw Fail{"unknown kind of sound"};
            par->codec_type = AVMEDIA_TYPE_AUDIO; par->codec_id = codec->id;
            par->sample_rate = s.rate;
            av_channel_layout_default(&par->ch_layout, s.channels);
            if (codec->id == AV_CODEC_ID_AAC) {
                config.resize(2);
                if (!aac_config(s.rate, s.channels, config.data())) throw Fail{"not an AAC sample rate"};
                par->profile = AV_PROFILE_AAC_LOW; par->format = AV_SAMPLE_FMT_FLTP;
            }
            if (const int bits = av_get_bits_per_sample(codec->id)) par->bits_per_coded_sample = bits, par->block_align = bits / 8 * s.channels;
            if (!config.empty()) configure(par->extradata, par->extradata_size, config);
            // whole frames can be left out, the rest of the cut is a start before zero
            for (t.trim = s.skip; (t.ahead_samples = s.frame(t.ahead)) != 0 && t.trim >= t.ahead_samples; ) t.trim -= t.ahead_samples;
            par->frame_size = t.ahead_samples;
        } else {
            const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_FLAC);
            t.flac.reset(codec ? avcodec_alloc_context3(codec) : nullptr);
            if (!t.flac) throw Fail{"no FLAC encoder"};
            t.flac->sample_rate = s.rate; t.flac->sample_fmt = s.bits > 16 ? AV_SAMPLE_FMT_S32 : AV_SAMPLE_FMT_S16; t.flac->bits_per_raw_sample = s.bits > 16 ? 24 : 16; t.flac->time_base = {1, s.rate};
            av_channel_layout_default(&t.flac->ch_layout, s.channels);
            if (out.c->oformat->flags & AVFMT_GLOBALHEADER) t.flac->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
            check(avcodec_open2(t.flac.get(), codec, nullptr), "FLAC");
            check(avcodec_parameters_from_context(par, t.flac.get()), "sound settings");
            t.block.resize(size_t(t.flac->frame_size) * size_t(s.channels));
            for (int64_t left = std::max<int64_t>(0, s.skip); left; ) {
                size_t want = size_t(std::min<int64_t>(left, t.flac->frame_size)) * size_t(s.channels);
                if (s.pcm({t.block.data(), want}) < want) break;
                left -= int64_t(want) / s.channels;
            }
        }
        t.to->time_base = {1, s.rate};
    }

    void put(AVPacket *p, AVStream *to, AVRational from) {
        av_packet_rescale_ts(p, from, to->time_base);
        p->stream_index = to->index;
        check(av_interleaved_write_frame(out.c, p), "write");
    }

    bool put_picture() {
        PacketPtr p;
        if (ahead.empty()) p = fetch();
        else p = std::move(ahead.front()), ahead.pop_front();
        if (!p) return false;
        put(p.get(), vs, v.times.empty() ? tb : TICK);
        done.pictures++;
        return true;
    }

    bool put_sound(Track &t) {
        const SoundSource &s = t.s;
        if (s.frame) {
            if (!t.ahead_samples) return false;
            PacketPtr p = packet(t.ahead);
            p->pts = p->dts = t.samples + t.shift - t.trim; p->duration = t.ahead_samples; p->flags |= AV_PKT_FLAG_KEY;
            put(p.get(), t.to, {1, s.rate});
            t.samples += t.ahead_samples;
            t.ahead_samples = s.frame(t.ahead);
            return true;
        }
        size_t ch = size_t(s.channels), n = std::min(s.pcm(t.block), t.block.size()) / ch;
        FramePtr f;
        if (n) {
            f.reset(av_frame_alloc());
            if (!f) throw std::bad_alloc();
            f->nb_samples = int(n); f->format = t.flac->sample_fmt; f->sample_rate = s.rate; f->pts = t.samples;
            check(av_channel_layout_copy(&f->ch_layout, &t.flac->ch_layout), "FLAC");
            check(av_frame_get_buffer(f.get(), 0), "FLAC");
            if (s.bits > 16) for (size_t i = 0; i < n * ch; i++) reinterpret_cast<int32_t *>(f->data[0])[i] = t.block[i] * 256;
            else for (size_t i = 0; i < n * ch; i++) reinterpret_cast<int16_t *>(f->data[0])[i] = int16_t(t.block[i]);
            check(avcodec_send_frame(t.flac.get(), f.get()), "FLAC");
            t.samples += int64_t(n);
        }
        bool more = n * ch == t.block.size();
        if (!more) check(avcodec_send_frame(t.flac.get(), nullptr), "FLAC");      // the last packet carries the checksum of all samples
        PacketPtr p(av_packet_alloc());
        if (!p) throw std::bad_alloc();
        int r;
        while ((r = avcodec_receive_packet(t.flac.get(), p.get())) >= 0) {
            if (p->pts != AV_NOPTS_VALUE) p->dts = p->pts += t.shift;
            put(p.get(), t.to, t.flac->time_base);
        }
        if (r != AVERROR(EAGAIN) && r != AVERROR_EOF) check(r, "FLAC");
        return more;
    }
};
}

static Written guarded(const char *path, const char *format, Sink *to, const VideoSource &video, std::span<const SoundSource> sounds) {
    Written done;
    done.error = guard(to, [&](AVIOContext *io) { Writer(path, format, io, video, sounds, done).run(); });
    if (done.error.empty() && done.pictures < video.order.size()) done.error = "fewer pictures than announced";
    return done;
}

Written write(const std::string &path, const VideoSource &video, std::span<const SoundSource> sounds) { return guarded(path.c_str(), nullptr, nullptr, video, sounds); }
Written write(Sink &to, const char *format, const VideoSource &video, std::span<const SoundSource> sounds) { return guarded(nullptr, format, &to, video, sounds); }
}
