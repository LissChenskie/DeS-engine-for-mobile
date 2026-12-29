#!/bin/bash
# Copies your game files (game/, from linux/native/build.sh game decrypt) to the phone over adb, into the
# app's own external folder: /sdcard/Android/data/io.github.timboat.desrecomp/files/game (~3 GB, only what
# the phone needs: tools/make_android_data.py; no
# storage permission needed). Run it with the APK installed (android/build_apk.sh install). Files already
# there and current are skipped (adb push --sync), so it can be run again after an interruption.
#
#   android/push_game.sh [game folder]       default: game_android/, made from game/ here (hard links).
#                                            DES_FULL_DATA=1: game/ as it is, 8 GB
#
# To keep the game on an SD card, move it there on the app's first screen (Storage). Pushing again puts it back in the
# phone's own storage.
#
# Also pushes linux/native/input.toml (the controller map) and, if present, android/des.ini (your
# KEY=VALUE overrides of android_main.cpp's settings; not in git).
set -eo pipefail
here=$(cd "$(dirname "$0")" && pwd)
DES_ROOT=$(cd "$here/.." && pwd)
. "$here/env.sh"
ADB=${ADB:-$ANDROID_HOME/platform-tools/adb$DES_EXE}
PKG=io.github.timboat.desrecomp${DES_APP_SUFFIX:-}     # DES_APP_SUFFIX=.name: build_apk.sh's id beside the usual app
DST=/sdcard/Android/data/$PKG/files
fail() { echo "ERROR: $*" >&2; exit 1; }
# Git Bash / MSYS2 turn every argument that looks like a Unix path into a Windows one -- the phone's
# /sdcard/... included. Keep them as written, and hand adb the PC side as a Windows path ourselves.
if [ "$DES_HOST_OS" = windows ]; then
  export MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*'
  winp() { cygpath -m "$1"; }
else
  winp() { printf '%s\n' "$1"; }
fi
if [ -n "${1:-}" ]; then SRC=$(cd "$1" && pwd)
elif [ "${DES_FULL_DATA:-}" = 1 ]; then SRC=$DES_ROOT/game
else
  PY=${DES_PY:-}
  for c in "$DES_ROOT/.venv/Scripts/python.exe" "$DES_ROOT/.venv/bin/python" "$(command -v python3 || command -v python || true)"; do
    [ -z "$PY" ] && [ -x "$c" ] && PY=$c
  done
  [ -n "$PY" ] || fail "no Python to pick the phone's files (DES_FULL_DATA=1 copies all of game/)"
  "$PY" "$(winp "$DES_ROOT/tools/make_android_data.py")" || fail "could not pick the phone's files"
  SRC=$DES_ROOT/game_android
fi
[ -f "$SRC/PS3_GAME/USRDIR/EBOOT.elf" ] || fail "no $SRC/PS3_GAME/USRDIR/EBOOT.elf (the game and decrypt steps: $DES_LIFT_HINT)"
"$ADB" get-state >/dev/null 2>&1 || fail "no device (adb devices; accept the USB debugging prompt on the phone)"
# adb push cannot make folders below an app's Android/data folder on Android 13 ("remote secure_mkdirs
# failed: Operation not permitted"; AYN Thor), even ones the shell has just made. So the game goes to a
# staging folder in /sdcard first and is moved in afterwards by the phone's shell (a copy on some phones: minutes).
# DES_APP_SUFFIX=.name (also for setup.sh and build_apk.sh) goes to that app's folder, never the usual app's.
STAGE=/sdcard/.desrecomp_stage/game
"$ADB" shell mkdir -p "$STAGE" "$DST"
if "$ADB" shell "[ -f '$DST/game/.desrecomp_pushed' ] && [ ! -e '$STAGE/PS3_GAME' ]"; then
  # Moved in whole by an earlier run: copy in place (works as long as no new folders are needed).
  STAGE=$DST/game
fi

echo "copying $SRC -> $STAGE ($(du -sh "$SRC" | cut -f1))"
# --sync: only files that are newer here than on the phone, so a second run continues an interrupted one.
# Each entry of the folder on its own: Windows adb turns "folder/." into "./" path parts on the phone.
for _e in "$SRC"/* "$SRC"/.[!.]*; do
  [ -e "$_e" ] || continue
  "$ADB" push --sync "$(winp "$_e")" "$STAGE/"
done
if [ "$STAGE" != "$DST/game" ]; then
  "$ADB" shell "rm -rf '$DST/game' && mv '$STAGE' '$DST/game' && rmdir /sdcard/.desrecomp_stage &&
               touch '$DST/game/.desrecomp_pushed'" ||
    fail "could not move $STAGE to $DST/game"
fi
"$ADB" push -q "$(winp "$DES_ROOT/linux/native/input.toml")" "$DST/input.toml"
[ -f "$here/des.ini" ] && "$ADB" push -q "$(winp "$here/des.ini")" "$DST/des.ini"
# adb creates what it pushes as the shell user, folders drwxrws--- (group ext_data_rw): the app's own uid is
# neither, and reads its folder straight from the disk (not through the FUSE layer), so it could not open
# them (Permission denied on EBOOT.elf; Pixel 10, Android 17). Open them to everyone: only the app and adb
# can reach this folder anyway.
"$ADB" shell chmod -R a+rwX "$DST/game" "$DST/input.toml"
[ -f "$here/des.ini" ] && "$ADB" shell chmod a+rw "$DST/des.ini"
echo "done: $DST"
