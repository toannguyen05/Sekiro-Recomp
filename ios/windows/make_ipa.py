"""Packs the linked iOS executable into an .ipa, as an Xcode app target would.

    python -I make_ipa.py NAME EXE INFO_PLIST BUNDLE_ID SDK_VERSION OUT.ipa [--framework DYLIB]... [--resource FILE]...

NAME is the app and executable name. --framework files go to NAME.app/Frameworks (the Vulkan driver), --resource
files to the bundle root (NSBundle resourcePath). Info.plist: INFO_PLIST plus the keys Xcode generates
(GENERATE_INFOPLIST_FILE) and its build keys, in binary form. The archive stores Unix permissions (zip "made by"
Unix), because an .ipa packed on Windows otherwise carries none and the executable would not be executable.
From DOOM-Recomp's ios/windows/make_ipa.py, with the name and contents as arguments.
"""
import os, plistlib, sys, time, zipfile

name, exe, info, bundle_id, sdk_version, out = sys.argv[1:7]
frameworks, resources = [], []
rest = sys.argv[7:]
while rest:
    opt, path = rest[0], rest[1]; rest = rest[2:]
    {"--framework": frameworks, "--resource": resources}[opt].append(path)
app = "Payload/%s.app/" % name

plist = plistlib.load(open(info, "rb"))
plist.update({
    "CFBundleDevelopmentRegion": "en",
    "CFBundleExecutable": name,
    "CFBundleIdentifier": bundle_id,
    "CFBundleInfoDictionaryVersion": "6.0",
    "CFBundleName": name,
    "CFBundlePackageType": "APPL",
    "CFBundleShortVersionString": "1.0",
    "CFBundleVersion": "1",
    "CFBundleSupportedPlatforms": ["iPhoneOS"],
    "LSRequiresIPhoneOS": True,
    "MinimumOSVersion": "26.0",
    "UIDeviceFamily": [1, 2],
    "UIRequiredDeviceCapabilities": ["arm64"],
    "UIApplicationSupportsIndirectInputEvents": True,
    "DTPlatformName": "iphoneos",
    "DTPlatformVersion": sdk_version,
    "DTSDKName": "iphoneos" + sdk_version,
})

stamp = time.localtime()[:6]
def entry(path, mode):
    zi = zipfile.ZipInfo(path, stamp)
    zi.create_system = 3   # Unix: external_attr holds st_mode
    zi.external_attr = mode << 16
    if path.endswith("/"): zi.external_attr |= 0x10   # MS-DOS directory flag
    else: zi.compress_type = zipfile.ZIP_DEFLATED
    return zi

def add_file(z, src, dst, mode):
    with open(src, "rb") as f, z.open(entry(dst, mode), "w", force_zip64=True) as w:
        while True:
            b = f.read(1 << 22)
            if not b: break
            w.write(b)

tmp = out + ".part"
with zipfile.ZipFile(tmp, "w", allowZip64=True) as z:
    for d in ("Payload/", app) + ((app + "Frameworks/",) if frameworks else ()):
        z.writestr(entry(d, 0o40755), b"")
    z.writestr(entry(app + "Info.plist", 0o100644), plistlib.dumps(plist, fmt=plistlib.FMT_BINARY))
    z.writestr(entry(app + "PkgInfo", 0o100644), b"APPL????")
    add_file(z, exe, app + name, 0o100755)
    for f in frameworks: add_file(z, f, app + "Frameworks/" + os.path.basename(f), 0o100755)
    for f in resources: add_file(z, f, app + os.path.basename(f), 0o100644)
os.replace(tmp, out)
print("wrote %s (%.0f MB)" % (out, os.path.getsize(out) / 2**20))
