# uncorrupt

# **[Open uncorrupt in your browser](https://emcodem.github.io/uncorrupt/)**

**Nothing to install, and your file never leaves your computer.** For large files there are faster
[programs for Windows and Linux](https://github.com/emcodem/uncorrupt/releases/latest).

Recovers audio and video from bytes whose container is broken, truncated or missing.
No reference file is needed: missing decoder settings are worked out from the bitstream.

There are three ways to use it, all with the same engine (`core/`):

- **[Web page](https://emcodem.github.io/uncorrupt/)** (`web/`), the main way: runs in the browser, the file never leaves the computer. One thread, so large files take long.
- **Windows program** (`gui/`): the same page in a window, with all processor cores.
- **Command line** for Windows and Linux: `uncorrupt broken_file [-o DIR]`, see `uncorrupt --help`.

The result is one file, `recovered.*` (video copied, not compressed again), of the kind the input's name says: MP4, MOV or MKV.
`--container` chooses another; page and window want it chosen if the name says nothing. What does not fit there goes into one that takes it. Beside it lies `report.json` with
every setting and whatever stayed uncertain. Where the data cannot decide, the page shows versions to look at or listen to;
on the command line the report lists them, to be chosen with `--set chroma_qp=-2`, `--rate 48000`, `--tracks 2` or `--channels 2`.

Decoder settings that are still in the file are tried first. If you have a working file of the same camera or program,
name it with `--reference working_file`: its settings are used if the broken file reads with them.

Rebuilt without headers: H.264, HEVC, ProRes, VP9/VP8/AV1 and MP3/Opus in Matroska blocks, MJPEG in AVI and MOV, AAC,
PCM (16, 24, 32 bit and float), Apple Lossless, AMR, QCELP, MPEG-4 Part 2, H.263.
Files spoilt by a transfer in text mode are repaired first. If a copy broke off and left a file of full size that is empty from some point
on, everything before that point is used.
Streams that describe themselves (TS, MP3, AC-3, FLAC ...) are copied into a new file.

## Differences to untrunc
[untrunc](https://github.com/anthwlock/untrunc) has the same purpose and a different approach. As of December 2026, going by its
documentation and source code; the two have not been compared on the same files.

| | untrunc | uncorrupt |
|---|---|---|
| Working file of the same camera | always needed; layout and settings come from it | optional; settings are worked out from the data |
| Meant for | MP4, M4V, MOV and 3GP that are cut off or lack the index | any broken container or bare data, including MKV and AVI |
| Video | H.264, HEVC, ProRes, MPEG-4 Part 2 | also H.263, MJPEG, and VP8, VP9, AV1 from Matroska |
| Sound | AAC, AMR, PCM | also Apple Lossless, QCELP, and MP3, Opus from Matroska |
| Several sound tracks | as in the working file | AAC and uncompressed, up to 8, told apart by how the sound goes on; can fail on short files with long pieces of sound |
| Sony RSV (interrupted recording) | yes, with an option for it | no |
| Sony XAVC | from the working file | without one only for known models, tested on A7 III, A7S and A7S II; 10-bit H.264 needs one |
| Canon's own index in HEVC recordings | used | not used |
| Timecode and other data tracks | some of them | only GoPro telemetry, as a separate file |
| Settings that stay uncertain | do not arise, the working file has them | reported, with versions to choose from |
| Runs as | command line and window program | command line (Windows, Linux), Windows program, web page |

With a working file at hand, untrunc has fewer things to guess. It has also been used on real damaged files for years, while most
tests of uncorrupt use intact recordings that were damaged on purpose.

## Limits
- What is overwritten or was never written cannot come back. The bytes of the recording have to be there, in their order.
- Sound that is nearly pure hiss is not recognized as sound, or taken for something else.
- If the start is lost and the file keeps sound in long pieces (half a second or more), sound and pictures can be off by up to one piece.
- Phones that vary the time between pictures: that timing is lost with the index, and the result has an even rate.
- Not supported: Sony RSV, Canon's own index, timecode tracks, FLV without its start. HEVC with tiles is untested, and so is Safari.
- Play the result from start to end before you delete the broken file.

## Building the programs
FFmpeg is built from source with only the parts needed (`native/components.sh`) and becomes part of the programs.

    native\ffmpeg.cmd        # Windows: once, about 3 minutes; needs Visual Studio with C++, Git and nasm (NASM=folder of nasm.exe)
    gui\build.cmd            # the window program and the command line, then gui\package.ps1
    native/build.sh          # Linux: the command line, build_native/cli-linux/core/cli/uncorrupt
    web/build/build.sh       # the browser version, on Linux or WSL
    native/release.sh        # after all of these: the files for the release page, with the source of uncorrupt and FFmpeg

GitHub builds and tests all three versions on every push. The tests make their own files: `python tests/run.py`, see `tests/README.md`.

`core/analysis` finds the units and reads headers, `core/media` is the layer over FFmpeg, `core/recover` the recovery itself
(interface: `recover.h`), `core/cli` and `core/web` are the command line and the binding for the browser.

`uncorrupt/` is the Python prototype the C++ version is measured against. It needs `build.cmd` once (HEVC only):

    .venv\Scripts\python -m uncorrupt broken_file [-o out_dir]

The sections below name the prototype's files; the C++ files have similar names.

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

The prototype ignores in-band parameter sets on purpose, so tests cannot cheat; the C++ version does with `--ignore-headers`.

## How MPEG-4 Part 2 and H.263 are solved
`mpeg4.py` finds the width of the time field from the marker bits around it, then the largest picture size that decodes
without complaint. The decoder says how many bits are left after each picture: that is the sound. H.263 states its size.
Some old phones only number their pictures; then the sound stored between them is the clock.

GoPro cameras label every sample with its type, size and duration (`gopro.py`). That gives the exact layout and frame rate
even without the index, and the telemetry (GPS, motion) is saved unchanged as `telemetry.gpmf`.

`known.py` holds tables of cameras that nobody could guess (Sony XAVC S), used only if the file bears that camera's marks.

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
    .venv\Scripts\python tests\real.py [names]     # real files of old phones and cameras, see the top of the script
    .venv\Scripts\python tests\stopped_copy.py     # copies that broke off: full size, but only zeros from some point on
    .venv\Scripts\python tests\text.py             # files spoilt by transfer in text mode
    .venv\Scripts\python tests\matrix.py [file] [fault]   # 11 kinds of damage on every file

C++ version, compared with the prototype and the originals:

    .venv\Scripts\python tests\analysis_parity.py   # also media_parity.py
    .venv\Scripts\python tests\cli.py               # also cli_hevc.py, cli_sound.py, cli_camera.py, cli_formats.py
    .venv\Scripts\python tests\cli_tracks.py        # one and several sound tracks; --long: longer files
    node web\test\run.mjs                          # the page with made-up stories; engine.mjs: real recoveries in the browser
    node web\test\saving.mjs                       # Chrome's or Edge's real "Save as" dialog, on a desktop nobody sees (Windows)
    node gui\test\run.mjs                          # the Windows program, from PowerShell

## License
GPL-2.0-or-later, see `LICENSE`.
