"""Build healthy files with varied encoders, then strip everything but the media payload.

corpus/src/NAME.*      healthy original (ground truth, never shown to the engine)
corpus/broken/NAME.bin what the engine gets
"""
import os, struct, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "corpus")

def src(size, rate, sr, ch, d=4):
    layout = "mono" if ch == 1 else "stereo"
    expr = "0.3*sin(2*PI*(300+200*t)*t)" + ("" if ch == 1 else "|0.2*sin(2*PI*700*t)*sin(3*t)")
    return ["-f", "lavfi", "-i", f"testsrc2=s={size}:r={rate}:d={d},noise=alls=12:allf=t",
            "-f", "lavfi", "-i", f"aevalsrc={expr}:s={sr}:c={layout}:d={d}"]

AAC = ["-c:a", "aac", "-b:a", "128k"]
Y = ["-pix_fmt", "yuv420p"]
CASES = {  # name: (ext, size, fps, sample rate, channels, args)
 "x264_default": ("mp4", "1280x720", 30, 48000, 2, ["-c:v","libx264",*Y,*AAC]),
 "x264_nosei":   ("mp4", "854x480", 25, 44100, 2, ["-c:v","libx264","-crf","28","-bsf:v","filter_units=remove_types=6",*Y,*AAC]),
 "x264_baseline":("mp4", "640x360", 30, 44100, 1, ["-c:v","libx264","-profile:v","baseline","-bsf:v","filter_units=remove_types=6",*Y,*AAC]),
 "x264_portrait":("mov", "720x1280", 30, 48000, 1, ["-c:v","libx264","-preset","veryfast","-bsf:v","filter_units=remove_types=6",*Y,*AAC]),
 "openh264":     ("mp4", "640x480", 30, 48000, 2, ["-c:v","libopenh264","-b:v","2M",*Y,*AAC]),
 "nvenc":        ("mp4", "1920x1080", 30, 48000, 2, ["-c:v","h264_nvenc","-g","30",*Y,*AAC]),
 "qsv":          ("mp4", "1280x720", 30, 48000, 2, ["-c:v","h264_qsv","-g","30","-pix_fmt","nv12",*AAC]),
 "mediafound":   ("mp4", "1024x576", 25, 48000, 2, ["-c:v","h264_mf","-pix_fmt","nv12",*AAC]),
 "video_only":   ("mp4", "960x540", 24, 48000, 2, ["-an","-c:v","libx264","-bsf:v","filter_units=remove_types=6",*Y]),
 "x264_slices":  ("mp4", "1280x720", 30, 48000, 2, ["-c:v","libx264","-slices","4","-preset","fast","-bsf:v","filter_units=remove_types=6",*Y,*AAC]),
 "x264_interl":  ("mp4", "720x576", 25, 48000, 2, ["-c:v","libx264","-flags","+ildct+ilme","-x264-params","tff=1","-bsf:v","filter_units=remove_types=6",*Y,*AAC]),
 # held out: made after the visual scoring was fixed, never used to tune it
 "cavlc_crf18": ("mp4", "640x360", 30, 44100, 2, ["-vf","hue=s=0.6,eq=contrast=0.7","-c:v","libx264","-profile:v","baseline","-crf","18","-g","25",*Y,*AAC]),
 "cavlc_crf31": ("mp4", "800x600", 24, 48000, 2, ["-vf","hue=s=0.5","-c:v","libx264","-x264-params","cabac=0","-crf","31","-g","40",*Y,*AAC]),
 "cavlc_mandel":("mp4", "704x480", 25, 32000, 1, ["-f","lavfi","-i","mandelbrot=s=704x480:r=25","-map","2:v","-map","1:a","-t","4","-c:v","libx264","-x264-params","cabac=0","-crf","21","-g","30",*Y,*AAC]),
 "cavlc_open28":("mp4", "960x720", 30, 48000, 2, ["-f","lavfi","-i","mandelbrot=s=960x720:r=30","-map","2:v","-map","1:a","-t","4","-c:v","libopenh264","-b:v","900k","-g","30",*Y,*AAC]),
 "aac_only":     ("m4a", "320x240", 30, 44100, 2, ["-vn",*AAC]),
 "hevc_mp4":     ("mp4", "1280x720", 30, 48000, 2, ["-c:v","libx265","-x265-params","log-level=error:pools=4",*Y,*AAC]),
 "ts_h264":      ("ts",  "640x360", 30, 48000, 2, ["-c:v","libx264","-g","30",*Y,*AAC]),
 "mkv_vp9":      ("mkv", "640x360", 30, 48000, 2, ["-c:v","libvpx-vp9","-g","30","-deadline","realtime","-cpu-used","8",*Y,"-c:a","libopus"]),
 "mpeg2_mp2":    ("mpg", "720x576", 25, 48000, 2, ["-c:v","mpeg2video","-b:v","5M",*Y,"-c:a","mp2"]),
 "prores_pcm":   ("mov", "640x360", 25, 48000, 2, ["-c:v","prores_ks","-pix_fmt","yuv422p10le","-c:a","pcm_s16le"]),
 "mjpeg_pcm":    ("avi", "640x360", 25, 44100, 2, ["-c:v","mjpeg","-pix_fmt","yuvj420p","-c:a","pcm_s16le"]),
 "mp3":          ("mp3", "320x240", 30, 44100, 2, ["-vn","-c:a","libmp3lame"]),
 "ac3":          ("ac3", "320x240", 30, 48000, 2, ["-vn","-c:a","ac3"]),
 "flac":         ("flac","320x240", 30, 44100, 2, ["-vn","-c:a","flac"]),
}

def mdat_payload(b):
    p = 0
    while p + 8 <= len(b):
        n, t = struct.unpack(">I4s", b[p:p+8]); h = 8
        if n == 1: n = struct.unpack(">Q", b[p+8:p+16])[0]; h = 16
        if t == b"mdat": return b[p+h:p+n if n else None]
        p += n
    raise ValueError("no mdat")

def build(name):
    ext, size, fps, sr, ch, args = CASES[name]
    out = f"{ROOT}/src/{name}.{ext}"
    if not os.path.exists(out):
        r = subprocess.run(["ffmpeg","-v","error","-y",*src(size,fps,sr,ch),"-threads","4",*args,out],capture_output=True,text=True)
        if r.returncode:
            if os.path.exists(out): os.remove(out)
            return f"{name}: ENCODE FAILED {r.stderr[-300:]}"
    b = open(out,"rb").read()
    if ext in ("mp4","mov","m4a"): b = mdat_payload(b)
    else: b = b[len(b)//10:]            # lose the file header and the start
    open(f"{ROOT}/broken/{name}.bin","wb").write(b)
    return f"{name}: {len(b)} bytes"

if __name__ == "__main__":
    for d in ("src","broken"): os.makedirs(f"{ROOT}/{d}",exist_ok=True)
    with ThreadPoolExecutor(4) as ex:
        for line in ex.map(build, sys.argv[1:] or CASES): print(line)
    if not sys.argv[1:]:                # the HEVC encoder setups live in hevc_truth.py
        import shutil, hevc_truth
        for n in hevc_truth.CASES:
            if e := hevc_truth.make(n): print(f"hevc_{n}: not encoded here"); continue
            f = f"{ROOT}/src/hevc_{n}.mp4"; shutil.copyfile(f"{hevc_truth.D}/{n}.mp4", f)
            open(f"{ROOT}/broken/hevc_{n}.bin", "wb").write(mdat_payload(open(f, "rb").read()))
