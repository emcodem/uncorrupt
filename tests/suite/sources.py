"""The healthy recordings of the test: made with FFmpeg when they are needed, or one of the clips in tests/clips.

A source is named after what is special about it. Everything else about it is ordinary: 640x360, 30 pictures a second,
AAC in stereo with 48 kHz, 4 seconds. Longer ones need it: with less, the data cannot tell all settings or the exact speed."""
import hashlib, os, subprocess
from dataclasses import astuple, dataclass

HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE)); CLIPS = os.path.join(ROOT, "tests", "clips")

# Two different sides, with a little noise as every microphone has it
LEFT = ".25*sin(440*2*PI*t)*sin(3*t)+.12*sin(1230*2*PI*t)+.02*(random(0)-.5)"
RIGHT = ".2*sin(97*2*PI*t)+.15*sin(2100*2*PI*t)*sin(5*t)+.02*(random(1)-.5)"
OTHER = ".3*sin(330*2*PI*t)*sin(2*t)+.05*sin(2700*2*PI*t)+.02*(random(2)-.5)"      # for a second track
THIRD = ".2*sin(180*2*PI*t)*sin(7*t)+.1*sin(850*2*PI*t)+.02*(random(3)-.5)"

@dataclass(frozen=True)
class Source:
    kind: str = "mp4"                            # ending of the file, which decides on the container
    video: str = "libx264"                       # encoder with its options, "" for none
    sound: str = "aac"
    tracks: tuple = ((LEFT, RIGHT),)             # one entry per sound track, one formula per channel
    size: str = "640x360"
    fps: str = "30"
    rate: int = 48000
    seconds: float = 4
    more: str = ""                               # further options for the file
    scene: str = "testsrc2=s={size}:r={fps}:d={seconds},noise=alls=6:allf=t"
    clip: str = ""                               # a file in tests/clips instead

X265 = "libx265 -preset fast -x265-params log-level=error:pools=2:keyint=30"
VPX, AV1 = "libvpx -deadline realtime -cpu-used 8 -b:v 1M -g 30", "libaom-av1 -cpu-used 8 -usage realtime -b:v 1M -g 30"
PLAIN = "libx264 -preset veryfast -g 30 -bsf:v filter_units=remove_types=6"      # without the encoder's own note about its settings
def pcm(name, **more): return Source("mov", PLAIN, name, **more)
MONO = ((LEFT,),)

SOURCES = {
    # pictures
    "h264": Source(video=PLAIN),
    "h264_long": Source(video=PLAIN, seconds=8),                          # where damage takes away what tells the settings
    "h264_defaults": Source(),                                             # encoder's defaults, B pictures and its note
    "h264_cavlc": Source(video="libx264 -profile:v baseline -crf 31 -g 40 -bsf:v filter_units=remove_types=6", rate=44100, tracks=MONO),
    "h264_slices": Source(video="libx264 -preset fast -slices 4 -g 30"),
    "h264_interlaced": Source(video="libx264 -flags +ildct+ilme -x264-params tff=1 -g 25", size="720x576", fps="25", seconds=8),
    "h264_portrait": Source("mov", PLAIN, size="720x1280", rate=44100, seconds=3),
    "h264_10bit": Source("mov", "libx264 -preset veryfast -g 25 -pix_fmt yuv422p10le", "pcm_s16le", fps="25"),
    "hevc": Source(video=X265),
    "hevc_10bit": Source(video=X265 + " -pix_fmt yuv420p10le", fps="24000/1001", seconds=8),
    "hevc_422": Source(video=X265 + ":wpp=0 -pix_fmt yuv422p10le", fps="25"),
    "hevc_444": Source(video=X265 + ":wpp=0 -pix_fmt yuv444p", fps="25"),
    "hevc_slices": Source(video=X265 + ":slices=4", size="1280x720", fps="50", seconds=2),
    "hevc_blocks": Source(video=X265 + ":ctu=32:sao=0:min-cu-size=16:scaling-list=default"),
    "prores": Source("mov", "prores_ks -profile:v 0", "pcm_s16le", fps="25"),
    "prores_4444": Source("mov", "prores_ks -profile:v 4444 -pix_fmt yuva444p10le", "pcm_s24le", size="320x240", fps="24000/1001", seconds=8),
    "mjpeg": Source("mov", "mjpeg -pix_fmt yuvj420p", "pcm_s16le", tracks=MONO, rate=44100),
    "mpeg4": Source(video="mpeg4 -b:v 2M -g 25", fps="25", tracks=MONO),
    "mpeg4_b": Source(video="mpeg4 -b:v 2M -g 30 -bf 2", size="1280x720", fps="30000/1001", seconds=8),
    "mpeg4_matrix": Source(video="mpeg4 -b:v 2M -g 12 -flags +ildct+ilme -mpeg_quant 1", size="720x576", fps="25", tracks=MONO),
    "h263": Source("3gp", "h263 -b:v 200k -g 30", "libopencore_amrnb -b:a 12.2k", size="176x144", fps="15000/1001", rate=8000, tracks=MONO, seconds=8),
    # sound between H.264 pictures
    "s16be": pcm("pcm_s16be", fps="30000/1001"), "s16be_mono": pcm("pcm_s16be", fps="25", tracks=MONO), "s16le": pcm("pcm_s16le", rate=44100),
    "s24le": pcm("pcm_s24le", fps="24"), "s24be": pcm("pcm_s24be", fps="50"), "s32le": pcm("pcm_s32le", fps="25"), "s32be": pcm("pcm_s32be", tracks=MONO, rate=44100),
    "f32le": pcm("pcm_f32le", fps="25"), "f32be": pcm("pcm_f32be", fps="25"),
    "low_rate": Source("mov", "mjpeg -pix_fmt yuvj420p", "pcm_s16le", fps="15", rate=8000, tracks=MONO, seconds=6),      # the same bytes as 16 kHz at 30 pictures a second
    "alac": Source("mov", PLAIN, "alac", size="640x480", fps="30000/1001", seconds=8), "alac_24": Source("mov", PLAIN, "alac -sample_fmt s32p", fps="24"),
    "amr": Source("3gp", PLAIN, "libopencore_amrnb -b:a 12.2k", fps="25", rate=8000, tracks=MONO, seconds=6),
    "amr_wide": Source("3gp", PLAIN, "libvo_amrwbenc -b:a 23.85k", rate=16000, tracks=MONO, seconds=6),
    "unknown_sound": Source("mov", PLAIN, "ac3", fps="25"),                # cannot be found without the index
    "no_sound": Source(video=PLAIN, sound="", fps="24", size="960x540"),
    # several tracks
    "tracks_aac": Source(video=PLAIN, tracks=((LEFT, RIGHT), (OTHER, THIRD)), fps="25", seconds=8),
    "tracks_mono": Source("mov", PLAIN, "pcm_s16be", tracks=((LEFT,), (RIGHT,), (OTHER,), (THIRD,)), fps="25", seconds=8),
    "tracks_s24": Source("mov", PLAIN, "pcm_s24le", tracks=((LEFT, RIGHT), (OTHER, THIRD)), fps="25", seconds=8),
    # other containers
    "avi_mjpeg": Source("avi", "mjpeg -pix_fmt yuvj420p", "pcm_s16le", fps="25", rate=44100),
    "mkv_h264": Source("mkv", PLAIN), "mkv_hevc_mp3": Source("mkv", X265, "libmp3lame"), "mkv_vp8": Source("mkv", VPX, "libmp3lame"),
    "webm_vp9": Source("webm", "libvpx-vp9 -deadline realtime -cpu-used 8 -b:v 1M -g 30", "libopus"), "webm_av1": Source("webm", AV1, "libopus"),
    "ts_h264": Source("ts", PLAIN), "ts_hevc": Source("ts", X265, "ac3"),
    "mpg": Source("mpg", "mpeg2video -b:v 3M -g 15", "mp2", fps="25", size="720x576"), "m2v": Source("m2v", "mpeg2video -b:v 3M -bf 2 -g 15", ""),
    # sound alone
    "m4a": Source("m4a", "", rate=44100), "adts": Source("aac", "", rate=44100), "mp3": Source("mp3", "", "libmp3lame", rate=44100), "ac3": Source("ac3", "", "ac3"),
    "flac": Source("flac", "", "flac", rate=44100), "ogg": Source("ogg", "", "libopus"),
    # the same settings as another source, another scene: a working file of the same camera
    "h264_10bit_like": Source("mov", "libx264 -preset veryfast -g 25 -pix_fmt yuv422p10le", "pcm_s16le", fps="25", scene="mandelbrot=s={size}:r={fps},trim=duration={seconds}"),
    # the same scene with one setting changed: an index that does not belong to the pictures
    "h264_chroma": Source(video=PLAIN + " -x264-params chroma-qp-offset=6"),
    # real recordings and encoders in hardware, see tests/clips/README.md
    **{n: Source(kind=k, clip=f"{n}.{k}") for n, k in dict(gopro_hero7="mp4", sony_a7s="mp4", iphone_14pro="mov", h264_nvenc="mp4", h264_qsv="mp4", h264_mediafoundation="mp4",
                                                         hevc_nvenc="mp4", hevc_nvenc10="mp4", hevc_qsv="mp4").items()},
}

def encoder():
    """The same FFmpeg everywhere, from PyPI; another one with the variable FFMPEG"""
    if "FFMPEG" in os.environ: return os.environ["FFMPEG"]
    import imageio_ffmpeg
    return imageio_ffmpeg.get_ffmpeg_exe()

def command(s):
    size, fps, seconds = s.size, s.fps, s.seconds; a = ["-v", "error", "-y"]
    if s.video: a += ["-f", "lavfi", "-i", s.scene.format(size=size, fps=fps, seconds=seconds)]
    tracks = s.tracks if s.sound else ()
    for t in tracks: a += ["-f", "lavfi", "-i", f"aevalsrc='{'|'.join(t)}':s={s.rate}:d={seconds}"]
    for i in range(len(tracks) + bool(s.video)): a += ["-map", str(i)]
    if s.video: a += ["-c:v", *s.video.split(), *([] if "-pix_fmt" in s.video or "prores" in s.video else ["-pix_fmt", "yuv420p"])]
    if s.sound: a += ["-c:a", *s.sound.split()] + (["-aac_pns", "0"] if s.sound == "aac" else [])      # noise that decoders make up cannot be compared
    return a + ["-threads", "2", *s.more.split()]

def path(name, folder):
    """Where the file of a source is, whether it exists already or not. A changed source gets a new name."""
    s = SOURCES[name]
    if s.clip: return os.path.join(CLIPS, s.clip)
    return os.path.join(folder, f"{name}-{hashlib.md5(repr(astuple(s)).encode()).hexdigest()[:8]}.{s.kind}")

def make(name, folder):
    f = path(name, folder)
    if not os.path.exists(f):
        os.makedirs(folder, exist_ok=True); tmp = f"{f}.{os.getpid()}.{SOURCES[name].kind}"
        r = subprocess.run([encoder(), *command(SOURCES[name]), tmp], capture_output=True, text=True, stdin=subprocess.DEVNULL)
        if r.returncode: raise RuntimeError(f"cannot make {name}: {r.stderr.strip()[-400:]}")
        os.replace(tmp, f)
    return f
