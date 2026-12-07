#!/usr/bin/env bash
# Build a pinned LGPL FFmpeg release for the browser's original movie path.
set -euo pipefail
prefix="${1:?Usage: build-ffmpeg.sh /absolute/install/prefix}"
case "$prefix" in /*) ;; *) echo "Use an absolute prefix" >&2; exit 2;; esac
version=7.1.6
sha=d1406dea139dba8b99409d78222272fe25fe30cc5dad7e11c70874f45e4ed17f
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cd "$work"
curl --fail --location --retry 3 "https://ffmpeg.org/releases/ffmpeg-$version.tar.xz" -o source.tar.xz
printf '%s  source.tar.xz\n' "$sha" | sha256sum -c -
tar xf source.tar.xz
cd "ffmpeg-$version"
emconfigure ./configure --prefix="$prefix" --cc=emcc --cxx=em++ --ar=emar --ranlib=emranlib \
    --arch=wasm32 --target-os=none --enable-cross-compile --disable-asm --disable-inline-asm \
    --disable-programs --disable-doc --disable-network --disable-autodetect --disable-hwaccels \
    --disable-encoders --disable-muxers --disable-avdevice --disable-avfilter --disable-swresample \
    --disable-postproc --disable-debug --disable-stripping --disable-pthreads --disable-protocols \
    --enable-static --disable-shared --extra-cflags="-pthread -O2" --extra-ldflags="-pthread" \
    --disable-decoders --enable-decoder=mpeg1video,mpeg2video,mpeg4,msmpeg4v1,msmpeg4v2,msmpeg4v3,h263,h264,hevc,vp8,vp9,theora,mjpeg,wmv1,wmv2,wmv3,vc1,rawvideo,indeo3,indeo4,indeo5,cinepak,huffyuv,ffv1,flv,svq1,svq3,qtrle,msvideo1,prores \
    --disable-demuxers --enable-demuxer=avi,asf,mov,mpegps,mpegts,mpegvideo,matroska,ogg,flv,h264,hevc,m4v,ivf,image2
emmake make -j4
emmake make install
