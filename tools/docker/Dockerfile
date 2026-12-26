# What the Linux x86-64 build (tools/build_linux.sh) and its headless runs need. Ubuntu 24.04: the
# prebuilt Dawn that Aurora downloads asks for glibc 2.39. Mesa's Vulkan drives an Intel or AMD GPU
# through /dev/dri, or the processor (lavapipe) without one.
#   docker build -t rebelstrike-linux tools/docker
FROM ubuntu:24.04
RUN apt-get update \
 && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      ca-certificates curl git patch ccache gdb build-essential clang lld llvm cmake ninja-build pkg-config \
      python3 python3-pil python3-numpy \
      libx11-dev libx11-xcb-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev \
      libxfixes-dev libxtst-dev libxinerama-dev libxkbcommon-dev libwayland-dev wayland-protocols \
      libdecor-0-dev libegl-dev libgl-dev libgles-dev libvulkan-dev libdrm-dev libgbm-dev \
      libasound2-dev libpulse-dev libpipewire-0.3-dev libudev-dev libdbus-1-dev libibus-1.0-dev \
      libfreetype-dev libpng-dev zlib1g-dev libzstd-dev \
      mesa-vulkan-drivers vulkan-tools fonts-dejavu-core zstd \
 && rm -rf /var/lib/apt/lists/*
