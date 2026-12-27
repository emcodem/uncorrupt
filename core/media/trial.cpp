// Feeds single packets to a decoder and passes on what it has to say.
#include "ffmpeg.h"

namespace uncorrupt::media {
Trial::Trial(const std::string &codec, Bytes config, bool strict) : c(decoder(codec.c_str(), config).release()) {
    if (strict) c->workaround_bugs = 0;
}
Trial::~Trial() { avcodec_free_context(&c); }

Trial::Fed Trial::feed(Bytes b) {
    Fed r;
    std::vector<FramePtr> out;
    LogScope scope(c, r.said);
    r.refused = decode(c, packet(b).get(), out) < 0;
    for (FramePtr &f : out) {
        if (f->sample_rate) r.rate = f->sample_rate, r.channels = f->ch_layout.nb_channels;
        else r.images.emplace_back(std::shared_ptr<AVFrame>(f.release(), FreeFrame()));
    }
    return r;
}
}
