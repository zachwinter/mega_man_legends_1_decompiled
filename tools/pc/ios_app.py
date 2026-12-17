#!/usr/bin/env python3
"""Build and verify the iOS app bundle `Mega Man Legends.app` (issues #25, #30).

    .venv/bin/python tools/pc/ios_app.py [--program PATH | --build-dir DIR] [--out DIR|APP]
                                         [--platform simulator|device] [--version V]
                                         [--min-version 16.0] [--bundle-id ID]
                                         [--no-sign | --sign-identity IDENTITY]
    .venv/bin/python tools/pc/ios_app.py --check APP

The bundle has the flat iOS layout: `<out>/Mega Man Legends.app/pc_game` (a copy of the built iOS program),
`Info.plist` (bundle id/name from src/pc/sdl/app_identity.h, minimum iOS 16.0, arm64, iPhone/iPad family, landscape
orientations, hidden status bar, a launch screen with the project-drawn LaunchLogo, the UIApplicationSceneManifest that
routes SDL3's UIKit scene delegate, and the UIFileSharingEnabled / LSSupportsOpeningDocumentsInPlace keys that expose
the app's Documents folder for disc-image import), `PkgInfo`, the precompiled Metal shader libraries
(`presenter.metallib`, `upscaler.metallib`, `gpu.metallib`; an empty file is the runtime-MSL-source fallback marker
written when Xcode's Metal toolchain is absent), and the project's own original app icon/launch assets generated from
`pc_desktop_icon_pixels` (src/pc/sdl/app_identity.c). No game art, game data or third-party art is embedded; users
import their own disc image in the app (issue #27).

Without --program the tool takes `<build-dir>/pc_game` from build/ios-sim (simulator) or build/ios-device (device).
`--platform` selects the SDK metadata in Info.plist (simulator -> iPhoneSimulator / iphonesimulator, device ->
iPhoneOS / iphoneos); the program itself is built for the matching SDK by configure_pc.py. When Xcode's `actool` is
available the generated `Assets.xcassets` is compiled into `Assets.car`; otherwise the loose PNGs and CFBundleIcons
keys are the fallback. Ad-hoc code signing (`codesign --force --sign -`) runs when codesign is installed; --no-sign
skips it. No signing identity, team or provisioning profile is used or committed; device signing is
tools/pc/ios_device.py.
"""
import argparse
import json
import os
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import macos_app  # noqa: E402  (the project's own desktop icon drawing -> original iOS icon/launch assets)

APP_IDENTITY = ROOT / "src/pc/sdl/app_identity.h"
APP_EXECUTABLE = "pc_game"
DEFAULT_VERSION = "1.0"
DEFAULT_MIN_VERSION = "16.0"
MIN_SUPPORTED_IOS = (16, 0)
METALLIBS = ("presenter.metallib", "upscaler.metallib", "gpu.metallib")
METALLIB_MAGIC = b"MTLB"
ASSETS_CAR_MAGIC = b"BOMStore"
ICON_NAME = "AppIcon"
LAUNCH_IMAGE_NAME = "LaunchLogo"
LAUNCH_LOGO_SIZE = 512
PLATFORMS = {
    "simulator": {"supported": ["iPhoneSimulator"], "platform": "iphonesimulator", "build": "build/ios-sim",
                  "macho_platform": 7, "name": "iOS Simulator"},
    "device": {"supported": ["iPhoneOS"], "platform": "iphoneos", "build": "build/ios-device",
               "macho_platform": 2, "name": "iOS"},
}
# Loose bundle icon files (name, pixels) so the bundle is valid even without actool/Assets.car.
BUNDLE_ICONS = (
    ("AppIcon60x60@2x.png", 120),
    ("AppIcon60x60@3x.png", 180),
    ("AppIcon76x76~ipad.png", 76),
    ("AppIcon76x76@2x~ipad.png", 152),
    ("AppIcon83.5x83.5@2x~ipad.png", 167),
    ("AppIcon1024.png", 1024),
)
ICON_SIZES = tuple(sorted({size for _, size in BUNDLE_ICONS} | {LAUNCH_LOGO_SIZE}))
MH_MAGIC_64 = b"\xcf\xfa\xed\xfe"
CPU_ARM64 = 0x0100000C
MH_EXECUTE = 2
LC_VERSION_MIN_IPHONEOS = 0x25
LC_BUILD_VERSION = 0x32
MACHO_PLATFORMS = {1: "macos", 2: "ios", 3: "tvos", 4: "watchos", 5: "bridgeos", 6: "maccatalyst",
                   7: "iossimulator", 8: "tvossimulator", 9: "watchossimulator", 10: "driverkit"}
PLIST_PLATFORM_TO_MACHO = {"iPhoneOS": "ios", "iPhoneSimulator": "iossimulator"}


class BuildError(Exception):
    """A setup or bundle-build error (exit status 1)."""


def app_identity(identity_path=APP_IDENTITY):
    """(PC_APP_NAME, PC_APP_ID) from src/pc/sdl/app_identity.h (the one definition)."""
    path = Path(identity_path)
    text = path.read_text()
    name = re.search(r'^#define PC_APP_NAME "([^"]+)"', text, re.M)
    ident = re.search(r'^#define PC_APP_ID "([^"]+)"', text, re.M)
    if not name or not ident:
        raise BuildError(f"no PC_APP_NAME or PC_APP_ID in {path}")
    return name.group(1), ident.group(1)


def validate_version(version):
    version = str(version).strip()
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._+-]*", version):
        raise BuildError(f"version {version!r}: letters, digits and . _ + - only")
    return version


def version_tuple(version):
    """(major, minor, patch) from a dotted version string; raises BuildError on a malformed value."""
    text = str(version).strip()
    if not re.fullmatch(r"\d+(\.\d+){0,2}", text):
        raise BuildError(f"version {text!r}: expected a version such as 16.0")
    parts = [int(p) for p in text.split(".")]
    return tuple(parts + [0] * (3 - len(parts)))


def validate_min_version(version):
    text = str(version).strip()
    if not re.fullmatch(r"\d+(\.\d+){0,2}", text):
        raise BuildError(f"minimum iOS version {text!r}: expected a version such as 16.0")
    if version_tuple(text) < MIN_SUPPORTED_IOS:
        raise BuildError(f"minimum iOS version {text!r} is below the iOS 16.0 port minimum")
    return text


def validate_bundle_id(bundle_id):
    text = str(bundle_id).strip()
    if not re.fullmatch(r"[A-Za-z0-9-]+(\.[A-Za-z0-9-]+)+", text):
        raise BuildError(f"bundle id {text!r}: use reverse-DNS letters, digits and hyphens separated by dots")
    return text


def bundle_path(out, name):
    out = Path(out)
    return out if out.suffix == ".app" else out / f"{name}.app"


def find_program(build_dir=None, program=None, platform="simulator"):
    if program is not None:
        path = Path(program)
        if not path.is_file():
            raise BuildError(f"iOS program not found: {path}")
        return path
    build = Path(build_dir) if build_dir is not None else Path(PLATFORMS[platform]["build"])
    if not build.is_absolute():
        build = ROOT / build
    candidate = build / APP_EXECUTABLE
    if not candidate.is_file():
        raise BuildError(f"no built iOS {APP_EXECUTABLE} at {candidate}: configure and build the iOS tree first")
    return candidate


def make_info_plist(name, ident, version, min_version, platform):
    """Info.plist dictionary for an iOS Simulator or device bundle."""
    info = {
        "CFBundleDevelopmentRegion": "en",
        "CFBundleDisplayName": name,
        "CFBundleExecutable": APP_EXECUTABLE,
        "CFBundleIconName": ICON_NAME,
        "CFBundleIcons": {
            "CFBundlePrimaryIcon": {
                "CFBundleIconFiles": ["AppIcon60x60"],
                "CFBundleIconName": ICON_NAME,
            }
        },
        "CFBundleIcons~ipad": {
            "CFBundlePrimaryIcon": {
                "CFBundleIconFiles": ["AppIcon60x60", "AppIcon76x76"],
                "CFBundleIconName": ICON_NAME,
            }
        },
        "CFBundleIdentifier": ident,
        "CFBundleInfoDictionaryVersion": "6.0",
        "CFBundleName": name,
        "CFBundlePackageType": "APPL",
        "CFBundleShortVersionString": version,
        "CFBundleSupportedPlatforms": PLATFORMS[platform]["supported"],
        "CFBundleVersion": version,
        "LSRequiresIPhoneOS": True,
        "NSMotionUsageDescription": "Tilt and motion gestures control movement, camera and actions in Mega Man Legends.",
        "MinimumOSVersion": min_version,
        "UIDeviceFamily": [1, 2],
        "UIRequiredDeviceCapabilities": ["arm64"],
        "UIRequiresFullScreen": True,
        "UIStatusBarHidden": True,
        "UIViewControllerBasedStatusBarAppearance": False,
        "UISupportedInterfaceOrientations": [
            "UIInterfaceOrientationLandscapeLeft",
            "UIInterfaceOrientationLandscapeRight",
        ],
        "UISupportedInterfaceOrientations~ipad": [
            "UIInterfaceOrientationLandscapeLeft",
            "UIInterfaceOrientationLandscapeRight",
        ],
        "UILaunchScreen": {
            "UIImageName": LAUNCH_IMAGE_NAME,
            "UIImageRespectsSafeAreaInsets": True,
        },
        "UIApplicationSceneManifest": {
            "UIApplicationSupportsMultipleScenes": False,
            "UISceneConfigurations": {
                "UIWindowSceneSessionRoleApplication": [
                    {
                        "UISceneConfigurationName": "Default Configuration",
                        "UISceneDelegateClassName": "SDLUIKitSceneDelegate",
                    }
                ]
            },
        },
        "CADisableMinimumFrameDurationOnPhone": True,
        "UIApplicationSupportsIndirectInputEvents": True,
        "UIFileSharingEnabled": True,
        "LSSupportsOpeningDocumentsInPlace": True,
        "DTPlatformName": PLATFORMS[platform]["platform"],
    }
    return info


def decode_version_packed(value):
    """'X.Y.Z' from a Mach-O version-packed uint32 (X<<16 | Y<<8 | Z)."""
    return f"{(value >> 16) & 0xFFFF}.{(value >> 8) & 0xFF}.{value & 0xFF}"


def parse_macho_header(data, label="<executable>"):
    """Thin arm64 Mach-O executable metadata: archs, platform, min_os (from LC_BUILD_VERSION)."""
    if len(data) < 32 or data[:4] != MH_MAGIC_64:
        raise BuildError(f"{label}: not a thin 64-bit Mach-O file")
    cpu, _sub, filetype, ncmds, sizeofcmds = struct.unpack_from("<IIIII", data, 4)
    if cpu != CPU_ARM64:
        raise BuildError(f"{label}: not an arm64 Mach-O file (cpu 0x{cpu:08x})")
    if filetype != MH_EXECUTE:
        raise BuildError(f"{label}: Mach-O filetype {filetype} is not an executable")
    if 32 + sizeofcmds > len(data):
        raise BuildError(f"{label}: Mach-O load commands extend past the end of the file")
    platform = None
    min_os = None
    offset = 32
    end = 32 + sizeofcmds
    for _ in range(ncmds):
        if offset + 8 > end:
            raise BuildError(f"{label}: truncated Mach-O load command header")
        cmd, cmdsize = struct.unpack_from("<II", data, offset)
        if cmdsize < 8 or offset + cmdsize > end:
            raise BuildError(f"{label}: bad Mach-O load command size {cmdsize}")
        if cmd == LC_BUILD_VERSION:
            if cmdsize < 24:
                raise BuildError(f"{label}: truncated LC_BUILD_VERSION")
            pid, minos, _sdk, _ntools = struct.unpack_from("<IIII", data, offset + 8)
            platform = MACHO_PLATFORMS.get(pid, f"platform-{pid}")
            min_os = decode_version_packed(minos)
        elif cmd == LC_VERSION_MIN_IPHONEOS and min_os is None:
            if cmdsize < 16:
                raise BuildError(f"{label}: truncated LC_VERSION_MIN_IPHONEOS")
            version, _sdk = struct.unpack_from("<II", data, offset + 8)
            platform = "ios"
            min_os = decode_version_packed(version)
        offset += cmdsize
    return {"archs": ["arm64"], "platform": platform, "min_os": min_os}


def check_macho_executable(data, label="<executable>", expected_platform=None, plist_min_os=None):
    """Require a thin arm64 Mach-O executable for the expected iOS platform and minimum OS."""
    info = parse_macho_header(data, label)
    if info["platform"] is None or info["min_os"] is None:
        raise BuildError(f"{label}: no LC_BUILD_VERSION (iOS platform/minimum OS) load command")
    if expected_platform is not None and info["platform"] != expected_platform:
        raise BuildError(f"{label}: Mach-O platform {info['platform']} does not match the bundle platform "
                         f"{expected_platform}")
    if version_tuple(info["min_os"]) < MIN_SUPPORTED_IOS:
        raise BuildError(f"{label}: Mach-O minimum iOS {info['min_os']} is below {DEFAULT_MIN_VERSION}")
    if plist_min_os is not None and version_tuple(info["min_os"]) > version_tuple(plist_min_os):
        raise BuildError(f"{label}: Mach-O minimum iOS {info['min_os']} is above Info.plist MinimumOSVersion "
                         f"{plist_min_os}")
    return info


def png_dimensions(data, label="<png>"):
    if len(data) < 24 or data[:8] != b"\x89PNG\r\n\x1a\n" or data[12:16] != b"IHDR":
        raise BuildError(f"{label}: not a PNG file")
    width, height = struct.unpack_from(">II", data, 16)
    return width, height


_ICON_CACHE = {}


def generate_icons(work, compiler=None):
    """{size: PNG bytes} for the project's original desktop icon drawing (no external art)."""
    key = tuple(compiler) if isinstance(compiler, (list, tuple)) else compiler
    if key not in _ICON_CACHE:
        work = Path(work)
        tool = macos_app.compile_icon_tool(work, compiler)
        _ICON_CACHE[key] = {size: macos_app.png_rgba(size, macos_app.icon_pixels(tool, size, work))
                            for size in ICON_SIZES}
    return dict(_ICON_CACHE[key])


def write_asset_catalog(work, pngs):
    """Write an original Assets.xcassets (AppIcon + LaunchLogo) under work and return its path."""
    catalog = Path(work) / "Assets.xcassets"
    appicon = catalog / f"{ICON_NAME}.appiconset"
    launch = catalog / f"{LAUNCH_IMAGE_NAME}.imageset"
    appicon.mkdir(parents=True, exist_ok=True)
    launch.mkdir(parents=True, exist_ok=True)
    info = {"author": "xcode", "version": 1}
    (catalog / "Contents.json").write_text(json.dumps({"info": info}, indent=2) + "\n")
    (appicon / f"{ICON_NAME}-1024.png").write_bytes(pngs[1024])
    (appicon / "Contents.json").write_text(json.dumps({
        "images": [{"filename": f"{ICON_NAME}-1024.png", "idiom": "universal", "platform": "ios",
                    "size": "1024x1024"}],
        "info": info,
    }, indent=2) + "\n")
    (launch / f"{LAUNCH_IMAGE_NAME}.png").write_bytes(pngs[LAUNCH_LOGO_SIZE])
    (launch / "Contents.json").write_text(json.dumps({
        "images": [{"filename": f"{LAUNCH_IMAGE_NAME}.png", "idiom": "universal", "scale": "1x"}],
        "info": info,
    }, indent=2) + "\n")
    return catalog


def find_actool():
    tool = shutil.which("actool")
    if tool:
        return tool
    xcrun = shutil.which("xcrun")
    if xcrun:
        r = subprocess.run([xcrun, "--find", "actool"], capture_output=True, text=True, timeout=30)
        if r.returncode == 0 and r.stdout.strip():
            return r.stdout.strip()
    return None


def compile_asset_catalog(catalog, bundle, platform, min_version, work):
    """Compile the generated catalog with Xcode's actool; returns False when actool is not installed."""
    actool = find_actool()
    if actool is None:
        return False
    partial = Path(work) / "partial-info.plist"
    cmd = [actool, str(catalog), "--compile", str(bundle), "--platform", PLATFORMS[platform]["platform"],
           "--minimum-deployment-target", min_version, "--app-icon", ICON_NAME,
           "--output-partial-info-plist", str(partial), "--errors", "--warnings"]
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=180)
    combined = (r.stdout + "\n" + r.stderr).strip()
    errors = []
    if partial.is_file():
        try:
            partial_info = plistlib.loads(partial.read_bytes())
            errors = partial_info.get("com.apple.actool.errors", []) or []
        except Exception as e:
            raise BuildError(f"actool wrote an unreadable partial Info.plist: {e}")
    if r.returncode != 0 or errors:
        detail = combined
        if errors:
            detail = (detail + "\n" + "\n".join(str(e) for e in errors)).strip()
        raise BuildError(f"actool failed to compile the app icon/launch assets: {detail}")
    return True


def write_assets(bundle, platform, min_version, compiler=None):
    """Write loose original icon/launch PNGs and, when possible, compile Assets.xcassets into Assets.car."""
    with tempfile.TemporaryDirectory(prefix="mml-ios-assets-") as tmp:
        work = Path(tmp)
        pngs = generate_icons(work, compiler)
        for filename, size in BUNDLE_ICONS:
            (bundle / filename).write_bytes(pngs[size])
        (bundle / f"{LAUNCH_IMAGE_NAME}.png").write_bytes(pngs[LAUNCH_LOGO_SIZE])
        catalog = write_asset_catalog(work, pngs)
        compiled = compile_asset_catalog(catalog, bundle, platform, min_version, work)
        if compiled and not (bundle / "Assets.car").is_file():
            raise BuildError("actool reported success but wrote no Assets.car")
        return compiled


def check_icons_and_launch(bundle, info):
    for filename, size in BUNDLE_ICONS:
        path = bundle / filename
        if not path.is_file():
            raise BuildError(f"{path}: missing app icon PNG")
        w, h = png_dimensions(path.read_bytes(), str(path))
        if (w, h) != (size, size):
            raise BuildError(f"{path}: icon is {w}x{h}, expected {size}x{size}")
    launch = bundle / f"{LAUNCH_IMAGE_NAME}.png"
    if not launch.is_file():
        raise BuildError(f"{launch}: missing launch screen image")
    w, h = png_dimensions(launch.read_bytes(), str(launch))
    if (w, h) != (LAUNCH_LOGO_SIZE, LAUNCH_LOGO_SIZE):
        raise BuildError(f"{launch}: launch image is {w}x{h}, expected {LAUNCH_LOGO_SIZE}x{LAUNCH_LOGO_SIZE}")
    if info.get("CFBundleIconName") != ICON_NAME:
        raise BuildError(f"Info.plist CFBundleIconName must be {ICON_NAME!r}")
    for key in ("CFBundleIcons", "CFBundleIcons~ipad"):
        icons = info.get(key)
        if not isinstance(icons, dict) or not isinstance(icons.get("CFBundlePrimaryIcon"), dict):
            raise BuildError(f"Info.plist {key} missing (app icon metadata)")
    launch_info = info.get("UILaunchScreen")
    if not isinstance(launch_info, dict) or launch_info.get("UIImageName") != LAUNCH_IMAGE_NAME:
        raise BuildError(f"Info.plist UILaunchScreen must name the {LAUNCH_IMAGE_NAME} launch image")
    if launch_info.get("UIImageRespectsSafeAreaInsets") is not True:
        raise BuildError("Info.plist UILaunchScreen must set UIImageRespectsSafeAreaInsets")
    car = bundle / "Assets.car"
    if car.exists():
        data = car.read_bytes()
        if len(data) < 8 or not data.startswith(ASSETS_CAR_MAGIC):
            raise BuildError(f"{car}: not a compiled asset catalog (BOMStore)")


def check_metallibs(bundle):
    for name in METALLIBS:
        path = bundle / name
        if not path.is_file():
            raise BuildError(f"{path}: missing Metal shader library")
        data = path.read_bytes()
        if data and not data.startswith(METALLIB_MAGIC):
            raise BuildError(f"{path}: not a metallib (bad magic; empty file is the runtime-source fallback marker)")


def verify_bundle(bundle):
    bundle = Path(bundle)
    if not bundle.is_dir() or bundle.suffix != ".app":
        raise BuildError(f"{bundle}: not an .app bundle folder")
    plist_path = bundle / "Info.plist"
    if not plist_path.is_file():
        raise BuildError(f"{plist_path}: missing Info.plist")
    try:
        info = plistlib.loads(plist_path.read_bytes())
    except Exception as e:
        raise BuildError(f"{plist_path}: cannot parse: {e}")
    ident = info.get("CFBundleIdentifier")
    if not isinstance(ident, str) or not ident:
        raise BuildError(f"{plist_path}: CFBundleIdentifier missing")
    validate_bundle_id(ident)
    exe = info.get("CFBundleExecutable")
    if not isinstance(exe, str) or not exe:
        raise BuildError(f"{plist_path}: CFBundleExecutable missing")
    for key in ("CFBundleDisplayName", "CFBundleName"):
        if not isinstance(info.get(key), str) or not info.get(key):
            raise BuildError(f"{plist_path}: {key} missing")
    if info.get("CFBundlePackageType") != "APPL":
        raise BuildError(f"{plist_path}: CFBundlePackageType must be APPL")
    if info.get("LSRequiresIPhoneOS") is not True or info.get("UIRequiresFullScreen") is not True:
        raise BuildError(f"{plist_path}: LSRequiresIPhoneOS and UIRequiresFullScreen must both be true")
    if info.get("UIDeviceFamily") != [1, 2]:
        raise BuildError(f"{plist_path}: UIDeviceFamily must be [1, 2] (iPhone and iPad)")
    if info.get("UIRequiredDeviceCapabilities") != ["arm64"]:
        raise BuildError(f"{plist_path}: UIRequiredDeviceCapabilities must be ['arm64']")
    if info.get("UIStatusBarHidden") is not True or info.get("UIViewControllerBasedStatusBarAppearance") is not False:
        raise BuildError(f"{plist_path}: the status bar must be hidden")
    landscape = ["UIInterfaceOrientationLandscapeLeft", "UIInterfaceOrientationLandscapeRight"]
    if info.get("UISupportedInterfaceOrientations") != landscape or \
            info.get("UISupportedInterfaceOrientations~ipad") != landscape:
        raise BuildError(f"{plist_path}: orientations must be landscape left/right only (no portrait)")
    if "UIBackgroundModes" in info:
        raise BuildError(f"{plist_path}: UIBackgroundModes must not be declared (the game suspends in background)")
    scene_manifest = info.get("UIApplicationSceneManifest")
    if "UIApplicationSceneManifest" not in info or not isinstance(scene_manifest, dict):
        raise BuildError(f"{plist_path}: UIApplicationSceneManifest missing (SDL3 scene delegate)")
    scenes = scene_manifest.get("UISceneConfigurations", {}).get("UIWindowSceneSessionRoleApplication", [])
    if not scenes or scenes[0].get("UISceneDelegateClassName") != "SDLUIKitSceneDelegate":
        raise BuildError(f"{plist_path}: UIApplicationSceneManifest must route SDLUIKitSceneDelegate")
    if info.get("CADisableMinimumFrameDurationOnPhone") is not True:
        raise BuildError(f"{plist_path}: CADisableMinimumFrameDurationOnPhone must be true")
    if info.get("UIApplicationSupportsIndirectInputEvents") is not True:
        raise BuildError(f"{plist_path}: UIApplicationSupportsIndirectInputEvents must be true")
    if info.get("UIFileSharingEnabled") is not True or info.get("LSSupportsOpeningDocumentsInPlace") is not True:
        raise BuildError(f"{plist_path}: UIFileSharingEnabled and LSSupportsOpeningDocumentsInPlace must both be true "
                         f"(Files/Finder disc-image import)")
    motion_desc = info.get("NSMotionUsageDescription")
    if not isinstance(motion_desc, str) or not motion_desc.strip():
        raise BuildError(f"{plist_path}: NSMotionUsageDescription missing (motion controls usage description)")
    min_version = info.get("MinimumOSVersion")
    if not isinstance(min_version, str):
        raise BuildError(f"{plist_path}: MinimumOSVersion missing")
    validate_min_version(min_version)
    supported = info.get("CFBundleSupportedPlatforms")
    if not isinstance(supported, list) or len(supported) != 1 or supported[0] not in PLIST_PLATFORM_TO_MACHO:
        raise BuildError(f"{plist_path}: CFBundleSupportedPlatforms must be iPhoneOS or iPhoneSimulator")
    expected_platform = PLIST_PLATFORM_TO_MACHO[supported[0]]
    expected_dt = {"iPhoneOS": "iphoneos", "iPhoneSimulator": "iphonesimulator"}[supported[0]]
    if info.get("DTPlatformName") != expected_dt:
        raise BuildError(f"{plist_path}: DTPlatformName must be {expected_dt!r} for {supported[0]}")
    program = bundle / exe
    if not program.is_file() or not os.access(program, os.X_OK):
        raise BuildError(f"{program}: missing or not executable")
    check_macho_executable(program.read_bytes(), str(program), expected_platform, min_version)
    check_metallibs(bundle)
    check_icons_and_launch(bundle, info)
    if shutil.which("plutil"):
        r = subprocess.run(["plutil", "-lint", str(plist_path)], capture_output=True, text=True)
        if r.returncode != 0:
            raise BuildError(f"plutil -lint failed: {r.stderr.strip() or r.stdout.strip()}")
    if shutil.which("codesign") and (bundle / "_CodeSignature").is_dir():
        r = subprocess.run(["codesign", "--verify", "--deep", "--strict", str(bundle)], capture_output=True, text=True)
        if r.returncode != 0:
            raise BuildError(f"codesign --verify failed: {r.stderr.strip() or r.stdout.strip()}")
    return info


def sign_bundle(bundle, identity="-"):
    tool = shutil.which("codesign")
    if not tool:
        return False
    cmd = [tool, "--force", "--deep", "--sign", identity]
    if identity != "-":
        cmd += ["--options", "runtime", "--timestamp"]
    cmd.append(str(bundle))
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise BuildError(f"codesign failed: {r.stderr.strip() or r.stdout.strip()}")
    r = subprocess.run([tool, "--verify", "--deep", "--strict", "--verbose=2", str(bundle)],
                       capture_output=True, text=True)
    if r.returncode != 0:
        raise BuildError(f"codesign --verify failed: {r.stderr.strip() or r.stdout.strip()}")
    return True


def build_bundle(program, out, platform="simulator", version=None, min_version=DEFAULT_MIN_VERSION,
                 metallib_dir=None, sign=True, sign_identity="-", quiet=False, bundle_id=None, compiler=None):
    name, ident = app_identity()
    ident = validate_bundle_id(bundle_id if bundle_id is not None else ident)
    program = Path(program)
    if not program.is_file():
        raise BuildError(f"iOS program not found: {program}")
    parse_macho_header(program.read_bytes(), str(program))
    version = validate_version(version if version is not None else DEFAULT_VERSION)
    min_version = validate_min_version(min_version)
    if platform not in PLATFORMS:
        raise BuildError(f"unknown platform {platform!r} (simulator or device)")
    bundle = bundle_path(out, name)
    if bundle.is_symlink() or (bundle.exists() and not bundle.is_dir()):
        raise BuildError(f"{bundle}: exists and is not a plain folder")
    if bundle.exists():
        shutil.rmtree(bundle)
    bundle.mkdir(parents=True)
    executable = bundle / APP_EXECUTABLE
    shutil.copyfile(program, executable)
    os.chmod(executable, 0o755)
    mdir = Path(metallib_dir) if metallib_dir is not None else program.parent
    copied = []
    for lib in METALLIBS:
        source = mdir / lib
        if not source.is_file():
            raise BuildError(f"{source}: missing Metal shader library (build the iOS tree first; the three "
                             f".metallib files are required, an empty file is the runtime-source fallback marker)")
        shutil.copyfile(source, bundle / lib)
        copied.append(lib)
    check_metallibs(bundle)
    info = make_info_plist(name, ident, version, min_version, platform)
    (bundle / "Info.plist").write_bytes(
        plistlib.dumps(info, fmt=plistlib.FMT_XML, sort_keys=True) + b"\n")
    (bundle / "PkgInfo").write_bytes(b"APPL????")
    compiled_assets = write_assets(bundle, platform, min_version, compiler)
    verify_bundle(bundle)
    signed = False
    if sign:
        signed = sign_bundle(bundle, sign_identity)
        if sign and not signed and not quiet:
            print("ios_app: codesign not found: skipped code signing", file=sys.stderr)
    if not quiet:
        listed = sorted(p.relative_to(bundle).as_posix() for p in bundle.rglob("*") if not p.is_dir())
        print(f"ios_app: wrote {bundle} ({', '.join(listed)})")
        print(f"ios_app: executable {program} -> {APP_EXECUTABLE}; version {version}, minimum iOS {min_version}, "
              f"id {ident}, platform {platform}"
              + (f", metallibs {', '.join(copied)}" if copied else "")
              + (", compiled Assets.car" if compiled_assets else ", loose icon/launch PNGs")
              + ("; ad-hoc signed and verified" if signed else ""))
    return bundle


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--program", type=Path, help="built iOS pc_game (default: <build-dir>/pc_game)")
    ap.add_argument("--build-dir", type=Path, default=None,
                    help="iOS build directory (default build/ios-sim for simulator, build/ios-device for device)")
    ap.add_argument("--out", type=Path, default=None,
                    help="output folder for Mega Man Legends.app, or an explicit .app path (default the build directory)")
    ap.add_argument("--platform", choices=tuple(PLATFORMS), default="simulator",
                    help="target platform metadata (default simulator; device builds the iphoneos bundle)")
    ap.add_argument("--version", default=None, help=f"bundle version (default {DEFAULT_VERSION})")
    ap.add_argument("--min-version", default=DEFAULT_MIN_VERSION,
                    help=f"MinimumOSVersion (default {DEFAULT_MIN_VERSION}, minimum 16.0)")
    ap.add_argument("--bundle-id", default=None,
                    help="CFBundleIdentifier override (default PC_APP_ID; must match the provisioning profile for device)")
    ap.add_argument("--metallib-dir", type=Path, default=None,
                    help="directory holding presenter/upscaler/gpu.metallib (default: the program's build directory)")
    ap.add_argument("--sign-identity", default="-", help="codesign identity (default - ad-hoc)")
    ap.add_argument("--no-sign", action="store_true", help="skip codesign and its verification")
    ap.add_argument("--check", type=Path, metavar="APP", help="verify an existing bundle and exit")
    args = ap.parse_args(argv)
    try:
        if args.check:
            info = verify_bundle(args.check)
            print(f"ios_app: OK {args.check} ({info.get('CFBundleIdentifier')}, {info.get('CFBundleShortVersionString')}, "
                  f"iOS {info.get('MinimumOSVersion')}, {info.get('CFBundleSupportedPlatforms', ['?'])[0]}, "
                  f"arm64, icon+launch+metallibs)")
            return 0
        build = args.build_dir if args.build_dir is not None else Path(PLATFORMS[args.platform]["build"])
        program = find_program(build, args.program, args.platform)
        out = args.out if args.out is not None else build
        mdir = args.metallib_dir if args.metallib_dir is not None else program.parent
        build_bundle(program, out, platform=args.platform, version=args.version, min_version=args.min_version,
                     metallib_dir=mdir, sign=not args.no_sign, sign_identity=args.sign_identity,
                     bundle_id=args.bundle_id)
        return 0
    except BuildError as e:
        print(f"ios_app: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
