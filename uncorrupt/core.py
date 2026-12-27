"""ctypes access to the native core (core/uncorrupt.h)."""
import ctypes, os
import numpy as np
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FIELDS = """start slice_type qp sao_luma sao_chroma width height log2_ctb log2_min_cb log2_min_tb log2_max_tb depth_intra depth_inter
chroma_format bit_depth amp pcm pcm_log2_min pcm_log2_max pcm_bits_luma pcm_bits_chroma sign_hiding transform_skip cu_qp_delta
qp_delta_depth transquant_bypass wpp cabac_init_flag nref0 nref1 max_merge mvd_l1_zero max_ctus first_ctu row_end""".split()
INDEX = {n: i for i, n in enumerate(FIELDS)}
DEFAULT = dict(slice_type=2, qp=26, chroma_format=1, bit_depth=8, nref0=1, nref1=1, max_merge=5)
END, ILLEGAL, OVERRUN, LIMIT, FULL = range(5)
_lib = None

def lib():
    global _lib
    if _lib is None:
        _lib = ctypes.CDLL(os.path.join(ROOT, "build", "uncorrupt_core.dll" if os.name == "nt" else "libuncorrupt_core.so"))
        _lib.vr_hevc_parse.restype = None
        _lib.vr_hevc_parse.argtypes = [ctypes.c_char_p, ctypes.c_int32, ctypes.c_void_p, ctypes.c_int32, ctypes.c_void_p, ctypes.c_int32]
    return _lib

def params(rows):
    a = np.zeros((len(rows), len(FIELDS)), np.int32)
    for i, r in enumerate(rows):
        for k, v in (DEFAULT | r).items():
            if k in INDEX: a[i, INDEX[k]] = v
    return a

def parse(rbsp, p, threads=6):
    """p: array from params(). Returns columns ctus, status, bits, total_bits, bins, bypass, signal."""
    p = np.ascontiguousarray(p, np.int32); out = np.zeros((len(p), 7), np.int32)
    lib().vr_hevc_parse(rbsp, len(rbsp), p.ctypes.data, len(p), out.ctypes.data, threads)
    return out
