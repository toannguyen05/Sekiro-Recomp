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
# iloader appends the team ID to the bundle ID: find the installed one
BID="$("$PMD" apps list --userspace 2>/dev/null | grep -o "\"${BUNDLE_ID:-com.recomp.sekiro}[^\"]*\"" | head -1 | tr -d '"')"
[ -n "$BID" ] || { echo "Sekiro is not installed on the connected device" >&2; exit 1; }
rm -f "$OUT/Sekiro-recomp.log" "$OUT"/sekiro_*.log
"$PMD" apps pull "$BID" /Documents/Sekiro-recomp.log "$OUT/" >/dev/null 2>&1 || echo "(no log in Documents yet)"
# DXVK's logs, written to the game's working directory
for l in sekiro_d3d11.log sekiro_dxgi.log; do "$PMD" apps pull "$BID" "/Documents/Sekiro/$l" "$OUT/" >/dev/null 2>&1 || true; done
"$PMD" crash pull "$OUT/crash" --match Sekiro >/dev/null 2>&1 || true
echo "app $BID; crash reports: $(ls "$OUT/crash" | wc -l) in $OUT/crash"
[ -f "$OUT/Sekiro-recomp.log" ] && { echo "--- $OUT/Sekiro-recomp.log (last 40 lines)"; tail -40 "$OUT/Sekiro-recomp.log"; }
