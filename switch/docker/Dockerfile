# Everything the Switch build needs (README.md, "Build it"): devkitA64, libnx, deko3d and the portlibs from
# devkitPro's image, plus a current Clang for the recompiled game (GCC rejects its code, see src/runtime/ctx.h).
FROM devkitpro/devkita64:latest
RUN apt-get update && apt-get install -y --no-install-recommends \
      wget gnupg ca-certificates python3 python-is-python3 ninja-build git patch xxd zstd \
      build-essential zlib1g-dev libzstd-dev \
 && wget -qO- https://apt.llvm.org/llvm-snapshot.gpg.key | gpg --dearmor > /usr/share/keyrings/llvm.gpg \
 && echo "deb [signed-by=/usr/share/keyrings/llvm.gpg] http://apt.llvm.org/bookworm/ llvm-toolchain-bookworm-21 main" > /etc/apt/sources.list.d/llvm.list \
 && apt-get update && apt-get install -y --no-install-recommends clang-21 lld-21 llvm-21 \
 && ln -sf /usr/bin/clang++-21 /usr/local/bin/clang++ && ln -sf /usr/bin/clang-21 /usr/local/bin/clang \
 && rm -rf /var/lib/apt/lists/*
# RogueLeaderNX's scripts are written for Windows (devkitPro's msys2 under Git Bash). These stand-ins let them run
# unchanged: /c/devkitPro is the root they expect, env.exe and the other .exe are the Linux tools, cygpath gives its
# path back as it is, and "py -3" is python3.
RUN mkdir -p /c/devkitPro/msys2/usr/bin /c/devkitPro/devkitA64/bin "/c/Program Files/LLVM/bin" \
 && ln -s /usr/bin/env /c/devkitPro/msys2/usr/bin/env.exe \
 && ln -s /opt/devkitpro/devkitA64/bin/aarch64-none-elf-nm /c/devkitPro/devkitA64/bin/aarch64-none-elf-nm.exe \
 && ln -s /opt/devkitpro/libnx /c/devkitPro/libnx \
 && ln -s /usr/bin/gcc /usr/bin/gcc.exe && ln -s /usr/bin/g++ /usr/bin/g++.exe && ln -s /usr/bin/ar /usr/bin/ar.exe \
 && ln -s /usr/bin/clang++-21 "/c/Program Files/LLVM/bin/clang++.exe" \
 && printf '#!/bin/sh\n[ "$1" = "-3" ] && shift\nexec python3 "$@"\n' > /usr/local/bin/py \
 && printf '#!/bin/sh\nwhile [ "${1#-}" != "$1" ]; do shift; done\necho "$1"\n' > /usr/local/bin/cygpath \
 && chmod +x /usr/local/bin/py /usr/local/bin/cygpath
ENV RL_NX_DEVKITPRO=/c/devkitPro RL_NX_CLANGXX=/usr/bin/clang++-21 RL_NX_SYSROOT=/opt/devkitpro/devkitA64/aarch64-none-elf/include
