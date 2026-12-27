# Tests

`run.py` makes healthy recordings with FFmpeg, breaks them in every way we know, lets uncorrupt recover them, and compares the
result with the recording. It takes about a minute and needs nothing but this repository:

    pip install -r tests/requirements.txt
    python tests/run.py                    # the command line program that was built last, or --exe FILE
    python tests/run.py h264 sony          # only cases whose names begin like this
    python tests/run.py --on web           # the same cases through the web page (Node 22, Chrome or Edge, build_web/site)
    python tests/run.py --features         # which case tests which feature, and what is not tested here

GitHub runs this for Linux, Windows and the web page on every push (`.github/workflows/build.yml`).

## How it is built

| File in `suite/` | Holds |
|---|---|
| `sources.py` | the healthy recordings: one line each, named after what is special about it |
| `damage.py` | what can happen to a file: index lost, cut off, holes, a copy that stopped, sent as text ... |
| `cases.py` | the list: a source, a damage, what the user says, and what has to come back |
| `check.py` | the comparison with the recording: every picture and all sound, exactly, and both in time |
| `features.py` | what the program can do. Formats and options are read from the program's own source |

`clips/` has the few recordings FFmpeg cannot make, under 10 MB. The files made and the results are in `out/suite`.

**What counts as right:** the test looks up which packets of the recording are still whole in the broken file, and decodes those with
the recording's own settings. That is the most anybody can get back, and nearly all of it has to be there. So no expected results
are stored, and a new case needs no numbers.

**A new feature** needs a line in `cases.py`, and in `features.py` if it is neither a format nor an option. A decoder, a parser, an
option of the command line or a kind of damage without a case makes the run fail; exceptions stand in `MISSING` with the reason.

## Pages and windows

What a person sees and does is tested apart from what comes back, with files of the same cases (`web/test/files.mjs`):

    node web/test/run.mjs                  # the page alone, with canned stories
    node web/test/engine.mjs               # the finished page with the real engine
    node web/test/saving.mjs               # the browser's own save dialog; Windows only, not on GitHub
    node gui/test/run.mjs                  # the window program; nothing shows on the screen

## The large collection

`full/` has older and deeper tests: real files of many cameras and phones, every damage on every file, long recordings with up to
eight sound tracks, and comparisons with the Python prototype in `uncorrupt/`. They need `corpus/`, 4 GB that are not in the
repository because much of it may not be passed on. Run them before a release or after a change to the search.
