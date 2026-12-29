#!/bin/sh
# Builds reicast for the Pandory DX (arm) or for this PC (pc: tests), outside the source tree.
#   sh core/pandory/build.sh [arm|pc] [--sdk /opt/pandorydx] [--sdl-inc DIR] [--out DIR] [--jobs N] [make arguments]
# --sdl-inc: a folder that holds SDL2/SDL.h of SDL 2.0.7 (arm only). --out: the build folder (default: <tree>/../build/<arm|pc>)
set -e
TREE=$(cd "$(dirname "$0")/../.." && pwd -P)
WHAT=arm; SDK=/opt/pandorydx; INC=""; OUT=""; JOBS=$(( ($(nproc) + 1) / 2 ))
case "$1" in arm|pc) WHAT=$1; shift;; esac
while [ $# -gt 0 ]; do case "$1" in
    --sdk) SDK=$2; shift 2;; --sdl-inc) INC=$2; shift 2;; --out) OUT=$2; shift 2;; --jobs) JOBS=$2; shift 2;; *) break;; esac; done
OUT=${OUT:-$TREE/../build/$WHAT}; INC=${INC:-$SDK/ports/.cache/inc207}
mkdir -p "$OUT"; cd "$OUT"; OUT=$(pwd -P)
rm -rf "$OUT"/obj-dreamcast-pandory*                  # the Makefile does not see changed headers: always from the start (ccache helps)
CACHE=""; command -v ccache >/dev/null && CACHE="ccache "
REL=$(realpath --relative-to="$OUT" "$TREE")          # relative: no folder of this PC in the program
if [ "$WHAT" = arm ]; then
    T="$SDK/existing_toolchain_gcc_6.3.1_linaro/bin/arm-linux-gnueabihf-"
    [ -x "${T}g++" ] || { echo "no compiler at ${T}g++ (--sdk)" >&2; exit 1; }
    [ -e "$INC/SDL2/SDL.h" ] || { echo "no SDL2/SDL.h in $INC: unpack SDL2-2.0.7.tar.gz and name its headers' folder SDL2 (--sdl-inc)" >&2; exit 1; }
    exec make -f "$REL/shell/linux/Makefile" LOCAL_PATH="$REL/shell/linux" platform=pandory CC_PREFIX="$T" CXX="$CACHE${T}g++" CC="$CACHE${T}gcc" \
        SDL_INC="$INC" DEV_LIBS="$SDK/libraries_from_pandoradx" -j"$JOBS" "$@"
fi
# today's gcc refuses the old C of the bundled zlib without these
exec make -f "$REL/shell/linux/Makefile" LOCAL_PATH="$REL/shell/linux" platform=pandorypc CXX="${CACHE}g++" \
    CC="${CACHE}gcc -std=gnu89 -Wno-implicit-function-declaration -Wno-implicit-int -Wno-int-conversion -Wno-incompatible-pointer-types" -j"$JOBS" "$@"
