"""The macOS/Darwin paths of tools/pc/build_sdl3.py and tools/pc/build_libchdr.py: Apple clang/framework SDL3 options without the
Linux-only desktop checks, and a host C compiler for libchdr; the Linux command lines stay unchanged. Unit tests on synthetic
trees only (no SDL3 build, no downloads)."""
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/pc"))
import build_libchdr  # noqa: E402
import build_sdl3  # noqa: E402


def option(cmd, key):
    prefix = f"-D{key}="
    return [o[len(prefix):] for o in cmd if o.startswith(prefix)]


# --- tools/pc/build_sdl3.py --------------------------------------------------------------------------------------------

def test_host_platform_detects_darwin(monkeypatch):
    monkeypatch.setattr(sys, "platform", "darwin")
    assert build_sdl3.host_platform() == "darwin"
    monkeypatch.setattr(sys, "platform", "linux")
    assert build_sdl3.host_platform() == "linux"


def test_darwin_sdl3_uses_apple_clang_and_frameworks_without_linux_requirements():
    cmd = build_sdl3.configure_command(Path("bin/sdl3-src"), Path("build/pc/sdl3"), Path("build/pc/sdl3/install"),
                                       platform="darwin")
    assert cmd[:7] == ["cmake", "-S", "bin/sdl3-src", "-B", "build/pc/sdl3", "-G", "Ninja"]
    assert "--fresh" in cmd
    for opt in ("-DCMAKE_BUILD_TYPE=Release", "-DSDL_SHARED=OFF", "-DSDL_STATIC=ON", "-DSDL_TESTS=OFF",
                "-DSDL_EXAMPLES=OFF", "-DCMAKE_INSTALL_PREFIX=build/pc/sdl3/install",
                "-DCMAKE_C_COMPILER=clang", "-DSDL_FRAMEWORK=OFF", "-DSDL_VIDEO=ON", "-DSDL_AUDIO=ON",
                "-DSDL_COCOA=ON", "-DSDL_OPENGL=ON", "-DSDL_METAL=ON", "-DSDL_RENDER_METAL=ON"):
        assert opt in cmd, opt
    # Linux desktop requirements and Linuxbrew-only options are not carried into the macOS build
    for key in ("SDL_WAYLAND_LIBDECOR", "SDL_WAYLAND_LIBDECOR_SHARED", "SDL_HIDAPI_LIBUSB", "SDL_HIDAPI_LIBUSB_SHARED",
                "SDL_X11_XTEST", "SDL_PIPEWIRE", "CMAKE_IGNORE_PREFIX_PATH"):
        assert not option(cmd, key), key


def test_darwin_sdl3_headless_keeps_console_switch_and_omits_desktop_backends():
    args = (Path("s"), Path("b"), Path("b/install"))
    cmd = build_sdl3.configure_command(*args, headless=True, platform="darwin")
    assert "-DSDL_UNIX_CONSOLE_BUILD=ON" in cmd
    assert "-DCMAKE_C_COMPILER=clang" in cmd and "-DSDL_FRAMEWORK=OFF" in cmd
    for key in ("SDL_COCOA", "SDL_OPENGL", "SDL_METAL", "SDL_RENDER_METAL",
                "SDL_WAYLAND_LIBDECOR", "SDL_HIDAPI_LIBUSB", "CMAKE_IGNORE_PREFIX_PATH"):
        assert not option(cmd, key), key


def test_linux_sdl3_command_still_has_linux_requirements():
    args = (Path("s"), Path("b"), Path("b/install"))
    desktop = build_sdl3.configure_command(*args, platform="linux")
    assert "-DSDL_WAYLAND_LIBDECOR=ON" in desktop and "-DSDL_HIDAPI_LIBUSB=ON" in desktop
    assert option(desktop, "CMAKE_IGNORE_PREFIX_PATH") == ["/home/linuxbrew/.linuxbrew"]
    assert not option(desktop, "CMAKE_C_COMPILER") and not option(desktop, "SDL_COCOA")
    headless = build_sdl3.configure_command(*args, headless=True, platform="linux")
    assert "-DSDL_UNIX_CONSOLE_BUILD=ON" in headless
    assert not option(headless, "SDL_WAYLAND_LIBDECOR") and not option(headless, "SDL_HIDAPI_LIBUSB")


def test_darwin_main_skips_linux_summary_checks_and_stamps_install_outputs(tmp_path, monkeypatch, capsys):
    src = tmp_path / "src"
    src.mkdir()
    (src / "CMakeLists.txt").write_text("")
    build = tmp_path / "b"
    install = build / "install"
    monkeypatch.setattr(build_sdl3.shutil, "which", lambda name: f"/usr/bin/{name}")
    monkeypatch.setattr(build_sdl3, "host_platform", lambda: "darwin")
    monkeypatch.delenv(build_sdl3.HEADLESS_ENV, raising=False)
    seen = []

    def fake_run(cmd, log=None):
        seen.append(cmd)
        if log is not None:                      # a Darwin summary has neither libdecor nor libusb
            log.write("--   SDL_COCOA                   (Wanted: ON): ON\n--   SDL_METAL                   (Wanted: ON): ON\n")
            return 0
        if cmd[:2] == ["cmake", "--install"]:
            for rel in ("lib/libSDL3.a", "include/SDL3/SDL.h", "lib/pkgconfig/sdl3.pc"):
                path = install / rel
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"x")
        return 0

    monkeypatch.setattr(build_sdl3, "run", fake_run)
    assert build_sdl3.main(["--src", str(src), "--build", str(build)]) == 0
    assert "SDL_COCOA=ON" in " ".join(seen[0]) and "CMAKE_C_COMPILER=clang" in " ".join(seen[0])
    assert not any("LIBDECOR" in o or "LIBUSB" in o or "CMAKE_IGNORE_PREFIX_PATH" in o
                   for o in seen[0])
    assert "libdecor" not in capsys.readouterr().err
    for rel in ("lib/libSDL3.a", "include/SDL3/SDL.h", "lib/pkgconfig/sdl3.pc"):
        assert (install / rel).is_file()


@pytest.mark.parametrize("summary", [
    "",                                                                    # unreadable
    "--   SDL_WAYLAND_LIBDECOR        (Wanted: ON): OFF\n",                 # no libdecor (Linux would refuse)
    "--   SDL_WAYLAND_LIBDECOR        (Wanted: ON): ON\n--   SDL_WAYLAND_LIBDECOR_SHARED (Wanted: ON): ON\n"
    "--   SDL_HIDAPI_LIBUSB           (Wanted: ON): OFF\n",                 # no libusb (Linux would refuse)
])
def test_darwin_main_does_not_refuse_missing_linux_desktop_requirements(tmp_path, monkeypatch, summary):
    src = tmp_path / "src"
    src.mkdir()
    (src / "CMakeLists.txt").write_text("")
    monkeypatch.setattr(build_sdl3.shutil, "which", lambda name: f"/usr/bin/{name}")
    monkeypatch.setattr(build_sdl3, "host_platform", lambda: "darwin")
    monkeypatch.delenv(build_sdl3.HEADLESS_ENV, raising=False)

    def fake_run(cmd, log=None):
        if log is not None:
            log.write(summary)
            return 0
        return 1                                 # the fake build fails after the checks would have run

    monkeypatch.setattr(build_sdl3, "run", fake_run)
    assert build_sdl3.main(["--src", str(src), "--build", str(tmp_path / "b")]) == 1


# --- tools/pc/build_libchdr.py -----------------------------------------------------------------------------------------

def test_host_c_compiler_keeps_gcc_on_linux_and_picks_clang_cc_or_env_on_darwin(monkeypatch):
    assert build_libchdr.host_c_compiler(platform="linux", env={}) == "gcc"
    monkeypatch.setattr(build_libchdr.shutil, "which", lambda name: "/usr/bin/clang" if name == "clang" else None)
    assert build_libchdr.host_c_compiler(platform="darwin", env={}) == "clang"
    monkeypatch.setattr(build_libchdr.shutil, "which", lambda name: "/usr/bin/cc" if name == "cc" else None)
    assert build_libchdr.host_c_compiler(platform="darwin", env={}) == "cc"
    monkeypatch.setattr(build_libchdr.shutil, "which", lambda name: None)
    assert build_libchdr.host_c_compiler(platform="darwin", env={}) == "cc"
    # an explicit CC wins, even when clang/cc are both present
    assert build_libchdr.host_c_compiler(platform="darwin", env={"CC": "/opt/tools/clang-21"}) == "/opt/tools/clang-21"
    assert build_libchdr.host_c_compiler(platform="darwin", env={"CC": "  "}) == "cc"


def test_host_platform_detects_darwin_for_libchdr(monkeypatch):
    monkeypatch.setattr(sys, "platform", "darwin")
    assert build_libchdr.host_platform() == "darwin"
    monkeypatch.setattr(sys, "platform", "linux")
    assert build_libchdr.host_platform() == "linux"


def test_libchdr_configure_on_darwin_keeps_options_and_archives():
    cmd = build_libchdr.configure_command(Path("tools/libchdr"), Path("build/pc/chdr"), platform="darwin", env={})
    assert cmd[:7] == ["cmake", "-S", "tools/libchdr", "-B", "build/pc/chdr", "-G", "Ninja"]
    assert "-DCMAKE_BUILD_TYPE=Release" in cmd
    compiler = option(cmd, "CMAKE_C_COMPILER")
    assert len(compiler) == 1 and compiler[0] in ("clang", "cc")
    for opt in ("-DBUILD_SHARED_LIBS=OFF", "-DWITH_SYSTEM_ZLIB=OFF", "-DWITH_SYSTEM_ZSTD=OFF",
                "-DCHDR_WANT_RAW_DATA_SECTOR=ON", "-DCHDR_WANT_SUBCODE=ON", "-DCHDR_VERIFY_BLOCK_CRC=ON",
                "-DBUILD_FUZZER=OFF", "-DBUILD_LTO=OFF", "-DCMAKE_C_FLAGS=-fPIC"):
        assert opt in cmd, opt
    assert build_libchdr.ARCHIVES == ("libchdr-static.a", "deps/lzma-25.01/libchdr-lzma.a",
                                      "deps/miniz-3.1.1/libminiz.a", "deps/zstd-1.5.7/libzstd.a")


def test_libchdr_linux_configure_keeps_gcc_and_sanitize_flags():
    cmd = build_libchdr.configure_command("tools/libchdr", "build/pc/chdr", sanitize=True, platform="linux", env={})
    assert option(cmd, "CMAKE_C_COMPILER") == ["gcc"]
    assert "-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer" in option(cmd, "CMAKE_C_FLAGS")[0]
    assert f"-DCMAKE_PROJECT_chdr_INCLUDE={build_libchdr.ROOT / build_libchdr.SAN_EXEMPT}" in cmd


# --- macOS architecture/target selection (issue #24) -------------------------------------------------------------------

def test_darwin_sdl3_passes_architecture_and_deployment_target_per_slice():
    args = (Path("sdl"), Path("build/pc-universal/x86_64/sdl3"), Path("build/pc-universal/x86_64/sdl3/install"))
    cmd = build_sdl3.configure_command(*args, platform="darwin", arch="x86_64", deployment_target="11.0")
    assert option(cmd, "CMAKE_OSX_ARCHITECTURES") == ["x86_64"]
    assert option(cmd, "CMAKE_OSX_DEPLOYMENT_TARGET") == ["11.0"]
    universal = build_sdl3.configure_command(*args, platform="darwin", arch="universal")
    assert option(universal, "CMAKE_OSX_ARCHITECTURES") == ["arm64;x86_64"]
    assert option(universal, "CMAKE_OSX_DEPLOYMENT_TARGET") == ["11.0"]
    default = build_sdl3.configure_command(*args, platform="darwin")
    assert option(default, "CMAKE_OSX_DEPLOYMENT_TARGET") == ["11.0"]
    assert not option(default, "CMAKE_OSX_ARCHITECTURES")
    linux = build_sdl3.configure_command(*args, platform="linux", arch="x86_64")
    assert not option(linux, "CMAKE_OSX_ARCHITECTURES") and not option(linux, "CMAKE_OSX_DEPLOYMENT_TARGET")


def test_darwin_libchdr_passes_architecture_and_deployment_target_per_slice():
    cmd = build_libchdr.configure_command(Path("tools/libchdr"), Path("build/pc-universal/arm64/chdr"),
                                          platform="darwin", env={}, arch="arm64", deployment_target="11.0")
    assert option(cmd, "CMAKE_OSX_ARCHITECTURES") == ["arm64"]
    assert option(cmd, "CMAKE_OSX_DEPLOYMENT_TARGET") == ["11.0"]
    x86 = build_libchdr.configure_command("tools/libchdr", "build/x86", platform="darwin", env={}, arch="x86_64")
    assert option(x86, "CMAKE_OSX_ARCHITECTURES") == ["x86_64"]
    assert option(x86, "CMAKE_OSX_DEPLOYMENT_TARGET") == ["11.0"]
    univ = build_libchdr.configure_command("tools/libchdr", "build/u", platform="darwin", env={}, arch="universal")
    assert option(univ, "CMAKE_OSX_ARCHITECTURES") == ["arm64;x86_64"]
    linux = build_libchdr.configure_command("tools/libchdr", "build/l", platform="linux", env={}, arch="arm64")
    assert not option(linux, "CMAKE_OSX_ARCHITECTURES") and not option(linux, "CMAKE_OSX_DEPLOYMENT_TARGET")


# --- iOS targets (issue #25) --------------------------------------------------------------------------------------------

def test_ios_sdl3_uses_the_ios_platform_sdk_and_minimum_without_desktop_backends():
    args = (Path("sdl"), Path("build/ios-sim/sdl3"), Path("build/ios-sim/sdl3/install"))
    cmd = build_sdl3.configure_command(*args, platform="ios", ios_sdk="iphonesimulator")
    assert option(cmd, "CMAKE_SYSTEM_NAME") == ["iOS"]
    assert option(cmd, "CMAKE_OSX_SYSROOT") == ["iphonesimulator"]
    assert option(cmd, "CMAKE_OSX_ARCHITECTURES") == ["arm64"]
    assert option(cmd, "CMAKE_OSX_DEPLOYMENT_TARGET") == ["16.0"]
    for want in ("-DCMAKE_C_COMPILER=clang", "-DSDL_FRAMEWORK=OFF", "-DSDL_VIDEO=ON", "-DSDL_AUDIO=ON",
                 "-DSDL_METAL=ON", "-DSDL_RENDER_METAL=ON"):
        assert want in cmd, want
    for key in ("SDL_COCOA", "SDL_OPENGL", "SDL_WAYLAND_LIBDECOR", "CMAKE_IGNORE_PREFIX_PATH"):
        assert not option(cmd, key), key
    assert option(cmd, "SDL_HIDAPI_LIBUSB") == ["OFF"]
    device = build_sdl3.configure_command(*args, platform="ios", ios_sdk="iphoneos")
    assert option(device, "CMAKE_OSX_SYSROOT") == ["iphoneos"]
    assert option(device, "CMAKE_OSX_DEPLOYMENT_TARGET") == ["16.0"]
    with pytest.raises(ValueError, match="unsupported iOS SDK"):
        build_sdl3.configure_command(*args, platform="ios", ios_sdk=None)
    with pytest.raises(ValueError, match="unsupported iOS architecture"):
        build_sdl3.configure_command(*args, platform="ios", ios_sdk="iphonesimulator", arch="x86_64")


def test_ios_libchdr_uses_the_ios_platform_sdk_and_minimum():
    cmd = build_libchdr.configure_command(Path("tools/libchdr"), Path("build/ios-sim/chdr"),
                                          platform="ios", env={}, ios_sdk="iphonesimulator")
    assert option(cmd, "CMAKE_SYSTEM_NAME") == ["iOS"]
    assert option(cmd, "CMAKE_OSX_SYSROOT") == ["iphonesimulator"]
    assert option(cmd, "CMAKE_OSX_ARCHITECTURES") == ["arm64"]
    assert option(cmd, "CMAKE_OSX_DEPLOYMENT_TARGET") == ["16.0"]
    compiler = option(cmd, "CMAKE_C_COMPILER")
    assert len(compiler) == 1 and compiler[0] in ("clang", "cc")
    device = build_libchdr.configure_command(Path("tools/libchdr"), Path("build/ios-device/chdr"),
                                              platform="ios", env={}, ios_sdk="iphoneos")
    assert option(device, "CMAKE_OSX_SYSROOT") == ["iphoneos"]
    with pytest.raises(ValueError, match="unsupported iOS SDK"):
        build_libchdr.configure_command(Path("tools/libchdr"), Path("build/x"), platform="ios", env={}, ios_sdk=None)
    with pytest.raises(ValueError, match="unsupported iOS architecture"):
        build_libchdr.configure_command(Path("tools/libchdr"), Path("build/x"), platform="ios", env={},
                                        ios_sdk="iphonesimulator", arch="x86_64")
