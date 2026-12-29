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
echo "governor: $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null), cpu $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq 2>/dev/null) of $(cat /sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq 2>/dev/null) kHz, cores $(cat /sys/devices/system/cpu/online 2>/dev/null)" > "$LOG"
echo "stack limit: $(ulimit -s), $(grep -E 'MemAvailable|MemFree' /proc/meminfo 2>/dev/null | head -1)" >> "$LOG"
echo "bios: $(ls -l data/*.bin 2>/dev/null | awk '{print $5, $NF}' | tr '\n' ' ')" >> "$LOG"   # nothing: no BIOS files
# Sound: the stock sound setup first, then the stock card. SDL's "default" can be busy and the game would be mute.
[ -x /usr/bin/av_config_hp.sh ] && /usr/bin/av_config_hp.sh --set-playback internal >/dev/null 2>&1
amixer cset name='Playback Path' 'HP' >/dev/null 2>&1
AUDIODEV=internal; export AUDIODEV
HOLD=""; for P in $(fuser /dev/snd/pcmC*p 2>/dev/null); do case "$P" in *[!0-9]*) continue;; esac; HOLD="$HOLD $P($(cat /proc/$P/comm 2>/dev/null))"; done
echo "audio: /tmp/alsa_device.cfg = $(cat /tmp/alsa_device.cfg 2>/dev/null), AUDIODEV=$AUDIODEV, card held by:${HOLD:- nobody}, mixer $(amixer cget name='Master Playback Volume' 2>/dev/null | sed -n 's/.*: values=//p')" >> "$LOG"
# The graphics chip at full speed (480 MHz; the system keeps it at 200), and as it was when the emulator ends, also when it is
# stopped (the trap: this script goes on after it).
trap : TERM INT HUP
CLOCKS=""
for D in /sys/class/devfreq/*; do
    [ -e "$D/governor" ] || continue
    WAS="$(cat "$D/governor" 2>/dev/null)"
    CLOCKS="$CLOCKS $D=$WAS"
    echo performance > "$D/governor" 2>/dev/null
    echo "clock: ${D##*/}: $WAS -> $(cat "$D/governor" 2>/dev/null) $(cat "$D/cur_freq" 2>/dev/null) Hz" >> "$LOG"
done
# A folder with your games elsewhere on the card: PANDORY_GAMES=/media/usb0/roms/dreamcast (and the like) in front of ./"$BIN_NAME".
# Exit code 3: BACK TO THE GAME LIST was chosen.
# The log goes through a pipe: the card is slow to write, and the game must not wait for it.
RC="/tmp/reicast.rc.$$"
EXIT_CODE=3
while [ "$EXIT_CODE" -eq 3 ]; do
    rm -f "$RC"
    {
        trap : TERM INT HUP
        HOME="$GAME_DIR" \
        REICAST_DATA="$GAME_DIR" \
        PANDORY_PROFILE="${PANDORY_PROFILE:-1}" \
            ./"$BIN_NAME" "$@" 2>&1
        echo $? > "$RC"
    } | { trap '' TERM INT HUP; cat >> "$LOG"; }   # it outlives the game, or the game's last lines would find nobody
    EXIT_CODE="$(cat "$RC" 2>/dev/null)"; EXIT_CODE="${EXIT_CODE:-1}"
    echo "${BIN_NAME} exit code: $EXIT_CODE (3: back to the list; 128 + n: killed by signal n)" >> "$LOG"
    set --
done
rm -f "$RC"
for D in $CLOCKS; do echo "${D##*=}" > "${D%=*}/governor" 2>/dev/null; done
[ "$EXIT_CODE" = 137 ] && dmesg 2>/dev/null | grep -iE "out of memory|killed process" | tail -3 >> "$LOG"
unset BIN_NAME GAME_DIR DIR GOV LOG HOLD P D WAS CLOCKS RC
exit "$EXIT_CODE"
