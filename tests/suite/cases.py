"""The list of cases: a source, a damage, what the user says, and what has to come back.

    python tests/run.py --features      which case tests which feature

A new feature gets a line in features.py and a case here; the run fails if a feature has no case."""
from dataclasses import dataclass, field
from . import damage
from .sources import SOURCES

@dataclass
class Case:
    source: str = ""                             # of sources.py; "" for files that hold nothing
    damage: object = "cut"                       # of damage.py, or (function, further arguments)
    options: list = field(default_factory=list)  # for the command line; {name} is the healthy file of that source
    covers: tuple = ()                           # of features.py; formats of the source and names of options count by themselves
    status: str = "recovered"
    pictures: float = 1.                         # share of the possible pictures that has to be exact, None: there must not be any
    sound: float = .95                           # the same for the sound that is left
    listen: bool = True                          # False: the sound cannot be right yet
    slack: int = 4                               # so many pictures less are no fault: at the ends, or waiting for a key picture
    strange: int = 3                             # so many pictures may be none of the recording's, None: any number
    timing: bool = True                          # rhythm of the pictures, and sound in its place
    sync: float = .1                             # seconds between sound and pictures
    of_all: bool = False                         # shares are of the whole recording (containers that cut packets into pieces)
    ending: str = ""                             # of the new file
    says: tuple = ()                             # the report has to contain this
    silent: tuple = ()                           # and must not contain this
    offers: dict = field(default_factory=dict)   # choices the user has to get
    files: tuple = ()                            # further files
    environment: dict = field(default_factory=dict)

    @property
    def web(self):
        """Whether the page can do the same. It has no such options, no environment, and takes no empty file."""
        return not self.environment and not {"--ignore-headers", "--wav"} & set(self.options) and self.damage != (damage.nothing, "empty")

    @property
    def input(self):
        """Name of the broken file. Its ending tells what kind of file is wanted."""
        return "broken." + (SOURCES[self.source].kind if self.source and self.damage != "payload" else "bin")

def rough(share, **more): return dict(pictures=share, sound=more.pop("sound", .6), strange=None, timing=False) | more
IGNORE = ["--ignore-headers"]

CASES = {
    # ---- pictures: every format with its settings lost
    **{n: Case(n) for n in ("h264", "h264_defaults", "h264_slices", "h264_interlaced", "h264_portrait", "hevc", "hevc_10bit", "hevc_422", "hevc_444", "hevc_slices", "hevc_blocks",
                            "prores", "prores_4444", "mjpeg", "mpeg4", "mpeg4_b", "h263")},
    # ---- pictures of encoders in hardware
    **{n: Case(n, options=IGNORE, covers=("hardware encoders",)) for n in ("h264_nvenc", "h264_qsv", "h264_mediafoundation", "hevc_nvenc", "hevc_nvenc10", "hevc_qsv")},
    # ---- sound between pictures
    **{n: Case(n) for n in ("s16be", "s16be_mono", "s16le", "s24le", "s24be", "s32le", "s32be", "f32le", "f32be", "alac", "alac_24", "amr", "amr_wide")},
    "unknown_sound": Case("unknown_sound", sound=None, covers=("sound that cannot be found",)),
    "no_sound": Case("no_sound", sound=None, timing=False, covers=("pictures without sound",)),
    # ---- several tracks
    "tracks_aac": Case("tracks_aac", covers=("several tracks",)), "tracks_mono": Case("tracks_mono", covers=("several tracks",)),
    "tracks_told": Case("tracks_s24", options=["--tracks", "2"], covers=("several tracks",)),
    "tracks_pieces": Case("tracks_s24", (damage.pieces, 1.), covers=("sound in long pieces",), sync=.2),
    "pieces": Case("s16le", (damage.pieces, .5), covers=("sound in long pieces",), sync=.2),
    # ---- containers other than MP4 and MOV, without their start
    "avi_mjpeg": Case("avi_mjpeg", "start_missing"), "mkv_h264": Case("mkv_h264", "start_missing"), "mkv_hevc_mp3": Case("mkv_hevc_mp3", "start_missing", sound=None, files=("sound.mkv",)),
    "mkv_vp8": Case("mkv_vp8", "start_missing"), "webm_vp9": Case("webm_vp9", "start_missing"), "webm_av1": Case("webm_av1", "start_missing"),
    "ts_h264": Case("ts_h264", "start_missing", of_all=True, pictures=.7, sound=.7), "ts_hevc": Case("ts_hevc", "start_missing", of_all=True, pictures=.7, sound=.7),
    "mpg": Case("mpg", "start_missing", of_all=True, pictures=.75, sound=.7), "m2v": Case("m2v", "start_missing", of_all=True, pictures=.75, sound=None, timing=False),
    # ---- sound alone
    "sound_alone": Case("m4a", "payload", pictures=None, covers=("sound alone",)), "adts": Case("adts", "start_missing", pictures=None), "mp3": Case("mp3", "start_missing", pictures=None),
    "ac3": Case("ac3", "start_missing", pictures=None), "flac": Case("flac", "start_missing", pictures=None),
    "ogg": Case("ogg", "start_missing", status="identified only", covers=("told, not recovered",)),
    # ---- every kind of damage, on the two formats that matter most
    **{f"{f}_{d}": Case(f, d) for f in ("h264", "hevc") for d in ("no_index", "payload", "copy_stopped")},
    **{f"{f}_{d}": Case(f, d, **rough(s)) for f in ("h264", "hevc") for d, s in dict(start_missing=.9, middle_only=.9, hole=.9, holes=.7, bytes_lost=.9, swapped=.7, junk_around=.95).items()},
    "h264_bit_errors": Case("h264_long", "bit_errors", **rough(.7)), "hevc_bit_errors": Case("hevc", "bit_errors", **rough(.7)),
    # ---- damage that other formats have to get over
    "prores_copy_stopped": Case("prores", "copy_stopped"), "s16le_copy_stopped": Case("s16le", "copy_stopped"), "vp9_copy_stopped": Case("webm_vp9", "copy_stopped"), "amr_copy_stopped": Case("amr", "copy_stopped"),
    "prores_hole": Case("prores", "hole", **rough(.9)), "mpeg4_hole": Case("mpeg4", "hole", **rough(.9)), "vp9_hole": Case("webm_vp9", "hole", **rough(.75)), "flac_hole": Case("flac", "hole", pictures=None, sound=.8, timing=False),
    "text_mode": Case("mpeg4", "text_mode", says=("transfer",)), "text_mode_amr": Case("amr", "text_mode", says=("transfer",)),
    # ---- settings that are still in the file
    "stored": Case("h264", "none", covers=("settings from the file",), says=('"stored": "file"',)), "stored_hevc": Case("hevc", "none", covers=("settings from the file",), says=('"stored": "file"',)),
    "stored_half": Case("h264", "half_index", covers=("settings from the file",), says=('"stored": "file"',), sync=.2),
    "foreign_index": Case("h264", (damage.foreign_index, "{h264_chroma}"), covers=("wrong settings in the file",)),
    # ---- a working file of the same camera
    "reference": Case("h264_10bit", options=["--reference", "{h264_10bit_like}"], says=('"stored": "reference"',), covers=("10-bit H.264",)),
    "reference_wrong": Case("h264", options=["--reference", "{hevc}"], silent=('"stored": "reference"',)),
    # ---- what the user says
    "ask_contrast": Case("h264_cavlc", pictures=0, strange=None, offers=dict(init_qp=31), covers=("questions",)),
    "set": Case("h264_cavlc", options=["--set", "init_qp=31"], covers=("answers",)),
    "ask_rate": Case("low_rate", timing=False, listen=False, offers=dict(rate=8000), covers=("questions",)),
    "rate": Case("low_rate", options=["--rate", "8000"], covers=("answers",)), "fps": Case("low_rate", options=["--fps", "15"], covers=("answers",)),
    "channels": Case("s16be_mono", options=["--channels", "1"]), "size": Case("h264", options=["--width", "640", "--height", "360"]),
    "ask_matrix": Case("mpeg4_matrix", pictures=0, strange=None, says=("--set mpeg_quant=1",), covers=("questions",)), "set_matrix": Case("mpeg4_matrix", options=["--set", "mpeg_quant=1"], covers=("answers",)),
    "wrong_hints": Case("s16le", options=["--rate", "11000", "--fps", "77", "--width", "720", "--height", "576", "--set", "nonsense=1"], covers=("wrong hints",)),
    "ignore_headers": Case("hevc", "none", options=IGNORE, silent=('"stored"',)),
    "video_only": Case("h264", options=["--video-only"], sound=None, timing=False), "sound_only": Case("h264", options=["--sound-only"], pictures=None),
    # ---- the new file
    **{f"to_{k}": Case("h264", options=["--container", k], ending=k, covers=(f"writes {k}",)) for k in ("mp4", "mov", "mkv")},
    "by_name_mp4": Case("h264", ending="mp4", covers=("kind of file by name",)), "by_name_mov": Case("s16le", ending="mov", covers=("kind of file by name",)),
    "wav": Case("s16le", options=["--wav"], files=("audio.wav",)),
    # ---- cameras
    "gopro": Case("gopro_hero7", says=("Hero7 Black",), files=("telemetry.gpmf",), covers=("GoPro labels and telemetry",)),
    "sony": Case("sony_a7s", says=("ILCE-7S",), sound=None, timing=False, covers=("Sony scaling tables",)),
    "sony_unknown": Case("sony_a7s", pictures=0, sound=None, strange=None, timing=False, says=("scaling tables",), environment=dict(UNCORRUPT_WITHOUT_TABLES="ILCE-7S"), covers=("Sony scaling tables",)),
    "iphone": Case("iphone_14pro", sound=None, covers=("iPhone HEVC",)),
    # ---- nothing to find
    **{f"nothing_{k}": Case("", (damage.nothing, k), status="nothing found", covers=("nothing to find",)) for k in ("random", "zeros", "text", "packed", "empty")},
}
