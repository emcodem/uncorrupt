#!/usr/bin/env bash
# Builds the FFmpeg for the command line and the window program: static libraries with the parts in components.sh,
# in build_native/ffmpeg-windows or build_native/ffmpeg-linux. That folder is what UNCORRUPT_FFMPEG_DIR wants.
# Linux: needs bash, curl, gpg, xz, make, nasm and a C compiler.
# Windows: start native\ffmpeg.cmd. Needs Git for Windows, Visual Studio's C++ compiler and nasm; make is fetched into third_party/.
# NASM: folder of nasm if it is not in PATH. JOBS: parallel compile jobs (default 8).
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
source "$ROOT/native/components.sh"
SRC=$ROOT/third_party/ffmpeg-src/ffmpeg-$FFMPEG_VERSION
JOBS=${JOBS:-8}
MAKE_VERSION=4.4.1-3                 # of MSYS2, whose programs Git for Windows consists of
MAKE_SHA256=af0bdba17f06fe037f0194069adaa31a8fe45f1a11381501896aea1fae37bd5d

case $(uname -s) in
  Linux) system=linux; own=(--enable-pthreads --enable-pic) ;;
  MINGW*|MSYS*) system=windows; own=(--toolchain=msvc --enable-w32threads) ;;      # its default runtime is /MT, like ours
  *) echo "only Linux and Windows" >&2; exit 1 ;;
esac
out=$ROOT/build_native/ffmpeg-$system
flags=(--prefix=/ffmpeg "${own[@]}" "${FFMPEG_FLAGS[@]}")      # ends up in the programs, so no folder of this machine
about=$(printf 'version %s\nsha256 %s\nconfiguration %s' "$FFMPEG_VERSION" "$FFMPEG_SHA256" "${flags[*]}")      # read by gui/CMakeLists.txt
[ "$(cat "$out/build.txt" 2>/dev/null)" != "$about" ] || { echo "$out is up to date"; exit 0; }
if [ $system = windows ]; then
  command -v cl >/dev/null || { echo "cl is missing: start native\\ffmpeg.cmd" >&2; exit 1; }
  PATH=$(dirname "$(command -v cl)"):$PATH      # Git's own link.exe is another program
  if ! make -v 2>/dev/null | grep -q msys; then      # others do not know paths like /c/dev
    make=$ROOT/third_party/make-$MAKE_VERSION
    if [ ! -f "$make/usr/bin/make.exe" ]; then
      mkdir -p "$make"
      curl -fsSL -o "$make/make.tar.zst" "https://repo.msys2.org/msys/x86_64/make-$MAKE_VERSION-x86_64.pkg.tar.zst"
      echo "$MAKE_SHA256 *$make/make.tar.zst" | sha256sum -c -
      (cd "$make" && "$SYSTEMROOT/System32/tar.exe" xf make.tar.zst)
    fi
    PATH=$make/usr/bin:$PATH
  fi
fi
[ -z "${NASM:-}" ] || PATH=$PATH:$([ $system = linux ] && echo "$NASM" || cygpath -u "$NASM")
for t in curl gpg xz make nasm; do command -v $t >/dev/null || { echo "$t is missing" >&2; exit 1; }; done

work=$ROOT/build_native/work-$system
if [ "$(stat -f -c %T "$ROOT")" = v9fs ]; then      # a Windows drive in WSL: too slow for so many files
  work=/var/tmp/uncorrupt_native                     # can be deleted at any time
  SRC=$work/ffmpeg-$FFMPEG_VERSION
fi
fetch_ffmpeg "$SRC"
b=$work/build
mkdir -p "$b"; cd "$b"
if [ "$(cat flags 2>/dev/null)" != "$FFMPEG_VERSION ${flags[*]}" ]; then
  rm -rf "$b"/* "$out"
  "$(realpath --relative-to="$b" "$SRC")/configure" "${flags[@]}"
  echo "$FFMPEG_VERSION ${flags[*]}" > flags
fi
make -j"$JOBS" >make.log 2>&1 || { tail -30 make.log >&2; exit 1; }
rm -rf "$work/install"
make install DESTDIR="$work/install" >>make.log 2>&1 || { tail -30 make.log >&2; exit 1; }
rm -rf "$out"; mkdir -p "$out"
cp -r "$work/install/ffmpeg/"{include,lib} "$out/"
cp "$SRC/COPYING.GPLv2" "$SRC/LICENSE.md" "$out/"
echo "$about" > "$out/build.txt"
du -sh "$out"
