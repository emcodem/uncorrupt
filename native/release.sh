#!/usr/bin/env bash
# Collects what goes on the release page, in build_release: native/release.sh, in Git Bash on Windows. Publishes nothing.
# Build everything first: gui\build.cmd, native/build.sh (WSL) and web/build/build.sh (WSL). The source is that of the last
# commit, so everything has to be committed before the builds; DRAFT=1 goes on without, for a trial. PACKAGED=1: build_gui/package
# is there already, for .github/workflows/build.yml, which does this on Linux.
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd); cd "$ROOT"
source native/components.sh
v=$(sed -n 's/^set(VERSION \(.*\))$/\1/p' gui/CMakeLists.txt); out=build_release
[ -n "$v" ] || { echo "no version in gui/CMakeLists.txt" >&2; exit 1; }
[ -n "${DRAFT:-}" ] || [ -z "$(git status --porcelain)" ] || { echo "there are changes that are not committed" >&2; exit 1; }
[ -n "${DRAFT:-}" ] || grep -q "$(git describe --always))" build_gui/gui/page/worker.js || { echo "build_gui is not from the last commit" >&2; exit 1; }
[ -n "${DRAFT:-}" ] || grep -q "$(git describe --always))" build_web/site/worker.js || { echo "build_web is not from the last commit" >&2; exit 1; }
rm -rf "$out"; mkdir -p "$out"
[ -n "${PACKAGED:-}" ] || powershell -NoProfile -ExecutionPolicy Bypass -File gui/package.ps1 >/dev/null
w=uncorrupt-$v-windows; l=uncorrupt-$v-linux-x86_64
cp -r build_gui/package "$out/$w"
mkdir -p "$out/$l/licenses"
cp build_native/cli-linux/core/cli/uncorrupt "$out/$l/"
cp LICENSE "$out/$l/licenses/GPL-2.0.txt"; cp build_native/ffmpeg-linux/LICENSE.md "$out/$l/licenses/ffmpeg-LICENSE.md"
sed -e 's/for Windows/for Linux/; s/native\/ffmpeg.cmd from the source of uncorrupt and Visual C++/native\/ffmpeg.sh from the source of uncorrupt/' \
  -e "s|@FFMPEG_VERSION@|$FFMPEG_VERSION|g; s|@FFMPEG_SHA256@|$FFMPEG_SHA256|; s|@FFMPEG_FLAGS@|$(sed -n 's/^configuration //p' build_native/ffmpeg-linux/build.txt)|" gui/FFMPEG.txt > "$out/$l/licenses/FFMPEG.txt"
(cd "$out" && if [ -n "${SYSTEMROOT:-}" ]; then "$SYSTEMROOT/System32/tar.exe" -a -cf "$w.zip" "$w"; else zip -qr "$w.zip" "$w"; fi)
(cd "$out" && tar --owner=0 --group=0 --mode=755 -cf "$l.tar" "$l/uncorrupt" && tar --owner=0 --group=0 --mode=u=rwX,go=rX -rf "$l.tar" "$l/licenses" && gzip -9 "$l.tar")      # Windows knows no such modes
git archive --prefix="uncorrupt-$v/" -o "$out/uncorrupt-$v-source.tar.gz" HEAD
cp "$(ffmpeg_archive)" "$out/"
rm -rf "${out:?}/$w" "${out:?}/$l"
(cd "$out" && sha256sum -- * > SHA256SUMS.txt && cat SHA256SUMS.txt && ls -l)
