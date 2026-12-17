#!/usr/bin/env python3
"""Build the pinned libchdr and its bundled codecs with the host compiler; no system libraries or downloads.

On macOS/--ios-sdk the same static archives are built with Apple clang for the macOS slice or the iPhoneOS/
iPhoneSimulator SDK (arm64, minimum iOS 16.0 by default; `--arch`/`--ios-sdk`)."""
import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

import jobs

ROOT = Path(__file__).resolve().parents[2]
ARCHIVES = ("libchdr-static.a", "deps/lzma-25.01/libchdr-lzma.a",
            "deps/miniz-3.1.1/libminiz.a", "deps/zstd-1.5.7/libzstd.a")
SAN_EXEMPT = "tools/pc/libchdr_san.cmake"   # the sanitizer tree's per-file exemption, included into libchdr's project()
DARWIN_DEPLOYMENT_TARGET = "11.0"
DARWIN_ARCHS = ("arm64", "x86_64", "universal")
IOS_DEPLOYMENT_TARGET = "16.0"
IOS_SDKS = ("iphonesimulator", "iphoneos")
IOS_ARCHS = ("arm64",)


def host_platform():
    """`darwin` on macOS, else `linux` (which keeps libchdr's Linux compiler choice)."""
    return "darwin" if sys.platform == "darwin" else "linux"


def host_c_compiler(platform=None, env=None):
    """The C compiler for libchdr: `gcc` on Linux as before; on macOS $CC if set, else Apple's clang, else cc."""
    platform = platform or host_platform()
    if platform not in ("darwin", "ios"):
        return "gcc"
    env = os.environ if env is None else env
    cc = env.get("CC", "").strip()
    if cc:
        return cc
    for candidate in ("clang", "cc"):
        if shutil.which(candidate):
            return candidate
    return "cc"


def configure_command(source, build, sanitize=False, platform=None, env=None, arch=None, deployment_target=None,
                      ios_sdk=None):
    """The cmake configure command for the pinned libchdr tree (flags and options shared by every host). On macOS the
    architecture(s) and deployment target (default 11.0) are passed to CMake so each universal slice has its own clean
    thin libchdr build."""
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
    # the sanitizer tree: no recover (a UBSan report stops the program, as for our own code: configure_pc.SAN_LINK_FLAGS), and
    # SAN_EXEMPT's one per-file exemption (docs/pc-port.md, "Sanitizers": a known upstream finding, exempted, not patched)
    flags = "-fPIC" + (" -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer" if sanitize else "")
    extra = [f"-DCMAKE_PROJECT_chdr_INCLUDE={ROOT / SAN_EXEMPT}"] if sanitize else []
    darwin_opts = []
    if platform == "darwin":
        darwin_opts.append(f"-DCMAKE_OSX_DEPLOYMENT_TARGET={deployment_target or DARWIN_DEPLOYMENT_TARGET}")
        if arch:
            darwin_opts.append(f"-DCMAKE_OSX_ARCHITECTURES={'arm64;x86_64' if arch == 'universal' else arch}")
    elif platform == "ios":
        darwin_opts.append("-DCMAKE_SYSTEM_NAME=iOS")
        darwin_opts.append(f"-DCMAKE_OSX_SYSROOT={ios_sdk}")
        darwin_opts.append(f"-DCMAKE_OSX_ARCHITECTURES={arch}")
        darwin_opts.append(f"-DCMAKE_OSX_DEPLOYMENT_TARGET={deployment_target or IOS_DEPLOYMENT_TARGET}")
    return ["cmake", "-S", str(source), "-B", str(build), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
            f"-DCMAKE_C_COMPILER={host_c_compiler(platform=platform, env=env)}", f"-DCMAKE_C_FLAGS={flags}",
            "-DBUILD_SHARED_LIBS=OFF", "-DWITH_SYSTEM_ZLIB=OFF", "-DWITH_SYSTEM_ZSTD=OFF",
            "-DCHDR_WANT_RAW_DATA_SECTOR=ON", "-DCHDR_WANT_SUBCODE=ON", "-DCHDR_VERIFY_BLOCK_CRC=ON",
            "-DBUILD_FUZZER=OFF", "-DBUILD_LTO=OFF", *darwin_opts, *extra]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", default="build/pc/chdr")
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--arch", choices=DARWIN_ARCHS, default=None,
                        help="macOS only: target architecture(s) for CMAKE_OSX_ARCHITECTURES")
    parser.add_argument("--deployment-target", default=None,
                        help=f"Darwin/iOS only: CMAKE_OSX_DEPLOYMENT_TARGET (default {DARWIN_DEPLOYMENT_TARGET} macOS, "
                             f"{IOS_DEPLOYMENT_TARGET} iOS)")
    parser.add_argument("--ios-sdk", choices=IOS_SDKS, default=None,
                        help="build libchdr for iOS with this SDK (iphonesimulator or iphoneos; arm64)")
    parser.add_argument("-j", type=int, default=jobs.PC_JOBS)
    args = parser.parse_args(argv)
    source = ROOT / "tools/libchdr"
    if not (source / "CMakeLists.txt").is_file():
        parser.error("missing tools/libchdr: git submodule update --init tools/libchdr")
    platform = "ios" if args.ios_sdk else host_platform()
    if platform == "ios" and args.arch is not None and args.arch not in IOS_ARCHS:
        parser.error(f"unsupported iOS architecture {args.arch!r} (expected arm64)")
    deployment = args.deployment_target or (IOS_DEPLOYMENT_TARGET if platform == "ios" else DARWIN_DEPLOYMENT_TARGET)
    commands = [
        configure_command(source, args.build, sanitize=args.sanitize, platform=platform,
                          arch=args.arch if platform in ("darwin", "ios") else None,
                          deployment_target=deployment if platform in ("darwin", "ios") else None,
                          ios_sdk=args.ios_sdk),
        ["cmake", "--build", args.build, "--target", "chdr-static", "--parallel", str(min(max(args.j, 1), jobs.PC_JOBS))],
    ]
    for command in commands:
        subprocess.run(["nice", "-n", "19", *command], cwd=ROOT, check=True)


if __name__ == "__main__":
    main()
