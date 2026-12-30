#!/bin/bash
# Two bugs of real games, on the PC build (build.sh pc): the translator froze a variable Soulcalibur stores and reads back in one block (letters
# were missing), and a new memory card lost its formatting at the second start ("not enough free memory").
# soulcalibur_test.sh <reicast.elf> <your Soulcalibur> <folder with dc_boot.bin and dc_flash.bin> <work folder>. About 20 seconds.
# The exact interpreter's picture of the memory card message is the reference. A build without the fixes fails.
E=$(realpath "$1"); G=$(realpath "$2"); B=$(realpath "$3"); mkdir -p "$4"; W=$(realpath "$4"); ulimit -c 0
run() { # folder, more arguments
    D=$W/$1; shift; mkdir -p "$D/data" "$D/shots"; rm -f "$D"/shots/*; cp "$B"/dc_{boot,flash}.bin "$D/data/"
    REICAST_DATA=$D PANDORY_WINDOW=1 SDL_VIDEODRIVER=offscreen SDL_AUDIODRIVER=dummy PANDORY_SHOT=$D/shots PANDORY_SHOT_AT=900 \
        timeout 60 "$E" -config "config:image=$G" -config config:aica.LimitFPS=0 "$@" > "$D/log" 2>&1 & J=$!
    while kill -0 $J 2>/dev/null; do [ -e "$D/shots/00900.ppm" ] && { sleep .5; kill $J 2>/dev/null; }; sleep .2; done; wait $J 2>/dev/null; }
rm -f "$W"/{int,rec,old}/vmu_save_*.bin
run int -config config:Dynarec.Enabled=0 & (run rec; cp "$W/rec/shots/00900.ppm" "$W/first.ppm"; run rec) &
mkdir -p "$W/old"                  # an old version's card: only the list of blocks is in the file, no header
python3 -I - "$W" <<'P'
import sys
w = sys.argv[1]; fat = bytearray(b'\xfc\xff' * 256)
for b in range(241, 256): fat[b * 2:b * 2 + 2] = (0xFFFA if b in (241, 254, 255) else b - 1).to_bytes(2, 'little')   # directory, list, header
d = bytearray(131072); d[254 * 512:255 * 512] = fat; open(w + '/old/vmu_save_A1.bin', 'wb').write(d)
P
run old & wait
python3 -I - "$W" <<'P'
import sys
w = sys.argv[1]; bad = 0
def text(f):
    d = open(f, 'rb').read().split(b'\n', 1)[1]                            # P6 640 480 255
    return {(x, y) for y in range(120, 380) for x in range(640) if min(d[(y * 640 + x) * 3:][:3]) > 150}
def check(ok, what):
    global bad; bad += not ok; print('ok  ' if ok else 'FAIL', what)
try: ref = text(w + '/int/shots/00900.ppm')
except OSError: sys.exit('FAIL no picture from the interpreter')
check(len(ref) > 1500, f'the message is there ({len(ref)} pixels)')
for f, what in (('first.ppm', 'translator, new card'), ('rec/shots/00900.ppm', 'translator, the same card again'), ('old/shots/00900.ppm', 'a card without its header')):
    try: a = text(f'{w}/{f}')
    except OSError: check(False, what + ': no picture'); continue
    s = 100 * len(a & ref) // max(1, len(a | ref)); check(s >= 98, f'{what}: {s}% the interpreter\'s text')
for n in ('rec', 'old'): check(open(f'{w}/{n}/vmu_save_A1.bin', 'rb').read()[255 * 512:][:16] == b'\x55' * 16, n + ': the card file is formatted')
print('soulcalibur_test:', 'BROKEN' if bad else 'ok'); sys.exit(bad != 0)
P
