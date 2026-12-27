#!/usr/bin/env bash
# Builds the command line for Linux: native/build.sh. The program is build_native/cli-linux/core/cli/uncorrupt; FFmpeg is
# inside it. Needs cmake 3.20+, a C++20 compiler and what native/ffmpeg.sh asks for, on Debian and Ubuntu:
#   sudo apt install build-essential cmake nasm curl gpg xz-utils
# JOBS: parallel compile jobs (default 8). Another target: native/build.sh recover_api_test (then in core/recover)
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
command -v cmake >/dev/null || { echo "cmake is missing" >&2; exit 1; }
bash "$ROOT/native/ffmpeg.sh"
b=$ROOT/build_native/cli-linux
cmake -S "$ROOT" -B "$b" -DCMAKE_BUILD_TYPE=Release -DUNCORRUPT_MEDIA=ON -DUNCORRUPT_FFMPEG_DIR="$ROOT/build_native/ffmpeg-linux" \
  -DCMAKE_EXE_LINKER_FLAGS="-static -s"      # runs on every distribution, however old its libraries are
targets=("$@"); [ $# -gt 0 ] || targets=(uncorrupt)
cmake --build "$b" -j "${JOBS:-8}" --target "${targets[@]}"
ls -l "$b/core/cli/uncorrupt"
