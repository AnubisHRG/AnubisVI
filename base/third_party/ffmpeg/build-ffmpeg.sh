#!/usr/bin/env bash
# Builds the minimal FFmpeg the TV movie player links: H.264 picture and AAC/ALAC/FLAC/MP3/
# AC-3/E-AC-3/Vorbis/Opus/PCM sound decoding, MP4/MKV/MPEG-TS/WAV/FLAC/MP3/Ogg demuxing,
# scaling and resampling. LGPL-2.1-or-later, no GPL, no nonfree, no network.
#
# One command, from the AnubisVI folder in WSL (Ubuntu-24.04, ps-payload-dev/sdk):
#
#     bash base/third_party/ffmpeg/build-ffmpeg.sh
#
# It downloads the pinned release, checks its sha256, cross-builds with the SDK's
# prospero-clang, and leaves static libraries in base/third_party/ffmpeg-prebuilt/ps5/.
# The loader Makefile finds them there and links them; without them the payload still
# builds and a movie answers Unsupported, e=1. Rebuild the payload afterwards as usual.
set -eu

FFMPEG_VERSION=7.1
FFMPEG_TARBALL="ffmpeg-${FFMPEG_VERSION}.tar.xz"
FFMPEG_URL="https://ffmpeg.org/releases/${FFMPEG_TARBALL}"
FFMPEG_SHA256=40973d44970dbc83ef302b0609f2e74982be2d85916dd2ee7472d30678a7abe6

ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
OUT="${ROOT}/base/third_party/ffmpeg-prebuilt/ps5"
SDK="${PS5_PAYLOAD_SDK:-/opt/ps-payload-sdk/ps5}"
if [ ! -d "${SDK}" ] && [ -d /opt/ps5-payload-sdk ]; then
    SDK=/opt/ps5-payload-sdk
fi

# The SDK's compiler, wherever this checkout keeps it.
CC=""
for candidate in "${SDK}/bin/prospero-clang" "${SDK}/toolchain/bin/prospero-clang" \
                 "$(command -v prospero-clang || true)"; do
    if [ -n "${candidate}" ] && [ -x "${candidate}" ]; then
        CC="${candidate}"
        break
    fi
done
if [ -z "${CC}" ]; then
    echo "error: prospero-clang not found under PS5_PAYLOAD_SDK=${SDK}" >&2
    echo "Set PS5_PAYLOAD_SDK to the ps-payload-dev/sdk folder and run again." >&2
    exit 1
fi
SDK_BIN="$(dirname "${CC}")"
AR="${SDK_BIN}/prospero-ar"
[ -x "${AR}" ] || AR="$(command -v llvm-ar || command -v ar)"
RANLIB="${SDK_BIN}/prospero-ranlib"
[ -x "${RANLIB}" ] || RANLIB="$(command -v llvm-ranlib || command -v ranlib)"
NM="${SDK_BIN}/prospero-nm"
[ -x "${NM}" ] || NM="$(command -v llvm-nm || command -v nm)"
STRIP="${SDK_BIN}/prospero-strip"
[ -x "${STRIP}" ] || STRIP="$(command -v llvm-strip || command -v strip || echo true)"

# x86 assembly is most of the decoding speed. Without nasm the build still works, slower.
X86ASM=""
if command -v nasm >/dev/null 2>&1; then
    echo "nasm: $(nasm -v | head -n 1)"
else
    echo "warning: nasm not found; building without x86 assembly (slower decoding)." >&2
    echo "         Install it and run this again for full speed: sudo apt install nasm" >&2
    X86ASM="--disable-x86asm"
fi

WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}"

echo "downloading ${FFMPEG_URL}"
if command -v curl >/dev/null 2>&1; then
    curl -fL -o "${FFMPEG_TARBALL}" "${FFMPEG_URL}"
else
    wget -O "${FFMPEG_TARBALL}" "${FFMPEG_URL}"
fi
echo "${FFMPEG_SHA256}  ${FFMPEG_TARBALL}" | sha256sum -c -
tar -xf "${FFMPEG_TARBALL}"
mkdir build
cd build

# Minimal on purpose: H.264 picture; the sound decoders movies and music files actually
# carry (AAC, FLAC, MP3, AC-3/E-AC-3, Vorbis, Opus and the PCM family WAV is made of);
# the demuxers for MP4/M4A, MKV, MPEG-TS channels, WAV, FLAC, MP3 and Ogg; the file
# protocol; and the libraries they live in. Everything else is off, so nothing GPL or
# nonfree can slip in. No HEVC/AV1/VP9 picture: that is a size and CPU decision, not
# a configure line (see README.md beside this script).
"../ffmpeg-${FFMPEG_VERSION}/configure" \
    --prefix="${OUT}" \
    --enable-cross-compile \
    --target-os=none \
    --arch=x86_64 \
    --cc="${CC}" \
    --ar="${AR}" \
    --ranlib="${RANLIB}" \
    --nm="${NM}" \
    --strip="${STRIP}" \
    --extra-cflags="-O2 -fPIC -march=znver2" \
    --enable-static \
    --disable-shared \
    --enable-pic \
    --disable-gpl \
    --disable-nonfree \
    --disable-programs \
    --disable-doc \
    --disable-network \
    --disable-avdevice \
    --disable-avfilter \
    --disable-postproc \
    --disable-autodetect \
    --disable-iconv \
    --disable-zlib \
    --disable-bzlib \
    --disable-lzma \
    --disable-everything \
    --enable-avcodec \
    --enable-avformat \
    --enable-avutil \
    --enable-swscale \
    --enable-swresample \
    --enable-decoder=h264,aac,alac,flac,mp3,ac3,eac3,vorbis,opus,pcm_s16le,pcm_s16be,pcm_s24le,pcm_s24be,pcm_s32le,pcm_s32be,pcm_f32le,pcm_f32be,pcm_f64le,pcm_f64be,pcm_u8,pcm_s8,pcm_alaw,pcm_mulaw \
    --enable-parser=h264,aac,flac,mpegaudio,ac3,vorbis,opus \
    --enable-demuxer=mov,matroska,mpegts,wav,flac,mp3,ogg \
    --enable-protocol=file \
    --disable-debug \
    ${X86ASM}

make -j"$(nproc)"
make install
cp "../ffmpeg-${FFMPEG_VERSION}/COPYING.LGPLv2.1" "${OUT}/COPYING.LGPLv2.1" 2>/dev/null || true

echo
echo "FFmpeg ${FFMPEG_VERSION} built into ${OUT}"
ls -la "${OUT}/lib"
echo "Now rebuild the payload as usual; the loader Makefile links these libraries."
