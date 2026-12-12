#!/bin/sh
# Runs one test on the headset and pulls its results.
#
#   tools/device/run.sh NAME [key value ...] [--kill-after SECONDS]
#
# NAME labels the output folder. key/value pairs become intent extras for the test app, for
# example: tools/device/run.sh full mode record streams cv,mr duration 600
# --kill-after force-stops the app after that many seconds (the kill test).
# A run that is not done 120 s after its duration is stopped (LIMIT=seconds changes that).
# Exits 0 only if the app reported DONE (or was killed as asked) and the results were pulled.
# Results land in artifacts/device/<UTC>_<NAME>/ with logcat and 1 Hz device metrics.
set -e
cd "$(dirname "$0")/../.."
PKG=io.github.frostyalien.ml2rec.sample
NAME=$1
shift
EXTRAS=""
KILL_AFTER=""
DURATION=600
while [ $# -gt 0 ]; do
  if [ "$1" = "--kill-after" ]; then KILL_AFTER=$2; shift 2; continue; fi
  if [ "$1" = "duration" ]; then DURATION=$2; fi
  EXTRAS="$EXTRAS -e $1 $2"
  shift 2
done
OUT="artifacts/device/$(date -u +%Y%m%dT%H%M%SZ)_$NAME"
mkdir -p "$OUT"
ACTIVITY=$(adb shell cmd package resolve-activity --brief "$PKG" | tail -1 | tr -d '\r')
DEVICE_DIR="/sdcard/Android/data/$PKG/files/runs"
BEFORE=$(adb shell ls "$DEVICE_DIR" 2>/dev/null | tr -d '\r' | sort | tail -1)

adb shell am force-stop "$PKG"
adb logcat -c
adb shell am start -n "$ACTIVITY" $EXTRAS > /dev/null
echo "started $ACTIVITY $EXTRAS"
python3 tools/device/metrics.py "$PKG" "$OUT/metrics.csv" &
METRICS=$!
adb logcat -v threadtime > "$OUT/logcat.txt" &
LOGCAT=$!
trap 'kill $METRICS $LOGCAT 2>/dev/null || true' EXIT

START=$(date +%s)
STATUS=1
LIMIT=${LIMIT:-$((${DURATION%.*} + 120))}
RUN=""
PULLED=""
while true; do
  sleep 5
  LATEST=$(adb shell ls "$DEVICE_DIR" 2>/dev/null | tr -d '\r' | sort | tail -1)
  if [ -n "$LATEST" ] && [ "$LATEST" != "$BEFORE" ]; then RUN=$LATEST; fi
  if [ -n "$KILL_AFTER" ] && [ $(( $(date +%s) - START )) -ge "$KILL_AFTER" ]; then
    adb shell am force-stop "$PKG"
    echo "force-stopped after $KILL_AFTER s"
    STATUS=0
    sleep 2
    break
  fi
  if [ $(( $(date +%s) - START )) -ge "$LIMIT" ]; then
    adb shell am force-stop "$PKG" || true
    echo "TIMED OUT: not done after $LIMIT s, force-stopped"
    sleep 2
    break
  fi
  if [ -n "$RUN" ] && adb shell ls "$DEVICE_DIR/$RUN/done.json" > /dev/null 2>&1; then
    DONE=$(adb shell cat "$DEVICE_DIR/$RUN/done.json")
    echo "$DONE"
    case $DONE in *'"result":"DONE"'*) STATUS=0 ;; esac
    break
  fi
  if ! adb shell pidof "$PKG" > /dev/null 2>&1 && [ $(( $(date +%s) - START )) -gt 20 ]; then
    echo "the app is no longer running"
    break
  fi
done
if [ -n "$RUN" ]; then
  for attempt in 1 2 3; do
    if adb pull "$DEVICE_DIR/$RUN" "$OUT/device" > /dev/null; then
      echo "pulled $RUN -> $OUT/device"
      PULLED=1
      break
    fi
    echo "pull failed (attempt $attempt)"
    sleep 5
  done
fi
[ -n "$PULLED" ] || STATUS=1
echo "$OUT"
exit $STATUS
