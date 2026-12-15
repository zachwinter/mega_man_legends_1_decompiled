#!/usr/bin/env python3
"""Precompile the Metal presenter shader (src/pc/gpu/metal/presenter.metal) to a .metallib.

    .venv/bin/python tools/pc/build_metal_shader.py [--sdk macosx|iphonesimulator|iphoneos] SRC.metal OUT.metallib

Runs Apple's `xcrun -sdk <sdk> metal` and `metallib`: macOS with a macOS 11 deployment target, iOS Simulator or
iPhoneOS with iOS 16 (issue #25; the presenter also checks MetalFX availability with @available and a weak framework
link). If the Metal command-line toolchain is not installed, writes an empty marker and exits 0: the presenter falls
back to compiling the same MSL source at runtime. A compiler error from an installed toolchain is a build failure.

Exit 0 on success or missing toolchain; otherwise the compiler's status.
"""
import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


SDK_FLAGS = {
    "macosx": ["-std=macos-metal2.3", "-mmacosx-version-min=11.0"],
    "iphonesimulator": ["-std=ios-metal2.3", "-mios-simulator-version-min=16.0"],
    "iphoneos": ["-std=ios-metal2.3", "-mios-version-min=16.0"],
}


def find_tool(name, sdk="macosx"):
    """[xcrun, -sdk, sdk, name] when Apple's toolchain has it, else [which(name)], else None."""
    xcrun = shutil.which("xcrun")
    if xcrun:
        r = subprocess.run([xcrun, "-sdk", sdk, "--find", name], capture_output=True, text=True)
        if r.returncode == 0 and r.stdout.strip():
            return [xcrun, "-sdk", sdk, name]
    path = shutil.which(name)
    return [path] if path else None


def write_marker(out):
    out = Path(out)
    out.parent.mkdir(parents=True, exist_ok=True)
    tmp = out.with_name(out.name + ".tmp")
    tmp.write_bytes(b"")
    os.replace(tmp, out)


def compile_shader(src, out, sdk="macosx"):
    src, out = Path(src), Path(out)
    if not src.is_file():
        print(f"build_metal_shader: source not found: {src}", file=sys.stderr)
        return 2
    if sdk not in SDK_FLAGS:
        print(f"build_metal_shader: unsupported SDK {sdk!r}", file=sys.stderr)
        return 2
    out.parent.mkdir(parents=True, exist_ok=True)
    metal = find_tool("metal", sdk)
    metallib = find_tool("metallib", sdk)
    if metal is None or metallib is None:
        print("build_metal_shader: xcrun metal/metallib unavailable; using the runtime MSL source fallback", file=sys.stderr)
        write_marker(out)
        return 0
    air = out.with_name(out.name + ".air")
    tmp = out.with_name(out.name + ".tmp")
    try:
        r = subprocess.run([*metal, *SDK_FLAGS[sdk], "-c", str(src), "-o", str(air)])
        if r.returncode != 0:
            return r.returncode
        r = subprocess.run([*metallib, str(air), "-o", str(tmp)])
        if r.returncode != 0:
            return r.returncode
        os.replace(tmp, out)
        return 0
    finally:
        for path in (air, tmp):
            try:
                path.unlink()
            except FileNotFoundError:
                pass


def main(argv=None):
    ap = argparse.ArgumentParser(description="Precompile a Metal shader to .metallib (runtime source fallback if no toolchain).")
    ap.add_argument("--sdk", choices=tuple(SDK_FLAGS), default="macosx",
                    help="Apple SDK for the shader compiler (default macosx; iphonesimulator/iphoneos for iOS)")
    ap.add_argument("src")
    ap.add_argument("out")
    args = ap.parse_args(argv)
    return compile_shader(args.src, args.out, sdk=args.sdk)


if __name__ == "__main__":
    sys.exit(main())
