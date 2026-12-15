#!/usr/bin/env python3
"""Build SDL3 for the PC port: static, 64-bit, from the pinned source under bin/sdl3-src (`make tools` fetches it from
tools/tools.lock) into build/pc/sdl3/ (docs/pc-port.md, "SDL3").

    .venv/bin/python tools/pc/build_sdl3.py [--src bin/sdl3-src] [--build build/pc/sdl3] [-j N]

CMake + Ninja, Release, the static library only (no shared library, tests or examples), installed into
`<build>/install` (headers, `lib/libSDL3.a`, `lib/pkgconfig/sdl3.pc`). It uses what the system has installed (on Linux the
amd64 development packages; no apt, no sudo): SDL3's own configure step detects the video and audio backends, and the
last lines of this script's output name the ones that were enabled. On Linux nothing from outside the system's prefixes is
used: Homebrew's Linuxbrew prefix is ignored, so a linuxbrew library cannot leak into the build.

The build runs at `nice -n 19` with at most 16 jobs (`-j`, default 16; tools/pc/jobs.py): the cap was 3 while the machine had 31 GiB of RAM
(a big parallel build froze it), 12 from 62 GiB (2026-10-09) and is 16 since the 16-core CPU (2026-10-22).
It is never part of `make`, `make check`, `make tools` or tools/ci_local.sh: `make pc` runs it through the ninja file
tools/pc/configure_pc.py writes.

A desktop (not headless) build requires libdecor (m7-reldecor1): SDL draws a window's title bar on GNOME/Wayland only through
libdecor, and SDL's configure step drops it without an error when its development package (`libdecor-0-dev`) is missing; the
1.0 release candidate e0caf90bed shipped that way, without a title bar. The build asks for it (`SDL_WAYLAND_LIBDECOR=ON`, loaded
at run time like SDL's other desktop libraries) and stops with exit 3 when SDL's configure summary does not show it enabled and
dynamically loaded (`check_libdecor`), naming the package to install. tools/pc/dist.py checks the shipped program as well.
libusb is required the same way (m7-rellibusb1): SDL's HIDAPI drives some USB pads through libusb, and SDL's configure step drops
it silently without `libusb-1.0-0-dev` (the 1.0 release was built so: `SDL_HIDAPI_LIBUSB (Wanted: ON): OFF`). The build asks for
it (`SDL_HIDAPI_LIBUSB=ON`, dlopen'ed) and stops with exit 3 when the summary does not show it (`check_libusb`).

On macOS (Darwin) the same static build uses Apple's toolchain and frameworks (`clang`, Cocoa, CoreAudio, Metal, OpenGL),
without the Linux-only desktop requirements: libdecor/Wayland/libusb HIDAPI checks are Linux-only and the Linuxbrew
`CMAKE_IGNORE_PREFIX_PATH` is not passed. `SDL_FRAMEWORK=OFF` keeps the install layout (`lib/libSDL3.a`, `include/SDL3`,
`lib/pkgconfig/sdl3.pc`).

For iOS (`--ios-sdk iphonesimulator|iphoneos`, issue #25) the same static source builds against the iPhoneOS or
iPhoneSimulator SDK with CMake's `iOS` platform (`CMAKE_SYSTEM_NAME=iOS`, arm64, minimum iOS 16.0): UIKit video, CoreAudio,
Metal and the Metal renderer, no desktop Cocoa/OpenGL/X11 backends. The install layout is the same and the generated
`sdl3.pc` carries the iOS system frameworks.

`MML_SDL3_HEADLESS=1` in the environment: a headless SDL3 (`SDL_UNIX_CONSOLE_BUILD=ON`, no X11/Wayland video drivers),
for a system without their development packages; only tools/pc/pc_farm_build.py's farm job sets it.

Exit 0; 2 when the source is missing, or CMake is not installed; 3 when a Linux desktop build lacks libdecor or libusb;
else CMake's own status.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import jobs  # noqa: E402  (the one job cap, tools/pc/jobs.py)

# the CMake cache entries (SDL 3.4): what is built and what is not
CMAKE_OPTIONS = {
    "CMAKE_BUILD_TYPE": "Release",
    "SDL_SHARED": "OFF",
    "SDL_STATIC": "ON",
    "SDL_TESTS": "OFF",
    "SDL_EXAMPLES": "OFF",
    "SDL_INSTALL_TESTS": "OFF",
    "SDL_TEST_LIBRARY": "OFF",
    "SDL_INSTALL_DOCS": "OFF",
    # optional features whose development packages are not installed (no apt step): explicit OFF, not auto-detected
    "SDL_X11_XTEST": "OFF",
    "SDL_PIPEWIRE": "OFF",
    # nothing outside the distribution's prefixes (linuxbrew puts libraries and wayland-scanner on the search path)
    "CMAKE_IGNORE_PREFIX_PATH": "/home/linuxbrew/.linuxbrew",
}
# macOS (Darwin): Apple's toolchain and native frameworks, no Apple Framework bundle (keeps lib/libSDL3.a, include/SDL3,
# lib/pkgconfig/sdl3.pc)
DARWIN_OPTIONS = {
    "CMAKE_C_COMPILER": "clang",
    "SDL_FRAMEWORK": "OFF",
}
# macOS deployment target (the app/bundle minimum) and the architectures a single SDL3 build may target
DARWIN_DEPLOYMENT_TARGET = "11.0"
DARWIN_ARCHS = ("arm64", "x86_64", "universal")
# iOS (issue #25): arm64 only, minimum iOS 16.0, built against the iPhoneOS or iPhoneSimulator SDK
IOS_DEPLOYMENT_TARGET = "16.0"
IOS_SDKS = ("iphonesimulator", "iphoneos")
IOS_ARCHS = ("arm64",)
# iOS system backends (UIKit video, CoreAudio, Metal renderer); desktop Cocoa/OpenGL and Linux backends stay out
IOS_OPTIONS = {
    "CMAKE_C_COMPILER": "clang",
    "SDL_FRAMEWORK": "OFF",
    "SDL_VIDEO": "ON",
    "SDL_AUDIO": "ON",
    "SDL_METAL": "ON",
    "SDL_RENDER_METAL": "ON",
    "SDL_HIDAPI_LIBUSB": "OFF",
}
# macOS desktop backends: Cocoa video, CoreAudio (SDL_AUDIO), Metal and OpenGL
DARWIN_DESKTOP_OPTIONS = {
    "SDL_VIDEO": "ON",
    "SDL_AUDIO": "ON",
    "SDL_COCOA": "ON",
    "SDL_OPENGL": "ON",
    "SDL_METAL": "ON",
    "SDL_RENDER_METAL": "ON",
}
# Linux-only base options that do not belong in a macOS build (Linuxbrew's prefix, X11 tests, PipeWire)
DARWIN_DROP_OPTIONS = ("CMAKE_IGNORE_PREFIX_PATH", "SDL_X11_XTEST", "SDL_PIPEWIRE")
# desktop builds only (not headless, not the Windows build, which reuses CMAKE_OPTIONS, and not macOS): libdecor and
# libusb are Linux desktop requirements, and dlopen'ed
DESKTOP_OPTIONS = {
    "SDL_WAYLAND_LIBDECOR": "ON",
    "SDL_WAYLAND_LIBDECOR_SHARED": "ON",
    "SDL_HIDAPI_LIBUSB": "ON",
    "SDL_HIDAPI_LIBUSB_SHARED": "ON",
}
# the configure summary lines that must read ON for a desktop build (`--   NAME   (Wanted: ON): ON`)
REQUIRED_SUMMARY = ("SDL_WAYLAND_LIBDECOR", "SDL_WAYLAND_LIBDECOR_SHARED")
REQUIRED_LIBUSB_SUMMARY = ("SDL_HIDAPI_LIBUSB", "SDL_HIDAPI_LIBUSB_SHARED")    # m7-rellibusb1
MAX_JOBS = jobs.PC_JOBS
# the backend lines SDL3's configure step prints (and the summary of what was enabled)
BACKEND_HINTS = ("Video drivers", "Audio drivers", "Joystick drivers", "Camera drivers", "SDL_X11", "SDL_WAYLAND",
                 "SDL_ALSA", "SDL_PULSEAUDIO", "SDL_PIPEWIRE", "SDL_KMSDRM", "SDL_VULKAN", "SDL_OPENGL", "SDL_UNIX_CONSOLE",
                 "SDL_HIDAPI")


HEADLESS_ENV = "MML_SDL3_HEADLESS"


def host_platform():
    """`darwin` on macOS, else `linux` (the Linux desktop path also covers the other non-macOS hosts as before)."""
    return "darwin" if sys.platform == "darwin" else "linux"


def configure_command(src, build, install, headless=False, platform=None, arch=None, deployment_target=None,
                      ios_sdk=None):
    """The cmake command that configures `src` into `build` (an install prefix of `install`).

    `--fresh` (CMake 3.24+) drops the old CMakeCache.txt, so every rebuild re-detects the backends on the system as it
    is now: a cache from before an OS upgrade had kept dev packages the upgrade removed (libdecor, ibus; 2026-11-01).
    `headless`: `SDL_UNIX_CONSOLE_BUILD=ON`, SDL3's own switch for a system without X11/Wayland development packages
    (the farm image, tools/pc/pc_farm_build.py): no desktop video drivers, the dummy and offscreen ones remain (the
    tests run on those). On macOS the Linux-only desktop options/checks are skipped and Apple's frameworks are used;
    `arch` (`arm64`, `x86_64`, or `universal` = arm64;x86_64) and `deployment_target` (default 11.0) pass
    CMAKE_OSX_ARCHITECTURES / CMAKE_OSX_DEPLOYMENT_TARGET so the universal build compiles one clean SDL3 per slice."""
    platform = platform or host_platform()
    if platform == "darwin" and arch is not None and arch not in DARWIN_ARCHS:
        raise ValueError(f"unsupported macOS architecture {arch!r} (expected arm64, x86_64 or universal)")
    if platform == "ios":
        if ios_sdk not in IOS_SDKS:
            raise ValueError(f"unsupported iOS SDK {ios_sdk!r} (expected iphonesimulator or iphoneos)")
        if arch is None:
            arch = "arm64"
        if arch not in IOS_ARCHS:
            raise ValueError(f"unsupported iOS architecture {arch!r} (expected arm64)")
    opts = dict(CMAKE_OPTIONS, CMAKE_INSTALL_PREFIX=str(install))
    if platform == "ios":
        for key in DARWIN_DROP_OPTIONS:
            opts.pop(key, None)
        opts.update(IOS_OPTIONS)
        opts["CMAKE_SYSTEM_NAME"] = "iOS"
        opts["CMAKE_OSX_SYSROOT"] = ios_sdk
        opts["CMAKE_OSX_ARCHITECTURES"] = arch
        opts["CMAKE_OSX_DEPLOYMENT_TARGET"] = deployment_target or IOS_DEPLOYMENT_TARGET
    elif platform == "darwin":
        for key in DARWIN_DROP_OPTIONS:
            opts.pop(key, None)
        opts.update(DARWIN_OPTIONS)
        opts["CMAKE_OSX_DEPLOYMENT_TARGET"] = deployment_target or DARWIN_DEPLOYMENT_TARGET
        if arch:
            opts["CMAKE_OSX_ARCHITECTURES"] = "arm64;x86_64" if arch == "universal" else arch
        if not headless:
            opts.update(DARWIN_DESKTOP_OPTIONS)
    elif not headless:
        opts.update(DESKTOP_OPTIONS)
    if headless:
        opts["SDL_UNIX_CONSOLE_BUILD"] = "ON"
    return ["cmake", "-S", str(src), "-B", str(build), "-G", "Ninja", "--fresh",
            *[f"-D{k}={v}" for k, v in opts.items()]]


def summary_off(log_text, required):
    """The entries of `required` that SDL's configure summary (`log_text`) does not show enabled (`(Wanted: ON): ON`): a
    missing line counts as not enabled, so a summary that cannot be read never passes."""
    found = {}
    for line in log_text.splitlines():
        m = re.match(r"--\s+(SDL_\w+)\s+\(Wanted:\s*(\w+)\):\s*(\w+)\s*$", line)
        if m:
            found[m.group(1)] = (m.group(2), m.group(3))
    return [name for name in required if found.get(name, (None, None))[1] != "ON"]


def check_libusb(log_text):
    """The entries of REQUIRED_LIBUSB_SUMMARY the configure summary does not show enabled (m7-rellibusb1; as check_libdecor)."""
    return summary_off(log_text, REQUIRED_LIBUSB_SUMMARY)


def check_libdecor(log_text):
    """The entries of REQUIRED_SUMMARY that SDL's configure summary (`log_text`) does not show enabled (`(Wanted: ON): ON`): a
    missing line counts as not enabled, so a summary that cannot be read never passes. CMake keeps an ON option in its cache
    even when the package is missing (the cache says ON, the summary OFF), so only the summary is trusted."""
    return summary_off(log_text, REQUIRED_SUMMARY)


def build_command(build, jobs):
    return ["nice", "-n", "19", "cmake", "--build", str(build), "--parallel", str(min(max(jobs, 1), MAX_JOBS))]


def install_command(build):
    return ["cmake", "--install", str(build)]


def run(cmd, log=None):
    print("+", " ".join(cmd), flush=True)
    return subprocess.run(cmd, cwd=ROOT, env=dict(os.environ, LC_ALL="C"), stdout=log, stderr=subprocess.STDOUT if log else None).returncode


def main(argv=None):
    ap = argparse.ArgumentParser(description="Build SDL3 (static, 64-bit) for the PC port.")
    ap.add_argument("--src", default="bin/sdl3-src", help="the SDL3 source tree (default bin/sdl3-src)")
    ap.add_argument("--build", default="build/pc/sdl3", help="the build directory (default build/pc/sdl3)")
    ap.add_argument("--arch", choices=DARWIN_ARCHS, default=None,
                    help="macOS only: target architecture(s) for CMAKE_OSX_ARCHITECTURES (default: CMake host)")
    ap.add_argument("--deployment-target", default=None,
                    help=f"Darwin/iOS only: CMAKE_OSX_DEPLOYMENT_TARGET (default {DARWIN_DEPLOYMENT_TARGET} macOS, "
                         f"{IOS_DEPLOYMENT_TARGET} iOS)")
    ap.add_argument("--ios-sdk", choices=IOS_SDKS, default=None,
                    help="build SDL3 for iOS with this SDK (iphonesimulator or iphoneos; arm64, default minimum iOS 16.0)")
    ap.add_argument("-j", "--jobs", type=int, default=MAX_JOBS, help=f"parallel jobs (default and maximum {MAX_JOBS})")
    args = ap.parse_args(argv)
    src, build = (ROOT / args.src), (ROOT / args.build)
    if not (src / "CMakeLists.txt").is_file():
        print(f"build_sdl3: {args.src}/CMakeLists.txt not found: run `make tools` (it fetches the pinned SDL3 source)",
              file=sys.stderr)
        return 2
    if shutil.which("cmake") is None or shutil.which("ninja") is None:
        print("build_sdl3: cmake and ninja are required", file=sys.stderr)
        return 2
    install = build / "install"
    build.mkdir(parents=True, exist_ok=True)
    log = build / "configure.log"
    headless = os.environ.get(HEADLESS_ENV) == "1"
    platform = "ios" if args.ios_sdk else host_platform()
    if platform == "ios" and args.arch is not None and args.arch not in IOS_ARCHS:
        print(f"build_sdl3: unsupported iOS architecture {args.arch!r} (expected arm64)", file=sys.stderr)
        return 2
    deployment = args.deployment_target or (IOS_DEPLOYMENT_TARGET if platform == "ios" else DARWIN_DEPLOYMENT_TARGET)
    with open(log, "w") as f:
        rc = run(configure_command(src, build, install, headless=headless, platform=platform,
                                   arch=args.arch if platform in ("darwin", "ios") else None,
                                   deployment_target=deployment if platform in ("darwin", "ios") else None,
                                   ios_sdk=args.ios_sdk), f)
    if rc != 0:
        print(log.read_text(), file=sys.stderr)
        print(f"build_sdl3: cmake configure failed (exit {rc}), log {log}", file=sys.stderr)
        return rc
    for line in log.read_text().splitlines():
        if any(h in line for h in BACKEND_HINTS):
            print(line)
    # libdecor/Wayland and libusb HIDAPI are Linux desktop requirements; macOS/iOS use Apple frameworks
    if platform not in ("darwin", "ios"):
        missing = [] if headless else check_libdecor(log.read_text())
        if missing:
            print(f"build_sdl3: SDL3's configure summary does not show {', '.join(missing)} enabled (log {log}): the window "
                  "would have no title bar on GNOME/Wayland. Install libdecor's development package (Debian/Ubuntu: "
                  f"libdecor-0-dev; the MJS image: tools/mjs/Containerfile), or set {HEADLESS_ENV}=1 for a build without "
                  "desktop video drivers", file=sys.stderr)
            return 3
        missing = [] if headless else check_libusb(log.read_text())
        if missing:
            print(f"build_sdl3: SDL3's configure summary does not show {', '.join(missing)} enabled (log {log}): SDL's HIDAPI "
                  "could not drive USB pads through libusb. Install libusb's development package (Debian/Ubuntu: "
                  f"libusb-1.0-0-dev; the MJS image: tools/mjs/Containerfile), or set {HEADLESS_ENV}=1 for a build without "
                  "desktop drivers", file=sys.stderr)
            return 3
    for cmd in (build_command(build, args.jobs), install_command(build)):
        rc = run(cmd)
        if rc != 0:
            print(f"build_sdl3: {cmd[0] if cmd[0] != 'nice' else 'cmake'} failed (exit {rc})", file=sys.stderr)
            return rc
    # `cmake --install` keeps the source headers' old mtimes, and the ninja edge (tools/pc/configure_pc.py) would then
    # see its outputs as older than its inputs forever: stamp what it declares as outputs
    for rel in ("lib/libSDL3.a", "include/SDL3/SDL.h", "lib/pkgconfig/sdl3.pc"):
        (install / rel).touch()
    try:
        shown = install.relative_to(ROOT)
    except ValueError:                     # a --build tree outside the checkout
        shown = install
    print(f"build_sdl3: installed {shown}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
