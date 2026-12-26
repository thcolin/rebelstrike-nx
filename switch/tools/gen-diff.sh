#!/bin/bash
# Two generations of the recompiled game against each other, natively on an Apple Silicon Mac (gen_diff_test.cpp has
# the method). Compiles each generation once (objects in <gen>.mac/, reused while the .cpp is older), links two
# libraries and runs every function in both.
#   switch/tools/gen-diff.sh <disc image> <gen A> <gen B> [runs per function, default 3] [first function, hex] [count] [seed]
# The runtime headers of a generation: GEN_A_RT / GEN_B_RT (default src/runtime), for a change in ctx.h.
# A mismatch names the function and what differs; the exit code is 1.
set -e
cd "$(dirname "$0")/../.."
DISC="$1"; A="$2"; B="$3"; shift 3
CXX="xcrun clang++ -std=gnu++20 -Wno-everything -D__SWITCH__ -fwrapv -fno-math-errno -ffp-contract=off -fno-strict-aliasing -fno-stack-protector -ftrivial-auto-var-init=zero"
lib() {  # <gen> <runtime headers>
  mkdir -p "$1.mac"
  for f in "$1"/code_*.cpp "$1"/table.cpp "$1"/extra.cpp; do
    o="$1.mac/$(basename "$f" .cpp).o"
    if [ "$f" -nt "$o" ] || [ "$2/ctx.h" -nt "$o" ]; then echo "$f"; fi
  # -O1; -O0 for a file with a function of more than 50,000 lines (data taken for code): minutes otherwise
  done | CXX="$CXX" RT="$2" GEN="$1" xargs -P "${GEN_DIFF_JOBS:-10}" -n 1 sh -c 'O=-O1
    awk "/^void f_/{s=NR} /^}/{if(NR-s>50000)exit 1}" "$1" || O=-O0
    exec $CXX $O -I"$RT" -I"$GEN" -c "$1" -o "$GEN.mac/$(basename "$1" .cpp).o"' sh
  $CXX -O1 -DGEN_DIFF_LIB -I"$2" -I"$1" -dynamiclib -o "$1.mac/gen.dylib" switch/tools/gen_diff_test.cpp "$1".mac/*.o
}
lib "$A" "${GEN_A_RT:-src/runtime}"
lib "$B" "${GEN_B_RT:-src/runtime}"
$CXX -O2 -Isrc/runtime -Isrc/common -I/opt/homebrew/include -L/opt/homebrew/lib -o "$B.mac/gen_diff_test" \
  switch/tools/gen_diff_test.cpp src/recompiler/analysis.cpp src/recompiler/ppc.cpp src/common/disc_image.cpp -lzstd -lz
"$B.mac/gen_diff_test" "$DISC" "config/$(cat "$B/GAME" 2>/dev/null || echo GLRE64)" "$A.mac/gen.dylib" "$B.mac/gen.dylib" "$@"
