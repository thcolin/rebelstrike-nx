#!/bin/bash
# Red Three: builds and runs switch/tools/hot_test.cpp on an arm64 Mac.
#   switch/tools/hot_test.sh <gen dir> <main.dol> [check | time] [routine]
# <gen dir>: build-switch/gen of a tree where switch/tools/gen-game.sh ran. A gen made before the hooks of hle_hot.cpp
# works too: its plain f_<address> then stands for f_<address>_orig. <main.dol>: from the disc (tools/rvz.py extract).
set -e
cd "$(dirname "$0")/../.."
GEN="${1:?usage: switch/tools/hot_test.sh <gen dir> <main.dol> [check | time] [routine]}"
export HOT_TEST_DOL="${2:?main.dol}"
OUT="${TMPDIR:-/tmp}/hot_test"
mkdir -p "$OUT"
HOOKS=$(awk '$1 == "abi" && $2 !~ /[^0-9A-Fa-f]/ { print toupper($2) }' config/GLRE64/hooks.txt)
FLAGS=(-std=c++20 -O3 -D__SWITCH__ -fno-strict-aliasing -fwrapv -fno-math-errno -fno-stack-protector -w
       -Iswitch/include -Isrc/runtime -Isrc/common "-I$GEN" -include "$OUT/hooks.h")
# hooks.h: what the funcs.h of an older gen lacks. hle_hot.cpp (HOT) gets counted_<address> for the recompiled bodies, so
# that the test knows when a native left the work to them.
{
  echo "#pragma once"
  echo "#include <cstdint>"
  echo "namespace rt { struct Ctx; }"
  echo "#define HOT_LIST(X) $(printf 'X(%s) ' $HOOKS)"
  for a in $HOOKS; do
    grep -q "f_${a}_orig" "$GEN/funcs.h" || printf '#define R2_HOOK_%s 1\n#ifndef HOT\n#define f_%s_orig f_%s\n#endif\n' "$a" "$a" "$a"
    printf 'namespace rt { void hle_%s(Ctx&); void counted_%s(Ctx&); }\n#ifdef HOT\n#define f_%s_orig counted_%s\n#endif\n' "$a" "$a" "$a" "$a"
  done
} > "$OUT/hooks.new"
cmp -s "$OUT/hooks.new" "$OUT/hooks.h" || cp "$OUT/hooks.new" "$OUT/hooks.h"
FILES=()
for a in $HOOKS 8001F104; do  # and what the recompiled bodies call
  FILES+=("$(grep -lE "^void f_$a(_orig)?\\(Ctx& (__restrict )?c\\) \\{$" "$GEN"/code_*.cpp)")
done
OBJS=()
cc() {  # <source> <object> [flags]
  if [ ! "$2" -nt "$1" ] || [ ! "$2" -nt "$OUT/hooks.h" ]; then clang++ "${FLAGS[@]}" "${@:3}" -c "$1" -o "$2"; fi
  OBJS+=("$2")
}
for f in $(printf '%s\n' "${FILES[@]}" | sort -u); do cc "$f" "$OUT/$(basename "$f").o"; done
cc src/runtime/cpu.cpp "$OUT/cpu.o"
cc src/runtime/memory_switch.cpp "$OUT/memory.o"
cc src/runtime/hw/gx_fifo.cpp "$OUT/fifo.o"
cc src/runtime/hle_hot.cpp "$OUT/hot.o" -DHOT
cc switch/tools/hot_test.cpp "$OUT/test.o"
clang++ -Wl,-dead_strip -Wl,-undefined,dynamic_lookup "${OBJS[@]}" -o "$OUT/hot_test"
"$OUT/hot_test" "${@:3}"
