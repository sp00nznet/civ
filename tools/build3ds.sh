#!/bin/bash
# The 3DS build (after tools/lift.py): civ.3dsx and its files, laid out for the SD card in
# 3ds-sd/ (copy what is in it to the card's root: 3ds/civ.3dsx, 3ds/civ/).
# devkitARM: $DEVKITPRO if it is set, else the devkitpro/devkitarm Docker image.
#   bash tools/build3ds.sh GAME_FOLDER          (pcrecomp: $PCRECOMP_HOME, else ../pcrecomp)
set -e
GAME=$(cd "${1:-game}" && pwd)
cd "$(dirname "$0")/.."
REPO=$PWD
PCR=$(cd "${PCRECOMP_HOME:-../pcrecomp}" && pwd)
build='cmake -S . -B build-3ds -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/3DS.cmake" -DCMAKE_BUILD_TYPE=Release -DPCRECOMP_HOME="$PCR" >/dev/null &&
  cmake --build build-3ds -j "$(nproc)"'
if [ -n "$DEVKITPRO" ]; then PCR=$PCR bash -c "$build"
else
  command -v docker >/dev/null || { echo "The 3DS build needs Docker (running) or devkitPro (DEVKITPRO set)." >&2; exit 1; }
  # MSYS_NO_PATHCONV: Git Bash would rewrite the container's paths
  hostpath() { cygpath -m "$1" 2>/dev/null || echo "$1"; }
  MSYS_NO_PATHCONV=1 docker run --rm -e PCR=/w/pcrecomp -v "$(hostpath "$REPO"):/w/repo" -v "$(hostpath "$PCR"):/w/pcrecomp:ro" \
    -w /w/repo devkitpro/devkitarm bash -c "$build"
fi
D=3ds-sd/3ds/civ
mkdir -p "$D/game" "$D/saves"
cp build-3ds/civ.3dsx 3ds-sd/3ds/
find "$GAME" -maxdepth 1 -type f \( -iname '*.pic' -o -iname '*.pal' -o -iname '*.cvl' -o -iname '*.txt' -o -iname '*.exe' \
  -o -iname '*.cv' -o -iname '*.dta' -o -iname '*.map' -o -iname '*.sve' -o -iname '*.drv' \) -exec cp {} "$D/game/" \;
echo "3DS: copy what is in 3ds-sd/ to the SD card's root, then start Civilization from the Homebrew Launcher."
