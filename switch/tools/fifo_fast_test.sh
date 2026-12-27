#!/bin/bash
# The shorter paths of Aurora's FIFO thread (R2_FIFO_FAST, lib/fifo_fast.hpp) give what the ones they replace give.
#   switch/tools/fifo_fast_test.sh <aurora> <deps>
# <aurora>: Aurora with patches/aurora applied (extern/aurora after tools/build_linux.sh). <deps>: the _deps folder of that
# build, for the headers of Dawn, SDL, fmt, Abseil, xxHash and Tracy.
set -e
A="$(cd "${1:?usage: fifo_fast_test.sh <aurora> <deps>}" && pwd)"; D="$(cd "${2:?_deps folder}" && pwd)"
cd "$(dirname "$0")/fifo_fast"
OUT="${TMPDIR:-/tmp}/fifo_fast_test"; mkdir -p "$OUT"
FLAGS=(-std=gnu++20 -O2 -w -ffunction-sections -ffp-contract=off -fno-strict-aliasing -DAURORA -DAURORA_ENABLE_GX -DTARGET_PC=1
       -DWEBGPU_DAWN -DTRACY_ON_DEMAND -DFMT_HEADER_ONLY -DXXH_INLINE_ALL "-DIMGUI_USER_CONFIG=\"aurora/imgui_config.h\""
       "-I$A/lib" "-I$A/include" "-I$D/fmt-src/include" "-I$D/sdl-build/include-revision" "-I$D/sdl-src/include"
       "-I$D/xxhash-src" "-I$D/imgui-src" "-I$D/abseil-cpp-src" "-I$D/sqlite3-src" -isystem "$D/dawn_prebuilt-src/include"
       -isystem "$D/tracy-src/public")
# what the tests do not reach (Dawn, the renderer) stays unresolved
LINK=(-no-pie -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all)
clang++ "${FLAGS[@]}" target_key.cpp "${LINK[@]}" -o "$OUT/target_key" && "$OUT/target_key"
clang++ "${FLAGS[@]}" uniform.cpp "${LINK[@]}" -o "$OUT/uniform" && "$OUT/uniform"
clang++ "${FLAGS[@]}" bind_groups.cpp "$A/lib/gfx/resource_cache.cpp" "$D"/abseil-cpp-src/absl/container/internal/raw_hash_set.cc \
  "${LINK[@]}" -o "$OUT/bind_groups" && "$OUT/bind_groups"
clang++ "${FLAGS[@]}" pipelines.cpp "$D"/abseil-cpp-src/absl/container/internal/raw_hash_set.cc "${LINK[@]}" -o "$OUT/pipelines"
R2_FIFO_FAST=0 "$OUT/pipelines" > "$OUT/old.txt"; "$OUT/pipelines" > "$OUT/new.txt"
cmp "$OUT/old.txt" "$OUT/new.txt" && echo "ok: the same pipelines: $(tail -1 "$OUT/new.txt")"
for f in "$A"/lib/gx/{regs,shader_info,attr_fmt}.cpp stream.cpp; do
  clang++ "${FLAGS[@]}" -c "$f" -o "$OUT/$(basename "$f").o"
done
clang++ "$OUT"/{regs,shader_info,attr_fmt,stream}.cpp.o "${LINK[@]}" -o "$OUT/stream"
R2_FIFO_FAST=0 "$OUT/stream" > "$OUT/old.txt"
for paths in 2 4 8 16 32 64 ""; do
  R2_FIFO_FAST=$paths "$OUT/stream" > "$OUT/new.txt"
  cmp "$OUT/old.txt" "$OUT/new.txt" && echo "ok: R2_FIFO_FAST=${paths:-all}, the same draws: $(tail -1 "$OUT/new.txt")"
done
