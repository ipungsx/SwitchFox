FROM debian:12
# arm64 packages provide real Firefox ESR (Gecko + SpiderMonkey + WebRender)
# and its Wayland/GTK3/EGL/GLES runtime libraries for gx on Nintendo Switch.
RUN dpkg --add-architecture arm64
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential gcc-aarch64-linux-gnu libc6-dev-arm64-cross qemu-user-static \
    flex bison bc libelf-dev python3 git make rsync cpio ca-certificates file gdb-multiarch curl:arm64 \
    libegl1:arm64 libgles2:arm64 libegl-mesa0:arm64 libgl1-mesa-dri:arm64 libegl-dev:arm64 libgles-dev:arm64 \
    libwayland-client0:arm64 libwayland-egl1:arm64 libwayland-cursor0:arm64 \
    libavcodec-dev:arm64 libavutil-dev:arm64 libswresample-dev:arm64 \
    firefox-esr:arm64 fonts-dejavu-core e2fsprogs \
    libxkbcommon-tools xkb-data \
    && rm -rf /var/lib/apt/lists/*
# Build minimal decoder-only FFmpeg 5.1.6 (exact ABI: libavcodec.so.59, libavutil.so.57,
# libswresample.so.4) so Firefox + NVDEC bridge do not map ~120 MB of unused Debian encoders/codecs.
RUN git clone --depth 1 --branch n5.1.6 https://github.com/FFmpeg/FFmpeg.git /tmp/ffmpeg && \
    cd /tmp/ffmpeg && \
    ./configure \
      --prefix=/usr/local/ffmpeg-min \
      --arch=aarch64 --target-os=linux --enable-cross-compile \
      --cross-prefix=aarch64-linux-gnu- \
      --extra-cflags="-O2" \
      --disable-everything --disable-programs --disable-doc --disable-debug \
      --disable-avdevice --disable-avformat --disable-avfilter --disable-swscale --disable-postproc \
      --disable-network --disable-autodetect --disable-zlib --enable-pthreads \
      --enable-shared --disable-static --enable-pic \
      --enable-decoder=h264,aac,aac_latm,mp3,mp3float,opus,vorbis,vp8,vp9,flac,pcm_s16le,pcm_s16be,pcm_f32le,pcm_u8 \
      --enable-parser=h264,aac,aac_latm,mpegaudio,opus,vorbis,vp8,vp9,flac \
      --enable-bsf=h264_mp4toannexb,aac_adtstoasc,vp9_superframe && \
    make -j"$(nproc)" && make install && \
    aarch64-linux-gnu-strip --strip-unneeded /usr/local/ffmpeg-min/lib/*.so.* && \
    ls -lh /usr/local/ffmpeg-min/lib/ && \
    rm -rf /tmp/ffmpeg
WORKDIR /project
