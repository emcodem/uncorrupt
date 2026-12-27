#!/usr/bin/env bash
# Builds the browser version from a clean checkout, on Linux or in WSL: web/build/build.sh [fetch|ffmpeg|code [TARGET...]|site|all]
# site: the engine and everything the page needs, in build_web/site, ready for any static web server.
# Needs bash, curl, git, gpg, xz, make, cmake 3.20+, ninja, python3 and a C compiler. Installs nothing outside
# third_party/ (sources and compiler, about 1.5 GB) and build_web/ (results). FFmpeg's version and parts: native/components.sh.
# CORE: another copy of core/ to build from, such as a frozen one; core/web is always taken from here.
# JOBS limits the parallel compile jobs (default 10). In WSL on a Windows drive the compiler needs 25 s for one link, so
# there the work happens on a copy in WORK, /var/tmp/uncorrupt_web by default; it can be deleted at any time.
set -euo pipefail
EMSDK_VERSION=7.0.5                  # git tag of the official repository
EMSDK_COMMIT=5ae2b4675db7bf3f066f9b2c74f6e45837e2c0dd
JOBS=${JOBS:-10}
PATH=$PATH:$HOME/.local/bin
for t in curl git gpg xz make cmake ninja python3 cc; do command -v $t >/dev/null || { echo "$t is missing" >&2; exit 1; }; done

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
source "$ROOT/native/components.sh"
THIRD=$ROOT/third_party; OUT=$ROOT/build_web; SRC=$THIRD/ffmpeg-src/ffmpeg-$FFMPEG_VERSION; EMSDK=$THIRD/emsdk
WORK=${WORK:-$OUT}
[ "$(stat -f -c %T "$ROOT")" != v9fs ] || [ "$WORK" != "$OUT" ] || WORK=/var/tmp/uncorrupt_web

fetch() {
  fetch_ffmpeg "$SRC"
  if [ ! -d "$EMSDK" ]; then
    git -c core.autocrlf=false -c advice.detachedHead=false clone -q --depth 1 --branch "$EMSDK_VERSION" https://github.com/emscripten-core/emsdk.git "$EMSDK"
  fi
  [ "$(git -C "$EMSDK" rev-parse HEAD)" = "$EMSDK_COMMIT" ] || { echo "$EMSDK is not at $EMSDK_COMMIT" >&2; exit 1; }
  if [ ! -x "$EMSDK/upstream/emscripten/emcc" ]; then (cd "$EMSDK" && ./emsdk install "$EMSDK_VERSION" && ./emsdk activate "$EMSDK_VERSION"); fi
}

copy() {      # one folder into WORK, once per version
  [ "$(cat "$WORK/$2.version" 2>/dev/null)" != "$3" ] || return 0
  rm -rf "${WORK:?}/$2"; mkdir -p "$WORK/$2"
  tar -C "$1" -cf - . | tar -C "$WORK/$2" -xf -
  echo "$3" > "$WORK/$2.version"
}

environment() {
  if [ "$WORK" != "$OUT" ]; then
    copy "$EMSDK" emsdk "$EMSDK_VERSION"; EMSDK=$WORK/emsdk
    copy "$SRC" ffmpeg-src "$FFMPEG_VERSION"; SRC=$WORK/ffmpeg-src
  fi
  export EMSDK_QUIET=1
  source "$EMSDK/emsdk_env.sh"
}

ffmpeg() {
  local b=$WORK/ffmpeg-build
  local flags=(
    --prefix="$OUT/ffmpeg" --enable-cross-compile --target-os=none --arch=wasm32
    --cc=emcc --cxx=em++ --ar=emar --ranlib=emranlib --nm=emnm --extra-cflags=-msimd128
    --disable-pthreads "${FFMPEG_FLAGS[@]}")
  mkdir -p "$b"
  if [ "$(cat "$b/flags" 2>/dev/null)" != "${flags[*]}" ]; then
    (cd "$b" && "$SRC/configure" "${flags[@]}" && printf '%s\n' "${flags[*]}" > flags)
  fi
  make -C "$b" -j"$JOBS" install >"$b/make.log" 2>&1 || { tail -30 "$b/make.log" >&2; exit 1; }
}

code() {
  emcmake cmake -S "$ROOT/web/build" -B "$WORK/code" -G Ninja -DCMAKE_BUILD_TYPE=Release -DUNCORRUPT_FFMPEG_DIR="$OUT/ffmpeg" -DUNCORRUPT_CORE="${CORE:-}"
  cmake --build "$WORK/code" -j "$JOBS" ${1:+--target "$@"}
  mkdir -p "$OUT/tests"
  local f
  for f in probe.mjs judge_bench.js media/media_parity.js analysis/analysis_dump.js; do
    [ ! -f "$WORK/code/$f" ] || cp "$WORK/code/$f" "$WORK/code/${f%.*}.wasm" "$OUT/tests/"
  done
}

site() {      # the page with its engine, without the mock and the tests, and what the licenses ask for
  code engine
  local s=$OUT/site v f lib=$EMSDK/upstream/emscripten/system/lib
  v="$(date -u +%Y-%m-%d) ($(git -C "$ROOT" describe --always --dirty 2>/dev/null || echo unknown))"
  rm -rf "$s"; mkdir -p "$s/licenses"
  cp "$ROOT"/web/{index.html,app.js,saver.js,texts.js,style.css,icon.svg} "$WORK/code/engine.js" "$WORK/code/engine.wasm" "$s/"
  sed "s/^const VERSION = 'development'.*/const VERSION = '$v';/" "$ROOT/web/worker.js" > "$s/worker.js"
  # everything engine.wasm is made of, apart from FFmpeg, whose own archive goes next to it, and the compiler
  f=$(mktemp -d "$WORK/source.XXXXXX")
  mkdir "$f/uncorrupt"
  cp -r "$ROOT"/{LICENSE,README.md,CMakeLists.txt,native,web} "$f/uncorrupt/"
  cp -r "${CORE:-$ROOT/core}" "$f/uncorrupt/core"
  rm -rf "$f/uncorrupt/core/web"; cp -r "$ROOT/core/web" "$f/uncorrupt/core/"
  tar -C "$f" --sort=name --owner=0 --group=0 --numeric-owner -czf "$s/uncorrupt-source.tar.gz" uncorrupt
  rm -rf "$f"
  f=$(ffmpeg_archive); cp "$f" "$s/"
  cp "$ROOT/LICENSE" "$s/licenses/GPL-2.0.txt"
  cp "$SRC/LICENSE.md" "$s/licenses/ffmpeg-LICENSE.md"
  cp "$EMSDK/upstream/emscripten/LICENSE" "$s/licenses/emscripten.txt"
  cp "$lib/libc/musl/COPYRIGHT" "$s/licenses/musl.txt"
  for f in libcxx libcxxabi libunwind compiler-rt; do cp "$lib/$f/LICENSE.TXT" "$s/licenses/$f.txt"; done
  local flags; flags=$(sed 's/--prefix=[^ ]* //' "$WORK/ffmpeg-build/flags")
  sed -e "s|@VERSION@|$v|; s|@FFMPEG_VERSION@|$FFMPEG_VERSION|g; s|@FFMPEG_SHA256@|$FFMPEG_SHA256|; s|@EMSDK_VERSION@|$EMSDK_VERSION|; s|@FFMPEG_FLAGS@|$flags|" "$ROOT/web/licenses.html" > "$s/licenses.html"
  chmod -R u+rwX,go+rX "$s"
  du -sh "$s"
}

case ${1:-all} in
  fetch) fetch ;;
  ffmpeg) fetch; environment; ffmpeg ;;
  code) environment; code "${@:2}" ;;
  site) environment; site ;;
  all) fetch; environment; ffmpeg; code; site ;;
  *) echo "build.sh [fetch|ffmpeg|code|site|all]" >&2; exit 2 ;;
esac
