// H.264: synthetic parameter sets.
#pragma once
#include <cstdint>
#include <vector>

namespace uncorrupt {

struct Config {
    int width_mbs = 80, height_mbs = 45;
    int log2_frame_num = 4;
    int poc_type = 0, log2_poc = 6;
    int frame_mbs_only = 1;
    int cabac = 1;
    int init_qp = 26;
    int t8x8 = 1;
    int deblock_ctl = 1;
    int weighted_pred = 0, weighted_bipred = 0;
    int nref0 = 1, nref1 = 1;
    int chroma_qp = 0;
    int constrained_intra = 0;
    uint32_t pps_id = 0;
    int max_refs = 16;
    int crop_bottom = 0, crop_right = 0;        // luma samples
    int reorder = 4;
    double fps = 0;
    int scaling = 0;                            // 1: the standard's default scaling matrices
    int full_range = 0;
    std::vector<uint32_t> more_pps;             // further ids in use, taken to mean the same settings
    int poc_delta = 0;                          // slices carry delta_pic_order_cnt_bottom: only known from stored parameter sets, not written by pps()
    std::vector<std::vector<uint8_t>> lists;    // eight scaling lists for the SPS, empty where the rule for missing ones applies
    std::vector<uint8_t> tables;                // ready-made PPS units with start codes instead of our own
    // Stored parameter sets (headers.h) with start codes. Everything else here then only describes them.
    std::vector<uint8_t> ready;
    struct Pps {                                // what each of them says about slice headers
        uint32_t id = 0;
        int cabac = 1, deblock_ctl = 1, weighted_pred = 0, weighted_bipred = 0, nref0 = 1, nref1 = 1, poc_delta = 0;
        bool operator==(const Pps &) const = default;
    };
    std::vector<Pps> each;

    std::vector<uint8_t> sps() const;           // NAL units without start code
    std::vector<uint8_t> pps() const;
    std::vector<uint8_t> headers() const;       // the SPS and one PPS per id, with start codes
    bool operator==(const Config &) const = default;
};

}
