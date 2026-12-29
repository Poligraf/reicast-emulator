#!/bin/sh
# Makes dist/reicast.zip for the card from the ARM build (build.sh arm). No games, no BIOS files.
#   sh core/pandory/package.sh [--sdk /opt/pandorydx] [--build DIR] [--out DIR]
set -e
TREE=$(cd "$(dirname "$0")/../.." && pwd -P)
SDK=/opt/pandorydx; BUILD=$TREE/../build/arm; OUT=$TREE/../dist
while [ $# -gt 0 ]; do case "$1" in --sdk) SDK=$2;; --build) BUILD=$2;; --out) OUT=$2;; *) echo "? $1" >&2; exit 2;; esac; shift 2; done
mkdir -p "$OUT"; OUT=$(cd "$OUT" && pwd -P)
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT; trap 'exit 1' INT TERM HUP
G=$W/reicast/pandory/reicast; mkdir -p "$G" "$W/reicast/roms_pandory/scripts"
cp "$BUILD/reicast.elf" "$G/Reicast"
"$SDK/existing_toolchain_gcc_6.3.1_linaro/bin/arm-linux-gnueabihf-strip" "$G/Reicast"
cp -r "$TREE/core/pandory/dist/README.txt" "$TREE/core/pandory/dist/licenses" "$TREE/core/pandory/dist/data" "$TREE/core/pandory/dist/games" "$G/"
cp "$TREE/LICENSE" "$G/LICENSE.txt"
cp "$TREE/core/pandory/dist/reicast.sh" "$W/reicast/roms_pandory/scripts/"
find "$W/reicast" -type d -exec chmod 755 {} +; find "$W/reicast" -type f -exec chmod 644 {} +
chmod 755 "$G/Reicast" "$W/reicast/roms_pandory/scripts/reicast.sh"
rm -f "$OUT/reicast.zip"; (cd "$W" && zip -q -r -X "$OUT/reicast.zip" reicast)
ls -l "$OUT/reicast.zip"
