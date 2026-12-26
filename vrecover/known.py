"""Settings of cameras that use tables of their own, which no amount of trying would find. Only used where the file bears the camera's marks."""
import re
from . import infer, reference, search
from .h264 import SC

# picture parameter sets 2 and 3 of Sony XAVC S (seen in an ILCE-7M3 recording): scaling tables for flat and detailed pictures
SONY = [bytes.fromhex(x) for x in (
    "287b8f388248520ce4c64444124290672632211049321644d2a8824990b226952215349d221cc5311d1510cd1ca3849394418591a28a30de30c35a1861b1884885510ab5d7afa74e8409f8889f113f323e647991ccab",
    "2826e3ce20448520c11123319111022429060889198c88440893272649220449939324888248d274887314c47453231487638491d14408169a62840de3040f68718230821e39544124d75ebebf182fe290bf1485f1441b8c436310d18ab0")]
RTMD = re.compile(rb"\x00\x1c\x01\x00.{8}\x00.", re.S)       # head of the camera data stored with every picture

def sony(data, cfg, pics):
    """The settings found, with Sony's tables, if this is such a recording; else None."""
    if b"XAVC" not in data[:4096] and len(RTMD.findall(data[:64 << 20])) < 8: return None
    if not cfg.cabac or not {infer.Slice(p[0]).pps for p in pics} & {2, 3} or not {cfg.pps_id, *cfg.more_pps} <= {2, 3}: return None
    cfg = search.display_crop(cfg.with_(pps_id=0, more_pps=()))
    c = reference.avc([cfg.sps(), *SONY]).get(infer.Slice(pics[0][0]).pps)
    if not c: return None
    v = c.judge(pics[:12])
    return c if v.frames and v.bad_frames <= .2 * v.frames else None
