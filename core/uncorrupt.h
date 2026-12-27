// C interface of the HEVC symbol reader (hevc_parse.cpp), for the analysis and for the Python prototype.
#pragma once
#include <stdint.h>
#ifdef VR_STATIC                                // part of a program instead of a library of its own
#define VR_API extern "C"
#elif defined(_WIN32)
#define VR_API extern "C" __declspec(dllexport)
#else
#define VR_API extern "C" __attribute__((visibility("default")))
#endif

// One hypothesis about how an HEVC slice is coded. All fields int32 so callers can pass plain arrays.
struct vr_hevc_params {
    int32_t start;               // first byte of slice data, after removing emulation prevention
    int32_t slice_type;          // 0 B, 1 P, 2 I
    int32_t qp, sao_luma, sao_chroma;
    int32_t width, height;
    int32_t log2_ctb, log2_min_cb, log2_min_tb, log2_max_tb, depth_intra, depth_inter;
    int32_t chroma_format, bit_depth, amp;
    int32_t pcm, pcm_log2_min, pcm_log2_max, pcm_bits_luma, pcm_bits_chroma;
    int32_t sign_hiding, transform_skip, cu_qp_delta, qp_delta_depth, transquant_bypass, wpp;
    int32_t cabac_init_flag, nref0, nref1, max_merge, mvd_l1_zero;
    int32_t max_ctus;            // stop after this many blocks, 0 = whole picture
    int32_t first_ctu;
    int32_t row_end;             // if set: stop when the first block row ends exactly before this byte (VR_END, ctus = columns)
};
enum { VR_END = 0, VR_ILLEGAL = 1, VR_OVERRUN = 2, VR_LIMIT = 3, VR_PICTURE_FULL = 4 };
struct vr_hevc_result {
    int32_t ctus, status;        // blocks completed, why it stopped
    int32_t bits, total_bits;    // position reached, and position of the slice's final stop bit
    int32_t bins, bypass;        // symbols read with and without a context
    // Wrong settings turn the data into noise, and noise decodes to symbols distributed exactly as the
    // decoder's own model says. This is how strongly the symbols deviate from that (chi-square minus its
    // expectation, times 16): around zero for wrong settings, growing with the data for right ones.
    int32_t signal;
};
VR_API void vr_hevc_parse(const uint8_t *rbsp, int32_t size, const vr_hevc_params *p, int32_t count, vr_hevc_result *out, int32_t threads);
