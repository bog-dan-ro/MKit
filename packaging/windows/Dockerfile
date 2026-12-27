# Cross-compilation environment for the 64-bit Windows build of MKit:
# Debian testing's MinGW-w64 and SDL3 built from source.
# packaging/windows/build.sh builds this image and the package.

ARG DEBIAN_IMAGE=debian:testing

FROM ${DEBIAN_IMAGE}
ENV LANG=C.UTF-8
RUN apt-get update \
    && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        binutils-mingw-w64-x86-64 \
        ca-certificates \
        cmake \
        g++ \
        g++-mingw-w64-x86-64-posix \
        git \
        ninja-build \
        python3 \
        zip \
    && rm -rf /var/lib/apt/lists/*

COPY mingw-w64-x86_64.cmake /opt/mingw64/mingw-w64-x86_64.cmake

ARG SDL3_TAG=release-3.4.0
ARG BUILD_JOBS=
RUN git clone --quiet --depth 1 --branch "${SDL3_TAG}" \
        https://github.com/libsdl-org/SDL.git /tmp/sdl3 \
    && cmake -S /tmp/sdl3 -B /tmp/sdl3-build -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE=/opt/mingw64/mingw-w64-x86_64.cmake \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX=/opt/mingw64 \
        -DSDL_SHARED=ON \
        -DSDL_STATIC=OFF \
        -DSDL_TEST_LIBRARY=OFF \
    && cmake --build /tmp/sdl3-build --parallel "${BUILD_JOBS:-$(nproc)}" \
    && cmake --install /tmp/sdl3-build \
    && rm -rf /tmp/sdl3 /tmp/sdl3-build
