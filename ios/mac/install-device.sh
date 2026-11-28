#!/usr/bin/env bash
# macOS, instead of iloader: signs ios/build/Sekiro.ipa with Xcode's Apple Development certificate, installs it on the
# connected iPad/iPhone with devicectl, and copies what is given into the app's container (devicectl copies only the
# files that changed, so the game folder is sent once).
#   bash ios/mac/install-device.sh [--game DIR] [--env FILE] [--dxvk-conf FILE] [--graphics FILE] [--no-install]
#     --game DIR        the Sekiro folder -> Documents/Sekiro (about 14 GB; use USB, Wi-Fi is much slower)
#     --env FILE        -> Documents/Sekiro-recomp.env
#     --dxvk-conf FILE  -> Documents/Sekiro/dxvk.conf
#     --graphics FILE   the game's GraphicsConfig.xml (e.g. ios/build/deploy/GraphicsConfig.xml.low) -> its %APPDATA%
#     --no-install      only copy files to the installed app
# Environment: IPA (default ios/build/Sekiro.ipa), DEVICE (UDID, devicectl identifier or device name; default the only
# paired device, or of several the one on USB), IDENTITY (certificate SHA-1), TEAM, BUNDLE_ID (default
# com.recomp.sekiro.<TEAM>, as iloader made it).
#
# The provisioning profile comes from Xcode (signed in under Settings > Accounts). When none for the bundle ID and the
# device is valid for at least another day, a placeholder Xcode project with that bundle ID is built with
# -allowProvisioningUpdates (needs xcodegen: brew install xcodegen), which makes Xcode create or renew it, with the
# increased memory limit (what GetMoreRam enabled for iloader). A free account's profile lasts 7 days: run this again
# before then (afterwards the app doesn't open until it is signed again; its Documents stay).
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=ios/build
IPA="${IPA:-$OUT/Sekiro.ipa}"
W="$OUT/sign"
say() { printf '\n==> %s\n' "$*"; }
die() { printf '\nerror: %s\n' "$*" >&2; exit 1; }
[ "$(uname -s)" = Darwin ] || die "macOS only (on Windows: iloader)"

GAME= ENVF= DXCONF= GFX= INSTALL=1
while [ $# -gt 0 ]; do
  case "$1" in
    --game) GAME="$2"; shift 2 ;;
    --env) ENVF="$2"; shift 2 ;;
    --dxvk-conf) DXCONF="$2"; shift 2 ;;
    --graphics) GFX="$2"; shift 2 ;;
    --no-install) INSTALL=0; shift ;;
    *) die "unknown option: $1" ;;
  esac
done
for f in "$GAME" "$ENVF" "$DXCONF" "$GFX"; do [ -z "$f" ] || [ -e "$f" ] || die "$f not found"; done
rm -rf "$W"; mkdir -p "$W"

# ---- certificate, team, bundle ID, device ----
IDENTITY="${IDENTITY:-$(security find-identity -v -p codesigning | sed -n 's/.*) \([0-9A-F]\{40\}\) "Apple Development: .*/\1/p' | head -1)}"
[ -n "$IDENTITY" ] || die "no Apple Development certificate: sign in to Xcode (Settings > Accounts) and let it make one"
cert_pem() { security find-certificate -a -Z -p -c "Apple Development" | awk -v h="$IDENTITY" \
  '/^SHA-1 hash:/{on=($3==h)} on && /BEGIN CERTIFICATE/{p=1} p{print} p && /END CERTIFICATE/{exit}'; }
TEAM="${TEAM:-$(cert_pem | openssl x509 -noout -subject -nameopt multiline | sed -n 's/^ *organizationalUnitName *= *//p')}"
[ -n "$TEAM" ] || die "no team ID in certificate $IDENTITY (set TEAM=)"
BID="${BUNDLE_ID:-com.recomp.sekiro.$TEAM}"

# With several paired devices (an iPhone on Wi-Fi beside the iPad), the one on USB, otherwise DEVICE= must name one:
# the first in the list was the iPhone once, and the app went there instead of to the iPad.
xcrun devicectl list devices --json-output "$W/devices.json" >/dev/null 2>&1 || die "devicectl list devices failed"
python3 -I - "$W/devices.json" "${DEVICE:-}" > "$W/device.txt" <<'EOF' || die "$(cat "$W/device.txt")"
import json, sys
want, found = sys.argv[2], []
for d in json.load(open(sys.argv[1]))["result"]["devices"]:
    hp, cp, dp = d.get("hardwareProperties", {}), d.get("connectionProperties", {}), d.get("deviceProperties", {})
    if hp.get("reality") != "physical" or cp.get("pairingState") != "paired": continue
    if want and want not in (d.get("identifier"), hp.get("udid"), dp.get("name")): continue
    found.append((d["identifier"], hp.get("udid"), cp.get("transportType", "?"), dp.get("name", "?"), hp.get("marketingName", "?")))
wired = [f for f in found if f[2] == "wired"]
pick = found if len(found) == 1 else wired if len(wired) == 1 else []
if pick: print(*pick[0][:4]); sys.exit(0)
if not found: print(f"no paired iPad/iPhone{' ' + want if want else ''} found (connect it, unlock it, trust this Mac)")
else: print("several devices; connect the one to install on by USB, or set DEVICE= to its UDID or name:\n" +
           "\n".join(f"    {f[1]}  {f[3]} ({f[4]}, {f[2]})" for f in found))
sys.exit(1)
EOF
read -r DEVICE UDID TRANSPORT DEVNAME < "$W/device.txt"
echo "  device $DEVNAME, $UDID ($TRANSPORT), team $TEAM, bundle ID $BID"

# ---- provisioning profile: Xcode's for TEAM.BID with this device, valid for another day ----
find_profile() {
  python3 -I - "$TEAM.$BID" "$UDID" <<'EOF'
import datetime, glob, os, plistlib, subprocess, sys
appid, udid = sys.argv[1], sys.argv[2]
best = None
for d in ("~/Library/Developer/Xcode/UserData/Provisioning Profiles", "~/Library/MobileDevice/Provisioning Profiles"):
    for p in glob.glob(os.path.join(os.path.expanduser(d), "*.mobileprovision")):
        r = subprocess.run(["security", "cms", "-D", "-i", p], capture_output=True)
        if r.returncode: continue
        pl = plistlib.loads(r.stdout)
        exp = pl["ExpirationDate"].replace(tzinfo=datetime.timezone.utc)
        if pl.get("Entitlements", {}).get("application-identifier") != appid: continue
        if udid not in pl.get("ProvisionedDevices", []): continue
        if exp < datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(days=1): continue
        if not best or exp > best[0]: best = (exp, p)
if best: print(best[1])
EOF
}
PROFILE="$(find_profile)"
if [ -z "$PROFILE" ]; then
  say "provisioning profile for $BID (Xcode, -allowProvisioningUpdates)"
  command -v xcodegen >/dev/null || die "no valid profile for $BID and no xcodegen to make one: brew install xcodegen"
  P="$OUT/provision"; rm -rf "$P"; mkdir -p "$P"
  printf 'int main(void) { return 0; }\n' > "$P/main.m"
  cat > "$P/project.yml" <<EOF
name: SekiroProvision
targets:
  SekiroProvision:
    type: application
    platform: iOS
    deploymentTarget: "26.0"
    sources: [main.m]
    settings:
      base:
        PRODUCT_BUNDLE_IDENTIFIER: $BID
        DEVELOPMENT_TEAM: $TEAM
        CODE_SIGN_STYLE: Automatic
        GENERATE_INFOPLIST_FILE: YES
    entitlements:
      path: app.entitlements
      properties:
        com.apple.developer.kernel.increased-memory-limit: true
EOF
  (cd "$P" && xcodegen generate --quiet && xcodebuild -project SekiroProvision.xcodeproj -scheme SekiroProvision \
    -destination "id=$UDID" -derivedDataPath dd -allowProvisioningUpdates -quiet build) > "$P/build.log" 2>&1 \
    || { tail -20 "$P/build.log"; die "Xcode could not make a profile (log: $P/build.log)"; }
  PROFILE="$(find_profile)"
  [ -n "$PROFILE" ] || die "Xcode built the placeholder app but no profile for $TEAM.$BID was found"
fi
security cms -D -i "$PROFILE" > "$W/profile.plist" 2>/dev/null
echo "  profile $(basename "$PROFILE"), expires $(/usr/libexec/PlistBuddy -c 'Print :ExpirationDate' "$W/profile.plist")"

if [ "$INSTALL" = 1 ]; then
  say "sign $IPA"
  [ -f "$IPA" ] || die "$IPA not found (bash ios/windows/build-ipa.sh first)"
  ditto -x -k "$IPA" "$W"
  APP="$W/Payload/Sekiro.app"
  plutil -replace CFBundleIdentifier -string "$BID" "$APP/Info.plist"
  cp "$PROFILE" "$APP/embedded.mobileprovision"
  # the profile's entitlements (increased memory limit, get-task-allow for devicectl and the debugger), with the
  # app's own keychain group instead of the profile's wildcard
  plutil -extract Entitlements xml1 -o "$W/entitlements.plist" "$W/profile.plist"
  plutil -replace keychain-access-groups -json "[\"$TEAM.$BID\"]" "$W/entitlements.plist"
  /usr/libexec/PlistBuddy -c 'Print' "$W/entitlements.plist" | sed 's/^/  /'
  for f in "$APP"/Frameworks/*; do [ -e "$f" ] && codesign -f -s "$IDENTITY" --timestamp=none "$f"; done
  codesign -f -s "$IDENTITY" --timestamp=none --entitlements "$W/entitlements.plist" "$APP"
  codesign --verify --strict --deep "$APP" || die "signature check failed"

  say "install on $UDID"
  xcrun devicectl device install app --device "$DEVICE" "$APP"
fi

copy_to() {   # copy_to SOURCE DESTINATION (in the app's container)
  echo "  $1 -> $2"
  xcrun devicectl device copy to --device "$DEVICE" --domain-type appDataContainer --domain-identifier "$BID" \
    --source "$1" --destination "$2" >"$W/copy.log" 2>&1 || {
    head -3 "$W/copy.log"
    if grep -q ContainerLookupErrorDomain "$W/copy.log"; then die "copy failed: $1
  (devicectl sometimes loses track of a just-installed app over Wi-Fi while the app is installed (pymobiledevice3
  apps query $BID shows it); connect USB and run again with --no-install, or use Finder)"
    else die "copy failed: $1
  (the device was not reachable: unlock it and keep the screen on, or connect USB, then run again with --no-install)"
    fi; }
}
if [ -n "$GAME$ENVF$DXCONF$GFX" ]; then
  say "files into the app ($TRANSPORT)"
  [ -n "$GAME" ] && copy_to "${GAME%/}" Documents/Sekiro
  [ -n "$ENVF" ] && copy_to "$ENVF" Documents/Sekiro-recomp.env
  [ -n "$DXCONF" ] && copy_to "$DXCONF" Documents/Sekiro/dxvk.conf
  [ -n "$GFX" ] && copy_to "$GFX" "Library/Application Support/sekiro-recomp/c/users/Player/AppData/Roaming/Sekiro/GraphicsConfig.xml"
fi
echo
echo "done: open Sekiro on the device; logs with bash ios/windows/device-log.sh"
