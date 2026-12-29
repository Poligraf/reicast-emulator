#!/bin/sh
# Reicast (Dreamcast) launcher for Pandory DX. Lives in <card>/roms_pandory/scripts/; the emulator is in <card>/pandory/reicast/.
BIN_NAME="Reicast"
GAME_DIR=""
for DIR in \
    "/media/usb0/pandory/reicast" \
    "/media/sdcard/pandory/reicast" \
    "/mnt/sdcard/pandory/reicast" \
    "/media/mmcblk1p1/pandory/reicast"
do
    if [ -x "${DIR}/${BIN_NAME}" ]; then GAME_DIR="$DIR"; break; fi
done
if [ -z "$GAME_DIR" ]; then echo "ERROR: Could not find ${BIN_NAME}" >&2; exit 1; fi
cd "$GAME_DIR" || exit 1
for GOV in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do
    echo performance > "$GOV" 2>/dev/null
done
# The log (reicast.log, rewritten at every start). Make an empty file "nolog" in the game folder to stop it.
LOG="${GAME_DIR}/reicast.log"
if [ -e "${GAME_DIR}/nolog" ]; then LOG=/dev/null; fi
echo "governor: $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null) $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq 2>/dev/null)" > "$LOG"
echo "cores: $(cat /sys/devices/system/cpu/online 2>/dev/null), $(grep -E 'MemAvailable|MemFree' /proc/meminfo 2>/dev/null | head -1)" >> "$LOG"
echo "volume: mixer at $(amixer cget name='Master Playback Volume' 2>/dev/null | sed -n 's/.*: values=//p')" >> "$LOG"
# A folder with your games elsewhere on the card: PANDORY_GAMES=/media/usb0/roms/dreamcast (and the like) in front of ./"$BIN_NAME".
# Exit code 3: BACK TO THE GAME LIST was chosen.
EXIT_CODE=3
while [ "$EXIT_CODE" -eq 3 ]; do
    HOME="$GAME_DIR" \
    REICAST_DATA="$GAME_DIR" \
    PANDORY_PROFILE=1 \
        ./"$BIN_NAME" "$@" >> "$LOG" 2>&1
    EXIT_CODE=$?
    echo "${BIN_NAME} exit code: $EXIT_CODE (3: back to the list; 128 + n: killed by signal n)" >> "$LOG"
    set --
done
unset BIN_NAME GAME_DIR DIR GOV LOG
exit "$EXIT_CODE"
