#!/usr/bin/env bash
# Pulls Documents/Sekiro-recomp.log and the app's crash reports from the USB-connected iPhone/iPad into
# ios/build/device/, with pymobiledevice3 (installed into .venv on first use), and prints the end of the log.
#   ios/windows/device-log.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
PY=.venv/Scripts/python.exe
PMD=.venv/Scripts/pymobiledevice3.exe
[ -x "$PMD" ] || "$PY" -m pip install --quiet --disable-pip-version-check pymobiledevice3
export MSYS_NO_PATHCONV=1   # keep /Documents/... a device path in Git Bash
OUT=ios/build/device
mkdir -p "$OUT/crash"
# iloader appends the team ID to the bundle ID: find the installed one. The list goes through a file in UTF-8:
# piped, pymobiledevice3's output sometimes came out empty on Windows (app names outside the console code page)
# The list is about 3 MB and the transfer sometimes breaks off ("Connection was terminated abruptly"): the ID found
# is remembered in $OUT/bundle-id and the list only fetched again when that ID gives no log.
export PYTHONIOENCODING=utf-8
BID="$(cat "$OUT/bundle-id" 2>/dev/null || true)"
find_bid() {
  local k
  for k in 1 2 3; do
    "$PMD" apps list --userspace > "$OUT/apps.json" 2> "$OUT/apps.err" || true
    BID="$(grep -o "\"${BUNDLE_ID:-com.recomp.sekiro}[^\"]*\"" "$OUT/apps.json" | head -1 | tr -d '"' || true)"
    rm -f "$OUT/apps.json"
    [ -n "$BID" ] && { printf '%s' "$BID" > "$OUT/bundle-id"; return 0; }
  done
  echo "Sekiro is not installed on the connected device, or the device is locked: $(tail -1 "$OUT/apps.err")" >&2
  exit 1
}
[ -n "$BID" ] || find_bid
rm -f "$OUT/Sekiro-recomp.log" "$OUT"/sekiro_*.log
"$PMD" apps pull "$BID" /Documents/Sekiro-recomp.log "$OUT/" >/dev/null 2>&1 || echo "(no log in Documents yet)"
# DXVK's logs, written to the game's working directory
for l in sekiro_d3d11.log sekiro_dxgi.log; do "$PMD" apps pull "$BID" "/Documents/Sekiro/$l" "$OUT/" >/dev/null 2>&1 || true; done
"$PMD" crash pull "$OUT/crash" --match Sekiro >/dev/null 2>&1 || true
echo "app $BID; crash reports: $(ls "$OUT/crash" | wc -l) in $OUT/crash"
[ -f "$OUT/Sekiro-recomp.log" ] && { echo "--- $OUT/Sekiro-recomp.log (last 40 lines)"; tail -40 "$OUT/Sekiro-recomp.log"; }
