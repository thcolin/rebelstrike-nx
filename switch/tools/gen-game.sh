#!/bin/bash
# Recompile the game from your own disc into build-switch/gen/ (Linux, or the Docker image of
# switch/docker/). Never committed, never shared: it is your game's code.
#   switch/tools/gen-game.sh <disc image (.iso/.gcm/.rvz/.wia)> [R2_GAME, default GLRE64]
# Builds the host recompiler (build-switch/host/r2recomp), extracts the code Rebel Strike keeps in
# its resources (tools/extract_resource_code.py, gen/extra.cpp), then runs r2recomp with the same
# arguments as the desktop CMake (CMakeLists.txt, "Recompiling main.dol").
set -e
cd "$(dirname "$0")/../.."
DISC="${1:?usage: switch/tools/gen-game.sh <disc image> [GLRE64|GSWE64]}"
GAME="${2:-GLRE64}"
[ -d "config/$GAME" ] || { echo "no config/$GAME"; exit 1; }
mkdir -p build-switch/host
g++ -std=c++20 -O2 -Isrc/common \
    src/recompiler/main.cpp src/recompiler/analysis.cpp src/recompiler/emit.cpp src/recompiler/ppc.cpp \
    src/common/disc_image.cpp -lzstd -lz -o build-switch/host/r2recomp
EXTRA=()
if [ "$GAME" = GLRE64 ]; then
  python3 -I tools/extract_resource_code.py "$DISC" build-switch/rescode
  EXTRA=(--extra build-switch/rescode/rescode.bin@90000000 --extra-entries build-switch/rescode/rescode.txt)
fi
rm -rf build-switch/gen
mkdir -p build-switch/gen
build-switch/host/r2recomp "$DISC" "config/$GAME" build-switch/gen --files 96 "${EXTRA[@]}"
echo "$GAME" > build-switch/gen/GAME
