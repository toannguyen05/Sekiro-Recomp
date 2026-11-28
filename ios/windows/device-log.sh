#!/usr/bin/env bash
# Pulls Documents/Sekiro-recomp.log and the app's crash reports from the USB-connected iPhone/iPad into
# ios/build/device/, with pymobiledevice3 (installed into .venv on first use), and prints the end of the log.
#   [DEVICE=<udid>] ios/windows/device-log.sh   (default: the only device, or of several the one on USB)
set -euo pipefail
cd "$(dirname "$0")/../.."
if [ "$(uname -s)" = Darwin ]; then
  PY=.venv-mac/bin/python; PMD=.venv-mac/bin/pymobiledevice3   # build-ipa.sh creates .venv-mac
  [ -x "$PY" ] || python3 -m venv .venv-mac
else
  PY=.venv/Scripts/python.exe; PMD=.venv/Scripts/pymobiledevice3.exe
fi
[ -x "$PMD" ] || "$PY" -m pip install --quiet --disable-pip-version-check pymobiledevice3
export MSYS_NO_PATHCONV=1   # keep /Documents/... a device path in Git Bash
OUT=ios/build/device
mkdir -p "$OUT/crash"
# iloader appends the team ID to the bundle ID: find the installed one. The list goes through a file in UTF-8:
# piped, pymobiledevice3's output sometimes came out empty on Windows (app names outside the console code page)
# The list is about 3 MB and the transfer sometimes breaks off ("Connection was terminated abruptly"): the ID found
# is remembered in $OUT/bundle-id and the list only fetched again when that ID gives no log.
export PYTHONIOENCODING=utf-8
# Which device: DEVICE= (UDID), or the only one usbmux lists, or of several the one on USB. Without --udid,
# pymobiledevice3 took the first, an iPhone on Wi-Fi once, and its log was read as the iPad's.
if [ -z "${DEVICE:-}" ]; then
  "$PMD" usbmux list > "$OUT/usbmux.json" 2>/dev/null || true
  DEVICE="$("$PY" -I - "$OUT/usbmux.json" <<'EOF' || true
import json, sys
try: devs = json.load(open(sys.argv[1], encoding="utf-8"))
except Exception: devs = []
names = {d["UniqueDeviceID"]: d.get("DeviceName", "?") for d in devs}
usb = {d["UniqueDeviceID"] for d in devs if d.get("ConnectionType") == "USB"}
pick = list(names) if len(names) == 1 else list(usb) if len(usb) == 1 else []
if pick: print(pick[0]); sys.exit(0)
if names: print("several devices; connect the one to read by USB, or set DEVICE= to its UDID:\n" +
                "\n".join(f"    {u}  {n}" for u, n in names.items()), file=sys.stderr)
else: print("no device found (connect it by USB and unlock it)", file=sys.stderr)
sys.exit(1)
EOF
)"
  rm -f "$OUT/usbmux.json"
  [ -n "$DEVICE" ] || exit 1
fi
D=(--udid "$DEVICE")
echo "device $DEVICE"
BID="$(cat "$OUT/bundle-id" 2>/dev/null || true)"
find_bid() {
  local k
  for k in 1 2 3; do
    "$PMD" apps list --userspace "${D[@]}" > "$OUT/apps.json" 2> "$OUT/apps.err" || true
    BID="$(grep -o "\"${BUNDLE_ID:-com.recomp.sekiro}[^\"]*\"" "$OUT/apps.json" | head -1 | tr -d '"' || true)"
    rm -f "$OUT/apps.json"
    [ -n "$BID" ] && { printf '%s' "$BID" > "$OUT/bundle-id"; return 0; }
  done
  echo "Sekiro is not installed on the connected device, or the device is locked: $(tail -1 "$OUT/apps.err")" >&2
  exit 1
}
[ -n "$BID" ] || find_bid
rm -f "$OUT/Sekiro-recomp.log" "$OUT"/Sekiro-recomp.[1-4].log "$OUT/Sekiro-profile.txt" "$OUT"/sekiro_*.log
"$PMD" apps pull "${D[@]}" "$BID" /Documents/Sekiro-recomp.log "$OUT/" >/dev/null 2>&1 || echo "(no log in Documents yet)"
# the logs of the 4 launches before (boot_ios.m keeps them: several benchmark runs pulled together), and the
# sampler's cumulative per-function counts (SEKIRO_SAMPLE=1)
for i in 1 2 3 4; do "$PMD" apps pull "${D[@]}" "$BID" "/Documents/Sekiro-recomp.$i.log" "$OUT/" >/dev/null 2>&1 || true; done
"$PMD" apps pull "${D[@]}" "$BID" /Documents/Sekiro-profile.txt "$OUT/" >/dev/null 2>&1 || true
# a PGO=gen run's profile (build-ipa.sh; ios/tools/bench/pgo-merge.sh merges it)
"$PMD" apps pull "${D[@]}" "$BID" /Documents/Sekiro.profraw "$OUT/" >/dev/null 2>&1 && echo "PGO profile: $(du -h "$OUT/Sekiro.profraw" | cut -f1)" || true
ls "$OUT"/Sekiro-recomp.[1-4].log >/dev/null 2>&1 && echo "earlier launches: $(ls "$OUT"/Sekiro-recomp.[1-4].log | tr '\n' ' ')"
# DXVK's logs, written to the game's working directory
for l in sekiro_d3d11.log sekiro_dxgi.log; do "$PMD" apps pull "${D[@]}" "$BID" "/Documents/Sekiro/$l" "$OUT/" >/dev/null 2>&1 || true; done
# the app's crash reports, and JetsamEvent reports: when iOS ends the app for its memory there is no Sekiro report
"$PMD" crash pull "${D[@]}" "$OUT/crash" --match 'Sekiro|JetsamEvent' >/dev/null 2>&1 || true
echo "app $BID; crash reports: $(ls "$OUT/crash" | wc -l) in $OUT/crash"
[ -f "$OUT/Sekiro-recomp.log" ] && { echo "--- $OUT/Sekiro-recomp.log (last 40 lines)"; tail -40 "$OUT/Sekiro-recomp.log"; }
