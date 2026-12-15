"""The iOS bring-up spike (issue #25): tools/pc/ios_app.py's bundle/Info.plist/validation and the iOS SDK paths of
tools/pc/build_metal_shader.py. Synthetic Mach-O headers only (never game code or data); no simulator, Xcode project or
code signing is needed by these unit tests."""
import plistlib
import shutil
import struct
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools" / "pc"))
import build_metal_shader  # noqa: E402
import ios_app  # noqa: E402

APP_NAME, APP_ID = ios_app.app_identity()


def fake_macho(cpu=ios_app.CPU_ARM64, filetype=ios_app.MH_EXECUTE):
    """A minimal 32-byte 64-bit Mach-O header (MH_MAGIC_64, cpu, filetype, 0 load commands)."""
    return ios_app.MH_MAGIC_64 + struct.pack("<IIIII", cpu, 0, filetype, 0, 0) + b"\0" * 8


def files_under(directory):
    return sorted(p.relative_to(directory).as_posix() for p in directory.rglob("*") if not p.is_dir())


def test_ios_bundle_identity_comes_from_the_project_header():
    assert APP_NAME == "Mega Man Legends"
    assert APP_ID == "org.mml1.MegaManLegends"


def test_ios_info_plist_has_landscape_iphone_ipad_and_sdl_scene_delegate():
    sim = ios_app.make_info_plist(APP_NAME, APP_ID, "1.2.3", "16.0", "simulator")
    assert sim["CFBundleIdentifier"] == APP_ID
    assert sim["CFBundleDisplayName"] == sim["CFBundleName"] == APP_NAME
    assert sim["CFBundleExecutable"] == "pc_game"
    assert sim["CFBundleShortVersionString"] == sim["CFBundleVersion"] == "1.2.3"
    assert sim["CFBundleSupportedPlatforms"] == ["iPhoneSimulator"]
    assert sim["DTPlatformName"] == "iphonesimulator"
    assert sim["LSRequiresIPhoneOS"] is True and sim["MinimumOSVersion"] == "16.0"
    assert sim["UIDeviceFamily"] == [1, 2]
    assert sim["UIRequiredDeviceCapabilities"] == ["arm64"]
    assert sim["UIStatusBarHidden"] is True and sim["UIViewControllerBasedStatusBarAppearance"] is False
    assert sim["UISupportedInterfaceOrientations"] == ["UIInterfaceOrientationLandscapeLeft",
                                                       "UIInterfaceOrientationLandscapeRight"]
    assert sim["UISupportedInterfaceOrientations~ipad"] == sim["UISupportedInterfaceOrientations"]
    assert sim["UILaunchScreen"] == {}
    scene = sim["UIApplicationSceneManifest"]["UISceneConfigurations"]["UIWindowSceneSessionRoleApplication"][0]
    assert scene["UISceneDelegateClassName"] == "SDLUIKitSceneDelegate"
    assert sim["UIApplicationSupportsIndirectInputEvents"] is True
    assert sim["CADisableMinimumFrameDurationOnPhone"] is True
    assert sim["UIFileSharingEnabled"] is True and sim["LSSupportsOpeningDocumentsInPlace"] is True
    assert "UIBackgroundModes" not in sim            # game suspends in background; no background audio mode
    device = ios_app.make_info_plist(APP_NAME, APP_ID, "1.0", "16.0", "device")
    assert device["CFBundleSupportedPlatforms"] == ["iPhoneOS"]
    assert device["DTPlatformName"] == "iphoneos"


def test_ios_bundle_layout_metallibs_and_check(tmp_path, capsys):
    program = tmp_path / "pc_game"
    program.write_bytes(fake_macho())
    metallibs = tmp_path / "metallibs"
    metallibs.mkdir()
    for name in ("presenter.metallib", "upscaler.metallib", "gpu.metallib"):
        (metallibs / name).write_bytes(b"MTLB" + name.encode())
    out = tmp_path / "out"
    rc = ios_app.main(["--program", str(program), "--out", str(out), "--metallib-dir", str(metallibs),
                       "--version", "1.2.3", "--no-sign"])
    assert rc == 0, capsys.readouterr().err
    bundle = out / f"{APP_NAME}.app"
    assert files_under(bundle) == ["Info.plist", "PkgInfo", "gpu.metallib", "pc_game",
                                   "presenter.metallib", "upscaler.metallib"]
    assert (bundle / "pc_game").read_bytes() == program.read_bytes()
    assert (bundle / "PkgInfo").read_bytes() == b"APPL????"
    info = plistlib.loads((bundle / "Info.plist").read_bytes())
    assert info["CFBundleIdentifier"] == APP_ID and info["CFBundleShortVersionString"] == "1.2.3"
    assert info["MinimumOSVersion"] == "16.0"
    assert ios_app.verify_bundle(bundle) == info
    assert ios_app.main(["--check", str(bundle)]) == 0
    assert "ios_app: OK" in capsys.readouterr().out


def test_ios_bundle_device_metadata_and_empty_metallib_skipped(tmp_path):
    program = tmp_path / "pc_game"
    program.write_bytes(fake_macho())
    metallibs = tmp_path / "metallibs"
    metallibs.mkdir()
    (metallibs / "presenter.metallib").write_bytes(b"\0" * 4)      # a non-empty metallib is copied
    (metallibs / "upscaler.metallib").write_bytes(b"")             # an empty fallback marker is not
    out = tmp_path / "out"
    assert ios_app.main(["--program", str(program), "--out", str(out), "--platform", "device",
                         "--metallib-dir", str(metallibs), "--no-sign"]) == 0
    bundle = out / f"{APP_NAME}.app"
    assert files_under(bundle) == ["Info.plist", "PkgInfo", "pc_game", "presenter.metallib"]
    info = plistlib.loads((bundle / "Info.plist").read_bytes())
    assert info["CFBundleSupportedPlatforms"] == ["iPhoneOS"] and info["DTPlatformName"] == "iphoneos"


def test_ios_bundle_is_replaced_and_rejects_bad_programs_and_versions(tmp_path, capsys):
    program = tmp_path / "pc_game"
    program.write_bytes(fake_macho())
    out = tmp_path / "out"
    assert ios_app.main(["--program", str(program), "--out", str(out), "--no-sign"]) == 0
    stale = out / f"{APP_NAME}.app" / "stale.txt"
    stale.write_text("old")
    assert ios_app.main(["--program", str(program), "--out", str(out), "--no-sign"]) == 0
    assert not stale.exists()
    bad = tmp_path / "bad"
    bad.write_bytes(fake_macho(cpu=0x01000007))                    # x86_64 is not an iOS arm64 slice
    assert ios_app.main(["--program", str(bad), "--out", str(tmp_path / "badout"), "--no-sign"]) == 1
    assert "not an arm64" in capsys.readouterr().err
    bad.write_bytes(b"not a Mach-O")
    assert ios_app.main(["--program", str(bad), "--out", str(tmp_path / "badout2"), "--no-sign"]) == 1
    assert "not a thin 64-bit Mach-O" in capsys.readouterr().err
    with pytest.raises(ios_app.BuildError, match="letters, digits"):
        ios_app.validate_version("1.0; rm -rf /")
    with pytest.raises(ios_app.BuildError, match="minimum iOS version"):
        ios_app.validate_min_version("sixteen")


def test_ios_verify_bundle_rejects_missing_plist_and_scene(tmp_path):
    bundle = tmp_path / f"{APP_NAME}.app"
    bundle.mkdir()
    program = bundle / "pc_game"
    program.write_bytes(fake_macho())
    program.chmod(0o755)
    with pytest.raises(ios_app.BuildError, match="missing Info.plist"):
        ios_app.verify_bundle(bundle)
    info = ios_app.make_info_plist(APP_NAME, APP_ID, "1.0", "16.0", "simulator")
    del info["UIApplicationSceneManifest"]
    (bundle / "Info.plist").write_bytes(plistlib.dumps(info))
    with pytest.raises(ios_app.BuildError, match="UIApplicationSceneManifest"):
        ios_app.verify_bundle(bundle)


def test_metal_shader_ios_sdk_flags_and_tool_lookup(tmp_path, monkeypatch):
    assert build_metal_shader.SDK_FLAGS["macosx"] == ["-std=macos-metal2.3", "-mmacosx-version-min=11.0"]
    sim = build_metal_shader.SDK_FLAGS["iphonesimulator"]
    dev = build_metal_shader.SDK_FLAGS["iphoneos"]
    assert "-std=ios-metal2.3" in sim and "-mios-simulator-version-min=16.0" in sim
    assert "-std=ios-metal2.3" in dev and "-mios-version-min=16.0" in dev
    assert build_metal_shader.compile_shader(tmp_path / "missing.metal", tmp_path / "out.metallib",
                                             sdk="bogus") == 2
    calls = []

    class Result:
        returncode = 0
        stdout = "/tool\n"

    def fake_run(cmd, **kw):
        calls.append(cmd)
        return Result()

    monkeypatch.setattr(build_metal_shader.shutil, "which", lambda name: "/usr/bin/xcrun" if name == "xcrun" else None)
    monkeypatch.setattr(build_metal_shader.subprocess, "run", fake_run)
    assert build_metal_shader.find_tool("metal", "iphoneos") == ["/usr/bin/xcrun", "-sdk", "iphoneos", "metal"]
    assert calls[0] == ["/usr/bin/xcrun", "-sdk", "iphoneos", "--find", "metal"]


CARD_PATH_PROBE = r'''
#include "card_path.h"
#include <stdio.h>
#include <string.h>
int main(void) {
    char out[256], err[512];
    int rc;
    err[0] = 0;
    rc = pc_card_default_path(1, "/var/mobile/Containers/Data/Application/ABC", "/outside/xdg", out, sizeof(out), err, sizeof(err));
    printf("ios rc=%d out=%s err=%s\n", rc, out, err);
    err[0] = 0;
    rc = pc_card_default_path(0, "/home/u", "/xdg/data", out, sizeof(out), err, sizeof(err));
    printf("xdg rc=%d out=%s err=%s\n", rc, out, err);
    err[0] = 0;
    rc = pc_card_default_path(0, "/home/u", "relative", out, sizeof(out), err, sizeof(err));
    printf("home rc=%d out=%s err=%s\n", rc, out, err);
    err[0] = 0;
    rc = pc_card_default_path(1, "relative", NULL, out, sizeof(out), err, sizeof(err));
    printf("bad rc=%d out=%s err=%s\n", rc, out, err);
    err[0] = 0;
    rc = pc_card_default_path(1, "/var/mobile/Containers/Data/Application/ABC", NULL, out, 20, err, sizeof(err));
    printf("long rc=%d out=%s err=%s\n", rc, out, err);
    return 0;
}
'''


def test_ios_card_default_path_uses_container_documents_and_desktop_rules_stay(tmp_path):
    """Default card path: iOS Documents/<app> PC/card1.mcd ignoring XDG; desktop XDG/HOME unchanged."""
    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if cc is None:
        pytest.skip("no C compiler")
    src = tmp_path / "card_path_probe.c"
    src.write_text(CARD_PATH_PROBE)
    exe = tmp_path / "card_path_probe"
    r = subprocess.run([cc, "-std=c17", "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'src/pc/card'}",
                        str(src), str(ROOT / "src/pc/card/card_path.c"), "-o", str(exe)],
                       capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, r.stderr
    p = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
    assert p.returncode == 0, p.stderr
    lines = dict((line.split()[0], line) for line in p.stdout.splitlines())
    assert "ios rc=0 out=/var/mobile/Containers/Data/Application/ABC/Documents/Mega Man Legends PC/card1.mcd" in lines["ios"]
    assert "xdg rc=0 out=/xdg/data/mml-port/cards/card1.mcd" in lines["xdg"]
    assert "home rc=0 out=/home/u/.local/share/mml-port/cards/card1.mcd" in lines["home"]
    assert "bad rc=-1" in lines["bad"] and "app container" in lines["bad"] and "--card1" in lines["bad"]
    assert "long rc=-1" in lines["long"] and "too long" in lines["long"]


LIFECYCLE_PROBE = r'''
#include "app_lifecycle.h"
#include <stdio.h>
#include <string.h>

static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; fprintf(stderr, "lifecycle_probe: FAILED: %s (line %d)\n", #c, __LINE__); } } while (0)

static int waits;
static void wait_cb(void *user) {
    (void)user;
    waits++;
    if (waits == 2) {
        (void)pc_lifecycle_event(PC_APP_EVENT_DID_BECOME_ACTIVE, 0);
    }
}

int main(void) {
    uint32_t a;

    pc_lifecycle_reset();
    CHECK(!pc_lifecycle_paused());
    CHECK(strcmp(pc_lifecycle_state_name(), "active") == 0);
    a = pc_lifecycle_event(PC_APP_EVENT_WILL_RESIGN_ACTIVE, 0);
    CHECK((a & PC_LIFECYCLE_ACTION_PAUSE) && (a & PC_LIFECYCLE_ACTION_FLUSH));
    CHECK(pc_lifecycle_paused() && strcmp(pc_lifecycle_state_name(), "inactive") == 0);
    CHECK(pc_lifecycle_event(PC_APP_EVENT_WILL_RESIGN_ACTIVE, 0) == 0);
    CHECK(pc_lifecycle_event(PC_APP_EVENT_DID_ENTER_BACKGROUND, 0) == 0);
    CHECK(strcmp(pc_lifecycle_state_name(), "background") == 0);
    a = pc_lifecycle_event(PC_APP_EVENT_LOW_MEMORY, 0);
    CHECK(a == PC_LIFECYCLE_ACTION_LOW_MEMORY && pc_lifecycle_low_memory_count() == 1);
    CHECK(pc_lifecycle_event(PC_APP_EVENT_WILL_ENTER_FOREGROUND, 0) == 0);
    CHECK(pc_lifecycle_paused() && strcmp(pc_lifecycle_state_name(), "foreground") == 0);
    a = pc_lifecycle_event(PC_APP_EVENT_DID_BECOME_ACTIVE, 0);
    CHECK(a == PC_LIFECYCLE_ACTION_RESUME && !pc_lifecycle_paused());
    CHECK(pc_lifecycle_event(PC_APP_EVENT_DID_BECOME_ACTIVE, 0) == 0);

    pc_lifecycle_reset();
    a = pc_lifecycle_event(PC_APP_EVENT_AUDIO_INTERRUPT_BEGAN, 0);
    CHECK(a == (PC_LIFECYCLE_ACTION_PAUSE | PC_LIFECYCLE_ACTION_AUDIO_INTERRUPT_BEGIN));
    CHECK(pc_lifecycle_paused() && strcmp(pc_lifecycle_state_name(), "active") == 0);
    a = pc_lifecycle_event(PC_APP_EVENT_AUDIO_INTERRUPT_BEGAN, 0);
    CHECK(a == PC_LIFECYCLE_ACTION_AUDIO_INTERRUPT_BEGIN);
    a = pc_lifecycle_event(PC_APP_EVENT_AUDIO_INTERRUPT_ENDED, 1);
    CHECK(a == (PC_LIFECYCLE_ACTION_RESUME | PC_LIFECYCLE_ACTION_AUDIO_INTERRUPT_END));
    CHECK(!pc_lifecycle_paused() && pc_lifecycle_last_audio_should_resume() == 1);
    CHECK(pc_lifecycle_event(PC_APP_EVENT_AUDIO_INTERRUPT_ENDED, 1) == 0);

    pc_lifecycle_reset();
    a = pc_lifecycle_event(PC_APP_EVENT_DID_ENTER_BACKGROUND, 0);
    CHECK(a == (PC_LIFECYCLE_ACTION_PAUSE | PC_LIFECYCLE_ACTION_FLUSH));
    CHECK(pc_lifecycle_event(PC_APP_EVENT_AUDIO_INTERRUPT_BEGAN, 0) == PC_LIFECYCLE_ACTION_AUDIO_INTERRUPT_BEGIN);
    CHECK(pc_lifecycle_event(PC_APP_EVENT_AUDIO_INTERRUPT_ENDED, 0) == PC_LIFECYCLE_ACTION_AUDIO_INTERRUPT_END);
    CHECK(pc_lifecycle_paused() && pc_lifecycle_last_audio_should_resume() == 0);
    a = pc_lifecycle_event(PC_APP_EVENT_DID_BECOME_ACTIVE, 0);
    CHECK(a == PC_LIFECYCLE_ACTION_RESUME && !pc_lifecycle_paused());

    pc_lifecycle_reset();
    CHECK(pc_lifecycle_event(PC_APP_EVENT_AUDIO_ROUTE_CHANGED, 2) == PC_LIFECYCLE_ACTION_AUDIO_ROUTE_CHANGED);
    CHECK(pc_lifecycle_event(PC_APP_EVENT_AUDIO_MEDIA_RESET, 0) == PC_LIFECYCLE_ACTION_AUDIO_MEDIA_RESET);
    a = pc_lifecycle_event(PC_APP_EVENT_TERMINATING, 0);
    CHECK(a == (PC_LIFECYCLE_ACTION_PAUSE | PC_LIFECYCLE_ACTION_FLUSH | PC_LIFECYCLE_ACTION_TERMINATE));
    CHECK(pc_lifecycle_paused() && strcmp(pc_lifecycle_state_name(), "terminated") == 0);
    CHECK(pc_lifecycle_event(PC_APP_EVENT_TERMINATING, 0) == 0);

    pc_lifecycle_reset();
    (void)pc_lifecycle_event(PC_APP_EVENT_WILL_RESIGN_ACTIVE, 0);
    waits = 0;
    pc_lifecycle_set_wait_callback(wait_cb, NULL);
    pc_lifecycle_wait_if_paused();
    CHECK(waits == 2 && !pc_lifecycle_paused());
    pc_lifecycle_clear_wait_callback();

    if (failed) { printf("lifecycle_probe: FAIL (%d of %d)\n", failed, checks); return 1; }
    printf("lifecycle_probe: PASS (%d checks)\n", checks);
    return 0;
}
'''


def test_app_lifecycle_state_machine_and_wait_callback(tmp_path):
    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if cc is None:
        pytest.skip("no C compiler")
    src = tmp_path / "lifecycle_probe.c"
    src.write_text(LIFECYCLE_PROBE)
    exe = tmp_path / "lifecycle_probe"
    r = subprocess.run([cc, "-std=c17", "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'src/pc/runtime'}",
                        str(src), str(ROOT / "src/pc/runtime/app_lifecycle.c"), "-o", str(exe)],
                       capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, r.stderr
    p = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
    assert p.returncode == 0, p.stdout + p.stderr
    assert "lifecycle_probe: PASS" in p.stdout
