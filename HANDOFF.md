# Handoff: video recovery tool `uncorrupt`

As of 2026-12-27, branch `main`. Nothing has been pushed or published. Results below that name commit `b66ec81` are from before the C++ version.

## What it is
Recovers audio and video from broken containers or nearly any bitstream, **without needing a working reference file**.
Missing decoder settings are worked out from the bitstream, by trial decoding and by plausibility. Where the data cannot
decide, the user picks between versions, "a little bit like an analog TV tuner".

## Decisions made by the user
- Name: `uncorrupt` (replaces the working name `vrecover`, renamed throughout after commit `b66ec81`).
- Final products: Linux command line, browser tool on a static GitHub Pages site, Windows command line and GUI.
- Python is for prototyping and testing only.
- Open source under the GPL (`LICENSE`: GPL-2.0-or-later).
- Support at least what untrunc supports. Its code may be reused; some of its files carry no license header of their own,
  so check the terms before copying.
- Cover the broadest range of damage, not only a missing `moov`; test on many self-made cases.
- For raw PCM: offer several WAV versions, or ask for the sound properties.

## Open
- Name `uncorrupt`, looked up 2026-12-27: on PyPI it is a tool for gene names in spreadsheets (shitcoinsherpa/UnCorrupt); npm, crates.io, Debian, Homebrew, AUR, winget,
  Chocolatey and Snap are free, and no video tool has that name. Near: jikovec/Uncorrupter (Python, salvages pictures and video). No trademark register was searched.
- Samples: Sony RSV, Canon HEVC MP4, a second Sony XAVC S clip.

## State of the prototype
- Video: H.264, HEVC, MPEG-4 Part 2, H.263, ProRes, MJPEG; VP8, VP9, AV1 from Matroska blocks.
- Sound: AAC, PCM, Apple Lossless, AMR, QCELP; MP3 and Opus from Matroska blocks.
- Self-describing streams (TS, MP3, AC-3, FLAC and so on) are handed to ffmpeg.
- Optional `--reference FILE`, used only if the broken file reads with its settings.
- GoPro: labels in front of every sample give exact layout, frame rate and telemetry.
- Transfer damage: text-mode line endings are undone; zeros turned into spaces only partly.

`README.md` explains how each format is solved, how to build, and lists the test commands.

## Last test results of the prototype
Run on commit `b66ec81`: check 48/48, sound 12/12, like 14/14, old 13/13, text 4/4, GoPro damage cells 110 of 110
passed or offered the right choice.

Run on the commit before it, or just before that: all damage cells 526 pass, 12 ask, 1 fail; camera (HEVC) 12/12;
real old phones and cameras 29/38, one of those a clip skipped as too short. Before the last commit, `gopro.py` passed
10/10 and the four GoPro HEVC files passed `camera.py` with the label code in place.

## Known gaps (prototype; C++ where noted)
- `real.py`: 8 phone files have timing errors of 0.3 to 3 s (pictures exact); `pvvideo_14_` has no intact original.
- `hevc_x265_444 short_stub` fails without a reference file.
- Sony (`tests/full/sony.py`, clips in `corpus/incoming_sony/`): A7 III, A7S and A7S II come back exact, but with tables taken from
  those same clips. That shows the tables are applied correctly, not that they fit other recordings. A file from another
  model gets wrong brightness and a warning. The limits for "confirmed" (1.3, 1.7) rest on two clips. More clips needed.
  - H.264 4:2:2 10-bit (S-I) works only with a reference file; HEVC 4:2:2 (HS) needs more search time and its scaling lists.
- `x264_interl`: 32 of 100 pictures are slightly off (up to 11 levels), and `check.py` does not notice.
- Uncertain or wrong on some iPhone files: variable frame timing is lost, iPhone 12 mini frame rate and sound rate.
- 4K HEVC is slow. The prototype reads the whole file into memory, C++ does not.
- HEVC tiles are untested. Canon's index, Sony RSV, timecode and other cameras' data tracks are not supported.
- FLV with H.264 (OBS) whose start is missing is not recovered, by neither version.

## C++ version
All formats of the prototype are ported. Programs: `build_cli/core/cli/uncorrupt.exe`, `build_gui/gui/uncorrupt-window.exe`
(package: `build_gui/package`, 8.8 MB), `build_native/cli-linux/core/cli/uncorrupt`, `build_web/site` (any static web server).

Results on the reviewed code, 2026-12-27: `cli.py` 27/27, `cli_sound.py` 37/37, `cli_formats.py` 102/102, `cli_camera.py` 126/126,
`cli_hevc.py` 52/52, `cli_tracks.py` 92/97 (4 known, 1 asks), with `--long` 31/34 (3 known), `media_parity.py` 24/24, `analysis_parity.py`,
`web/test/run.mjs`, `web/test/engine.mjs`, `web/test/saving.mjs` (Chrome and Edge) and `gui/test/run.mjs` all passed. `cli.py` compares with a frozen prototype (`--proto`), because the current one reports a new setting `lists`.
Commit `b66ec81` of the prototype can serve as that copy, under the new name.

- Copies that broke off (full size, only zeros from some point on): `filled()` in `core/recover/mend.cpp` lets the file end where the data does, if
  64 KB or more are empty, and says so (finding `copy`). `tests/full/stopped_copy.py` 70/70: same packets as from the file cut off there. Before, ProRes, Motion JPEG,
  VP9 and AMR were lost wholly or partly. Only in C++, not in the prototype.
- `gui/test/run.mjs`, case `late`, once waited in vain for the state `running` on a fully loaded machine; alone it passed twice.
- Several sound tracks (AAC and PCM, up to 8) are told apart in `core/recover/tracks.cpp` by how each piece goes on, in Matroska by the block
  headers. `--tracks N` or the page's "Sound tracks" field sets the number. Weak: 1 s pieces in files of a few seconds (asks), tracks can swap
  after a hole if each has its own gap, two silent tracks count as one. A wrong number told can deal one track out over two.
- The longer a file, the more bytes in its sound look like pictures by chance. `fitting()` in `core/analysis/infer.cpp` throws those out; before
  2026-12-27 they spoilt sync or speed in many files with raw sound of about a minute, also with one track. HEVC checks its slices by reading them.
- A zeroed hole of several gaps counts as sound but not as pictures (`cli_tracks.py --long`, the two `_hole` cases): `find_pcm` and the timing.
- Matroska without its header: sound is placed by the block times plus 1024 samples, because FFmpeg shifts AAC by one encoder frame and says so
  only in the lost header. A file from a program that does not shift would have its sound 21 ms early. With H.264/HEVC and AAC, a further track
  of another kind (such as Opus) is left out and reported. Holes in the middle are closed up.
- A hopeless file with HEVC marks keeps the search busy for minutes with few threads (2 to 3.5 minutes with 2). It ends by itself.
- Review of 2026-12-27: 1960 damaged files (500 of them on the final code) under the address and undefined-behaviour checks of gcc, no finding. `core/recover/folder.cpp`
  never writes over the input or the reference file.
- FFmpeg comes from `native/` (list of parts: `native/components.sh`), static, GPL version 2 or later. H.264 decoding is
  15 to 20 % slower than with the full package in `third_party/`, probably because MSVC cannot use FFmpeg's inline assembly.
- Configure with `-DCMAKE_BUILD_TYPE=Release`; build folders made before 2026-12-26 08:00 may still say Debug.
- The page uses one thread, because GitHub Pages allows no shared memory. Several workers would need JSPI and judge jobs as
  plain data; estimated gain 2.5 to 4 times.
- One output file, of the input's kind (user's decision): `wanted()` in `core/recover/recover.cpp`, `KINDS` in `web/app.js` for the page's
  "Save as" field. In Chrome and Edge the page asks for the place first and writes there directly (`web/saver.js`, `Chosen` in `core/web/files.js`);
  Firefox and Safari have no such dialog and use private storage. `web/test/saving.mjs` works the real
  dialog without anybody: `desktop.py` starts the browser on an invisible Windows desktop. Browsers refuse places below AppData, so it uses `out/`.
  The browser empties a file picked there at once, so the dialog at first lists only `*.recovered.mp4` and the like (never the ending of a file in use;
  a private file type, since for a known one the browser adds `*.mp4` again). Left over: typing the broken file's full name, or picking it under
  "All Files" (Windows always offers that), and confirming that it be replaced. A directory picker would rule that out, but Chrome refuses Downloads, Desktop and Documents there. A place that cannot be written: button instead.
- The page is one plain view without dialogs of its own (user's wish): file, options, progress, findings; no picture above 200 px. Settings that
  can spoil a result stand in a group of their own with a warning (user's wish).
- Large files in the page: 4.3 GB of H.264 took 130 s in Chrome, no process above 520 MB. In a private window Chrome keeps private storage in
  memory with a small limit, so large results only work there when saved straight to a place. Chrome keeps about 5 KB per read until the end,
  so few large reads matter (`BLOCK` in `core/web/browser_file.cpp`).
- Untested: Safari, real Windows 10, files over 4 GB through the window. A full disk and network drives do not matter (user, 2026-12-26).
- MP4 from open-GOP recordings (Sony a7S II): the first 2 pictures come before the first key picture in display order and are hidden by the edit
  list; the camera's own file shows them, and so does our MKV. The data is in the file. Stays so (user, 2026-12-26).
- The programs contain source paths of the build machine. Does not matter (user, 2026-12-27).
- `native/release.sh` collects the files for the release page in `build_release`, FFmpeg's source among them (user's decision); the site carries it too.
  The Linux program is linked statically, and was run in a root folder without any libraries.
- A release: raise VERSION in `gui/CMakeLists.txt`, commit, push `main`, then push a tag like v0.1.1. GitHub tests everything and puts a
  draft together; check its files, write the text, publish it.
- Published 2026-12-27: v0.1.0 on github.com/emcodem/uncorrupt, web version on GitHub Pages. `.github/workflows/build.yml`
  updates that page from `main` when all tests have passed; the branch `gh-pages` was the source before and is no longer used.
- Tests: `tests/README.md`. `tests/run.py` is the one for every day and for GitHub, `tests/full/` the large collection on this computer.
  It found three mistakes of v0.1.0, all with short files: HEVC was tried first and for minutes where raw sound covers more of the file than
  the pictures; the last slice of H.264 pictures was dropped where there were few, so that the picture came back too low; AAC alone was taken for
  Apple Lossless. The large collection gives the same results as before.
- `gui/test/run.mjs` keeps its windows off the screen and never takes the keyboard (user's wish): cloaked, and a hook refuses activation (`hidden()` in
  `gui/main.cpp`, only in the test program). WebView2 does not work on a separate desktop: 0x80070578.

## Practical notes
- Run Python as `.venv\Scripts\python`; test files are in `corpus/` (not in git).
- `UNCORRUPT_THREADS` limits the load. Long test runs work best on a frozen copy of the code, split into parallel parts.
- Frozen copies in the old session's scratchpad contain a junction `corpus` to the real one. **Never delete those
  copies recursively**, or the real test files may go with them.
