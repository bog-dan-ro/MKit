# Debian 13 is the current Debian stable release. Pin the codename so the
# AppImage's minimum system library versions stay consistent.

FROM debian:trixie-slim

RUN apt-get update && apt-get install -y --no-install-recommends \
        appstream build-essential ca-certificates cmake curl desktop-file-utils \
        file git ninja-build pkg-config squashfs-tools zlib1g-dev \
        libasound2-dev libdbus-1-dev libdecor-0-dev libegl-dev libgl-dev \
        libgl1-mesa-dri libpipewire-0.3-dev libpulse-dev libudev-dev \
        libvulkan-dev libwayland-dev libx11-dev libxcursor-dev libxext-dev \
        libxfixes-dev libxi-dev libxkbcommon-dev libxrandr-dev libxss-dev \
        libxtst-dev wayland-protocols \
    && rm -rf /var/lib/apt/lists/*

ARG SDL3_TAG=release-3.4.0
RUN git clone --quiet --depth 1 --branch "${SDL3_TAG}" \
        https://github.com/libsdl-org/SDL.git /tmp/sdl3 \
    && cmake -S /tmp/sdl3 -B /tmp/sdl3-build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DSDL_SHARED=ON \
        -DSDL_STATIC=OFF \
        -DSDL_TEST_LIBRARY=OFF \
    && cmake --build /tmp/sdl3-build \
    && cmake --install /tmp/sdl3-build \
    && rm -rf /tmp/sdl3 /tmp/sdl3-build \
    && ldconfig

# linuxdeploy includes its AppImage output plugin.
ARG LINUXDEPLOY_TAG=continuous
RUN case "$(dpkg --print-architecture)" in \
        amd64) arch=x86_64 ;; \
        arm64) arch=aarch64 ;; \
        *) echo "Unsupported AppImage build architecture" >&2; exit 1 ;; \
    esac \
    && curl -fL --retry 3 -o /usr/local/bin/linuxdeploy \
        "https://github.com/linuxdeploy/linuxdeploy/releases/download/${LINUXDEPLOY_TAG}/linuxdeploy-${arch}.AppImage" \
    && chmod +x /usr/local/bin/linuxdeploy

ENV APPIMAGE_EXTRACT_AND_RUN=1
