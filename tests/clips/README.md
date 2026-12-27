# Recordings that FFmpeg cannot make

Everything else the tests need is made on the spot (`tests/suite/sources.py`). Keep this folder small, under 10 MB, and only put in
what may be passed on.

| File | From | License |
|---|---|---|
| `gopro_hero7.mp4` | [gopro/gpmf-parser](https://github.com/gopro/gpmf-parser/tree/main/samples), `samples/hero7.mp4`, (c) GoPro | Apache 2.0 or MIT |
| `sony_a7s.mp4` | Alejandro Sánchez de Miguel, Miguel Ángel Gomez, "Geminids 2016 (part 2)", [zenodo.org/records/801598](https://zenodo.org/records/801598), `C0157.MP4` | [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) |
| `iphone_14pro.mov` | Enoch Leisure and others, "Jasper South Wildfire citizen video capture", [zenodo.org/records/17009070](https://zenodo.org/records/17009070), `IMG_9185.MOV` | CC BY 4.0 |
| `h264_nvenc`, `h264_qsv`, `h264_mediafoundation`, `hevc_nvenc`, `hevc_nvenc10`, `hevc_qsv` | test pictures of FFmpeg, encoded for this project by a graphics card, a processor or Windows | as uncorrupt |

The three recordings were changed: `shorten.py` kept the index and only the first 1.5 MB (Sony 3.3 MB) of pictures and sound.
