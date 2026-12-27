// Decoders as judges. For H.264: what it complains about tells how well assumed parameter sets fit.
#include "ffmpeg.h"
#include <cctype>
#include <cstdlib>

namespace uncorrupt::media {
// "concealing N DC, ..." names the macroblocks the decoder had to make up. -1: another message.
static int64_t concealed(const std::string &m) {
    static const std::string word = "concealing ";
    for (size_t p = m.find(word); p != std::string::npos; p = m.find(word, p + 1)) {
        const char *s = m.c_str() + p + word.size();
        char *e;
        if (!isdigit(static_cast<unsigned char>(*s))) continue;
        long long n = strtoll(s, &e, 10);
        if (!std::string(e).compare(0, 3, " DC")) return n;
    }
    return -1;
}

static std::string strip(const std::string &m) {
    const char *space = " \t\r\n\f\v";
    size_t a = m.find_first_not_of(space);
    return a == std::string::npos ? "" : m.substr(a, m.find_last_not_of(space) - a + 1);
}

Verdict judge(Bytes headers, int width_mbs, int height_mbs, std::span<const Picture> pictures, size_t keep, bool log) {
    Verdict v;
    ContextPtr c = decoder("h264", headers);
    std::vector<std::string> said;
    std::vector<FramePtr> out;
    {
        LogScope scope(c.get(), said);
        for (size_t i = 0; i <= pictures.size(); i++) {
            PacketPtr p = i < pictures.size() ? annexb({}, pictures[i]) : nullptr;
            if (decode(c.get(), p.get(), out) < 0) { v.errors++; continue; }
            for (FramePtr &f : out) {
                v.frames++;
                v.total += int64_t(width_mbs) * height_mbs;
                v.bad_frames += f->decode_error_flags || (f->flags & AV_FRAME_FLAG_CORRUPT);
                if (!keep) continue;
                if (v.images.size() == keep) v.images.erase(v.images.begin());
                v.images.emplace_back(std::shared_ptr<AVFrame>(f.release(), FreeFrame()));
            }
        }
    }
    for (const std::string &m : said) {
        int64_t n = concealed(m);
        if (n >= 0) v.concealed += n;
        else for (const char *w : {"error", "invalid", "overread", "negative"}) if (m.find(w) != std::string::npos) { v.errors++; break; }
        if (log) v.log.push_back(strip(m));
    }
    return v;
}

int64_t play(const char *codec, Bytes headers, std::span<const Picture> pictures, const std::function<void(const Image &)> &show) {
    ContextPtr c = decoder(codec, headers);
    std::vector<std::string> said;
    std::vector<FramePtr> out;
    LogScope quiet(c.get(), said);
    int64_t errors = 0;
    for (size_t i = 0; i <= pictures.size(); i++) {
        PacketPtr p = i < pictures.size() ? annexb({}, pictures[i]) : nullptr;
        if (p) p->pts = int64_t(i);
        errors += decode(c.get(), p.get(), out) < 0;
        for (FramePtr &f : out) show(Image(std::shared_ptr<AVFrame>(f.release(), FreeFrame())));
        out.clear(); said.clear();
    }
    return errors;
}

static const AVPixFmtDescriptor &format(const AVFrame &f) { return *av_pix_fmt_desc_get(static_cast<AVPixelFormat>(f.format)); }
int Image::width() const { return f->width; }
int Image::height() const { return f->height; }
int Image::bits() const { return format(*f).comp[0].depth; }
int Image::planes() const { return av_pix_fmt_count_planes(static_cast<AVPixelFormat>(f->format)); }
int Image::plane_width(int p) const { return p ? AV_CEIL_RSHIFT(f->width, format(*f).log2_chroma_w) : f->width; }
int Image::plane_height(int p) const { return p ? AV_CEIL_RSHIFT(f->height, format(*f).log2_chroma_h) : f->height; }
const uint8_t *Image::data(int p) const { return f->data[p]; }
ptrdiff_t Image::stride(int p) const { return f->linesize[p]; }
int64_t Image::number() const { return f->pts; }
int Image::pixels() const { return f->format; }
char Image::type() const { return av_get_picture_type_char(f->pict_type); }
}
