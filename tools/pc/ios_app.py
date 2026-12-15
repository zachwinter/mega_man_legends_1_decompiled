#!/usr/bin/env python3
"""Build and verify the iOS app bundle `Mega Man Legends.app` (issue #25, the iOS bring-up spike).

    .venv/bin/python tools/pc/ios_app.py [--program PATH | --build-dir DIR] [--out DIR|APP]
                                         [--platform simulator|device] [--version V]
                                         [--min-version 16.0] [--no-sign | --sign-identity IDENTITY]
    .venv/bin/python tools/pc/ios_app.py --check APP

The bundle has the flat iOS layout: `<out>/Mega Man Legends.app/pc_game` (a copy of the built iOS program),
`Info.plist` (bundle id/name from src/pc/sdl/app_identity.h, minimum iOS 16.0, arm64, iPhone/iPad family, landscape
orientations, hidden status bar, an empty UILaunchScreen so the app runs at native resolution, the
UIApplicationSceneManifest that routes SDL3's UIKit scene delegate, and the UIFileSharingEnabled /
LSSupportsOpeningDocumentsInPlace keys that expose the app's Documents folder for disc-image import), `PkgInfo`, and
the precompiled Metal shader libraries (`presenter.metallib`, `upscaler.metallib`, `gpu.metallib`) when the build
made them. No game data is copied; users import their own disc image in the app (issue #27).

Without --program the tool takes `<build-dir>/pc_game` from build/ios-sim (simulator) or build/ios-device (device).
`--platform` selects the SDK metadata in Info.plist (simulator -> iPhoneSimulator / iphonesimulator, device ->
iPhoneOS / iphoneos); the program itself is built for the matching SDK by configure_pc.py. Ad-hoc code signing
(`codesign --force --sign -`) runs when codesign is installed; --no-sign skips it. No signing identity, team or
provisioning profile is used or committed.
"""
import argparse
import os
import plistlib
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
APP_IDENTITY = ROOT / "src/pc/sdl/app_identity.h"
APP_EXECUTABLE = "pc_game"
DEFAULT_VERSION = "1.0"
DEFAULT_MIN_VERSION = "16.0"
METALLIBS = ("presenter.metallib", "upscaler.metallib", "gpu.metallib")
PLATFORMS = {
    "simulator": {"supported": ["iPhoneSimulator"], "platform": "iphonesimulator", "build": "build/ios-sim"},
    "device": {"supported": ["iPhoneOS"], "platform": "iphoneos", "build": "build/ios-device"},
}
MH_MAGIC_64 = b"\xcf\xfa\xed\xfe"
CPU_ARM64 = 0x0100000C
MH_EXECUTE = 2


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


def validate_min_version(version):
    version = str(version).strip()
    if not re.fullmatch(r"\d+(\.\d+){0,2}", version):
        raise BuildError(f"minimum iOS version {version!r}: expected a version such as 16.0")
    return version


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
        "CFBundleIdentifier": ident,
        "CFBundleInfoDictionaryVersion": "6.0",
        "CFBundleName": name,
        "CFBundlePackageType": "APPL",
        "CFBundleShortVersionString": version,
        "CFBundleSupportedPlatforms": PLATFORMS[platform]["supported"],
        "CFBundleVersion": version,
        "LSRequiresIPhoneOS": True,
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
        "UILaunchScreen": {},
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


def check_macho_executable(data, label="<executable>"):
    """Require a thin arm64 Mach-O executable (the iOS program/slice)."""
    if len(data) < 32 or data[:4] != MH_MAGIC_64:
        raise BuildError(f"{label}: not a thin 64-bit Mach-O file")
    cpu, _sub, filetype, _ncmds, sizeofcmds = struct.unpack_from("<IIIII", data, 4)
    if cpu != CPU_ARM64:
        raise BuildError(f"{label}: not an arm64 Mach-O file (cpu 0x{cpu:08x})")
    if filetype != MH_EXECUTE:
        raise BuildError(f"{label}: Mach-O filetype {filetype} is not an executable")
    if 32 + sizeofcmds > len(data):
        raise BuildError(f"{label}: Mach-O load commands extend past the end of the file")
    return ["arm64"]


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
    exe = info.get("CFBundleExecutable")
    if not isinstance(exe, str) or not exe:
        raise BuildError(f"{plist_path}: CFBundleExecutable missing")
    program = bundle / exe
    if not program.is_file() or not os.access(program, os.X_OK):
        raise BuildError(f"{program}: missing or not executable")
    check_macho_executable(program.read_bytes(), str(program))
    if info.get("MinimumOSVersion") != DEFAULT_MIN_VERSION:
        # The build can override --min-version; only require a sane version string here.
        validate_min_version(info.get("MinimumOSVersion", ""))
    if not info.get("UILaunchScreen") == {}:
        raise BuildError(f"{plist_path}: UILaunchScreen must be an empty dictionary")
    if "UIApplicationSceneManifest" not in info:
        raise BuildError(f"{plist_path}: UIApplicationSceneManifest missing (SDL3 scene delegate)")
    if info.get("UIFileSharingEnabled") is not True or info.get("LSSupportsOpeningDocumentsInPlace") is not True:
        raise BuildError(f"{plist_path}: UIFileSharingEnabled and LSSupportsOpeningDocumentsInPlace must both be true "
                         f"(Files/Finder disc-image import)")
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
                 metallib_dir=None, sign=True, sign_identity="-", quiet=False):
    name, ident = app_identity()
    program = Path(program)
    if not program.is_file():
        raise BuildError(f"iOS program not found: {program}")
    check_macho_executable(program.read_bytes(), str(program))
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
        if source.is_file() and source.stat().st_size > 0:
            shutil.copyfile(source, bundle / lib)
            copied.append(lib)
    info = make_info_plist(name, ident, version, min_version, platform)
    (bundle / "Info.plist").write_bytes(
        plistlib.dumps(info, fmt=plistlib.FMT_XML, sort_keys=True) + b"\n")
    (bundle / "PkgInfo").write_bytes(b"APPL????")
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
              f"id {ident}, platform {platform}" + (f", metallibs {', '.join(copied)}" if copied else "")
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
                    help=f"MinimumOSVersion (default {DEFAULT_MIN_VERSION})")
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
                  f"iOS {info.get('MinimumOSVersion')})")
            return 0
        build = args.build_dir if args.build_dir is not None else Path(PLATFORMS[args.platform]["build"])
        program = find_program(build, args.program, args.platform)
        out = args.out if args.out is not None else build
        mdir = args.metallib_dir if args.metallib_dir is not None else program.parent
        build_bundle(program, out, platform=args.platform, version=args.version, min_version=args.min_version,
                     metallib_dir=mdir, sign=not args.no_sign, sign_identity=args.sign_identity)
        return 0
    except BuildError as e:
        print(f"ios_app: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
