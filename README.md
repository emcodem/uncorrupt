# vrecover

Recovers audio and video from bytes whose container is broken, truncated or missing.
No reference file is needed: missing decoder settings are worked out from the bitstream.

    build.cmd                                      # native core, needs Visual Studio with C++ (HEVC only)
    .venv\Scripts\python -m vrecover broken_file [-o out_dir]

Writes `recovered.mkv` or `.mov` (video copied, not re-encoded), `audio.wav`, `report.json` with every
setting and whatever stayed uncertain, and `*_choices.png` when a setting had to be judged by eye.
If another picture in there looks better, run again with its value, which can be given several times:

    .venv\Scripts\python -m vrecover broken_file --set init_qp=23 --set chroma_qp=-2

If you have a working file of the same camera or program, name it. Its settings are used if the broken file reads with
them, which is faster and leaves nothing to guess; otherwise the search runs as usual:

    .venv\Scripts\python -m vrecover broken_file --reference working_file

Rebuilt without headers: H.264, HEVC, ProRes, VP9/VP8/AV1 and MP3/Opus in Matroska blocks, MJPEG in AVI and MOV, AAC,
PCM (16, 24, 32 bit and float), Apple Lossless, AMR, MPEG-4 Part 2.
Streams that describe themselves (TS, MP3, AC-3, FLAC ...) are handed to ffmpeg.

`vrecover/` is the Python prototype. `core/` is the start of the portable C++ core for the final tools.

## How H.264 is solved
1. `nal.py`     finds length-prefixed units among other data
2. `infer.py`   scores header layouts by how many bits they explain (counters, CABAC, weights)
3. `search.py`  decodes one row to get QP and an approximate width, then the exact width, then the height
4. `visual.py`  settles what decoders cannot notice: a keyframe should look like the picture before it
5. `audio.py`   decodes the gaps as AAC or PCM; samples per picture gives sample rate and frame rate

Raw PCM says nothing about its speed. Sound bytes between the first 100 pictures = rate x channels x sample size
/ frame rate, and few common combinations fit. Whatever else fits is written to `sound_versions/` to compare by ear
and can be chosen with `--set rate=48000 --set channels=2`.

## How HEVC is solved
ffmpeg's HEVC decoder accepts many wrong settings silently, so `core/hevc_parse.cpp` reads the symbols itself.
1. `layouts`     header layouts that are legal for all slices and point at pictures that exist
2. `by_signal`   wrong settings turn data into noise, and noise fits the decoder's own probabilities perfectly.
                 The settings under which the first blocks deviate most are right, whatever the picture size
   `by_rows`     iPhones code each block row separately and list the sizes: the first row must end on a known byte
3. width         the wrong one loses the thread in the second block row
4. proof         every slice must end exactly on its last bit
5. `nal.fill`    reads the gaps again, accepting only units that pass that proof
6. `explicit`    some encoders keep reference lists in the lost header; they are guessed, judged over whole
                 groups of pictures and written into each slice

In-band parameter sets are currently ignored on purpose, so tests cannot cheat.

## Tests
    .venv\Scripts\python tests\make_corpus.py      # needs ffmpeg; nvenc/qsv cases need that hardware
    .venv\Scripts\python tests\hevc_truth.py       # HEVC parser against the real settings of 14 encoder setups
    .venv\Scripts\python tests\check.py [names]    # recovers and compares with the originals
    .venv\Scripts\python tests\gopro.py            # GoPro samples cut at 80% (corpus/gopro_dl)
    .venv\Scripts\python tests\get_cameras.py      # real GoPro, iPhone, iPad and Pixel HEVC recordings (about 370 MB)
    .venv\Scripts\python tests\camera.py [names]   # those, cut at 80%, compared picture by picture
    .venv\Scripts\python tests\sound.py [names]    # raw sound formats, compared sample by sample
    .venv\Scripts\python tests\like.py [names]     # with a reference file, fitting and wrong ones
    .venv\Scripts\python tests\old.py [names]      # MPEG-4 Part 2, Apple Lossless and AMR
    .venv\Scripts\python tests\matrix.py [file] [fault]   # 11 kinds of damage on every file

## License
GPL-2.0-or-later, see `LICENSE`.
