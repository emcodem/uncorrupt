# The FFmpeg in uncorrupt: its version and the parts the recovery uses. Read by native/ffmpeg.sh and web/build/build.sh.
# Change it only here. The comment in core/media/CMakeLists.txt says what the parts are for.
FFMPEG_VERSION=9.1
FFMPEG_SHA256=1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433
FFMPEG_KEY=FCF986EA15E6E293A5644F10B4322F04D67658D8      # FFmpeg release signing key

DECODERS=h264,hevc,mpeg4,h263,prores,mjpeg,vp8,vp9,aac,alac,amrnb,amrwb,qcelp,mp3,opus,flac
DECODERS+=,pcm_s16le,pcm_s16be,pcm_s24le,pcm_s24be,pcm_s32le,pcm_s32be,pcm_f32le,pcm_f32be,pcm_u8,pcm_s8,pcm_alaw,pcm_mulaw
ENCODERS=flac,pcm_s16le
MUXERS=matroska,mp4,mov
DEMUXERS=mov,matroska                # reference files
DEMUXERS+=,mpegts,mpegps,mpegvideo,mp3,aac,ac3,flac,ogg      # streams that are only copied, so they need no decoder
PARSERS=h264,hevc,mpeg4video,h263,mpegvideo,vp8,vp9,av1,aac,ac3,mpegaudio,opus,vorbis,flac
BSFS=extract_extradata               # finds the decoder settings in such a stream

# No external libraries, no --enable-version3, no --enable-nonfree: the result is under the GPL, version 2 or later.
# Logging stays on and --enable-small off, because the judge reads the decoders' messages.
FFMPEG_FLAGS=(
  --enable-gpl --disable-everything --disable-autodetect --disable-iconv --disable-programs --disable-doc --disable-network
  --disable-avdevice --disable-avfilter --disable-swscale --disable-debug
  --enable-decoder="$DECODERS" --enable-encoder="$ENCODERS" --enable-muxer="$MUXERS" --enable-demuxer="$DEMUXERS"
  --enable-parser="$PARSERS" --enable-bsf="$BSFS" --enable-protocol=file)

ffmpeg_archive() {      # says where the source is as FFmpeg published it; downloads and checks it, once. It is offered next to our programs
  local f=$ROOT/third_party/ffmpeg-$FFMPEG_VERSION.tar.xz d
  if [ ! -f "$f" ]; then
    d=$(mktemp -d "${TMPDIR:-/tmp}/ffmpeg_dl.XXXXXX")
    curl -fsSL -o "$d/src.tar.xz" "https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VERSION.tar.xz"
    curl -fsSL -o "$d/src.asc" "https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VERSION.tar.xz.asc"
    curl -fsSL -o "$d/key.asc" "https://ffmpeg.org/ffmpeg-devel.asc"
    mkdir -m 700 "$d/gnupg"
    gpg --homedir "$d/gnupg" -q --import "$d/key.asc" >&2
    gpg --homedir "$d/gnupg" --status-fd 1 --verify "$d/src.asc" "$d/src.tar.xz" 2>/dev/null | grep -q "^\[GNUPG:\] VALIDSIG $FFMPEG_KEY" || { echo "bad signature" >&2; exit 1; }
    mkdir -p "$ROOT/third_party"
    cp "$d/src.tar.xz" "$f.part" && mv "$f.part" "$f"
    rm -rf "$d"
  fi
  echo "$FFMPEG_SHA256  $f" | sha256sum -c - >&2 || exit 1
  echo "$f"
}

fetch_ffmpeg() {      # FOLDER: unpacks the source there, once
  [ ! -f "$1/configure" ] || return 0
  local f; f=$(ffmpeg_archive)
  mkdir -p "$(dirname "$1")"
  tar xf "$f" -C "$(dirname "$1")"
}
