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


def test_embedded_metal_shaders_match_sources_for_ios_runtime_fallback():
    """Both iOS-compiled Metal renderers carry exact MSL source fallbacks matching their .metal files."""
    import ast
    import re
    metal = ROOT / "src/pc/gpu/metal"
    pairs = ((metal / "metal_presenter.mm", "kMetalShaderSource", metal / "presenter.metal"),
             (metal / "metal_presenter.mm", "kMetalUpscalerShaderSource", metal / "upscaler.metal"),
             (metal / "metal_gpu.mm", "kGpuShaderSource", metal / "gpu.metal"))
    for mm_path, symbol, source_path in pairs:
        text = mm_path.read_text()
        body = re.search(r"static const char " + symbol + r"\[\] =(.*?);\n", text, re.S)
        assert body is not None, symbol
        parts = re.findall(r'"((?:\\.|[^"\\])*)"', body.group(1))
        embedded = "".join(ast.literal_eval('"' + p + '"') for p in parts)
        assert embedded == source_path.read_text(), source_path.name


def test_ios_metallibs_compile_for_simulator_and_device(tmp_path):
    """All three MSL shaders precompile for both iOS SDKs with ios-metal2.3 / min iOS 16."""
    metal_dir = ROOT / "src/pc/gpu/metal"
    shaders = ("presenter.metal", "upscaler.metal", "gpu.metal")
    for sdk in ("iphonesimulator", "iphoneos"):
        if build_metal_shader.find_tool("metal", sdk) is None:
            pytest.skip(f"no Metal toolchain for {sdk}")
        for name in shaders:
            out = tmp_path / f"{sdk}-{name}.metallib"
            rc = build_metal_shader.compile_shader(metal_dir / name, out, sdk=sdk)
            assert rc == 0, f"{sdk} {name}"
            if out.stat().st_size == 0:
                # `metal`/`metallib` may be present as stubs without the downloadable Xcode Metal Toolchain
                # component; build_metal_shader writes the empty runtime-source fallback marker then.
                pytest.skip(f"no Metal Toolchain component for {sdk}")
            assert out.stat().st_size > 4
            assert out.read_bytes()[:4] == b"MTLB"


def test_ios_objcxx_metal_sources_compile_for_simulator_and_device(tmp_path):
    """The Metal presenter/R1/iOS runtime ObjC++ sources compile against both iOS SDK triples (no macOS assumptions)."""
    clangxx = shutil.which("clang++")
    xcrun = shutil.which("xcrun")
    if clangxx is None or xcrun is None:
        pytest.skip("no Xcode clang++/xcrun")
    sdl_inc = ROOT / "bin/sdl3-src/include"
    if not (sdl_inc / "SDL3/SDL.h").is_file():
        pytest.skip("SDL3 headers are not available")
    flags = ["-std=gnu++17", "-O0", "-DVERSION_PC", "-DNON_MATCHING", "-DPC_IOS=1",
             "-funsigned-char", "-fno-strict-aliasing", "-fwrapv", "-fcommon",
             "-Wall", "-Wextra", "-Werror",
             "-Iinclude", "-Isrc/pc/runtime", "-Isrc/pc/gpu", "-Isrc/pc/gte", "-Isrc/pc/cd",
             "-Isrc/pc/data", "-Isrc/pc/card", "-Isrc/pc/sdl", "-Isrc/pc/spu",
             "-Isrc/pc/gpu/metal", f"-I{sdl_inc}"]
    sources = ("src/pc/gpu/metal/metal_presenter.mm", "src/pc/gpu/metal/metal_gpu.mm",
               "src/pc/gpu/metal/ios_runtime.mm")
    for sdk, triple in (("iphonesimulator", "arm64-apple-ios16.0-simulator"), ("iphoneos", "arm64-apple-ios16.0")):
        r = subprocess.run([xcrun, "--sdk", sdk, "--show-sdk-path"], capture_output=True, text=True)
        if r.returncode != 0 or not r.stdout.strip():
            pytest.skip(f"no {sdk} SDK")
        sysroot = r.stdout.strip()
        for src in sources:
            obj = tmp_path / f"{sdk}-{Path(src).stem}.o"
            r = subprocess.run([clangxx, *flags, "-isysroot", sysroot, "-target", triple,
                                "-c", str(ROOT / src), "-o", str(obj)],
                               capture_output=True, text=True, timeout=180)
            assert r.returncode == 0, f"{sdk} {src}: {r.stderr}"
            assert obj.stat().st_size > 0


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


# --- Disc image import and onboarding logic (issue #27) ----------------------------------------------------------------

IMPORT_PROBE = r'''
#include "user_import.h"
#include "user_config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

int pc_user_renderer_available(const char *name) {
    (void)name;
    return 1;
}

/* Test double for the real CD/SHA-1 checker: valid iff the file text contains VALID, FOREIGN if marked so. */
int pc_user_disc_check(const char *path, char *err, size_t size) {
    struct stat st;
    FILE *f;
    char buf[256];
    size_t n;

    if (stat(path, &st) != 0) {
        snprintf(err, size, "file not found");
        return -1;
    }
    if (!S_ISREG(st.st_mode)) {
        snprintf(err, size, "not a CHD or CUE file");
        return -1;
    }
    f = fopen(path, "rb");
    if (f == NULL) {
        snprintf(err, size, "cannot access this file");
        return -1;
    }
    n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    if (strstr(buf, "FOREIGN") != NULL) {
        snprintf(err, size, "this is not Mega Man Legends (USA)");
        return -1;
    }
    if (strstr(buf, "FILE \"") != NULL) {
        /* A CUE: check the BIN it names in the same directory, as the real CUE reader does. */
        char *first = strchr(buf, '\"');
        char *end = first != NULL ? strchr(first + 1, '\"') : NULL;
        char sibling[1024];
        const char *slash = strrchr(path, '/');
        if (first == NULL || end == NULL || end == first + 1) {
            snprintf(err, size, "cannot open the BIN file named by this CUE");
            return -1;
        }
        *end = 0;
        snprintf(sibling, sizeof(sibling), "%.*s%s", slash != NULL ? (int)(slash - path + 1) : 0, path, first + 1);
        f = fopen(sibling, "rb");
        if (f == NULL) {
            snprintf(err, size, "cannot open the BIN file named by this CUE");
            return -1;
        }
        n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        buf[n] = 0;
    }
    if (strstr(buf, "VALID") == NULL) {
        snprintf(err, size, "this is not Mega Man Legends (USA)");
        return -1;
    }
    if (err != NULL && size != 0) err[0] = 0;
    return 0;
}

static uint64_t progress_max, progress_total;
static int progress_calls;
static void on_progress(uint64_t copied, uint64_t total, void *user) {
    (void)user;
    progress_calls++;
    if (copied > progress_max) progress_max = copied;
    progress_total = total;
}

static int cmd_plan(int argc, char **argv) {
    PcImportPlan plan;
    char err[PC_IMPORT_ERR_MAX] = "";
    char rel[PC_IMPORT_PATH_MAX] = "";
    if (argc < 3) return 2;
    if (pc_import_make_plan((const char *const *)&argv[2], argc - 2, &plan, err, sizeof(err)) != 0) {
        printf("rc=1\nerr=%s\n", err);
        return 0;
    }
    (void)pc_import_relative_disc(&plan, rel, sizeof(rel));
    printf("rc=0\nkind=%d\ndisc=%s\ncue=%s\nbin=%s\ntotal=%llu\nrel=%s\nsource0=%s\nsource1=%s\n",
           (int)plan.kind, plan.disc_name, plan.cue_name, plan.bin_name,
           (unsigned long long)plan.total_bytes, rel, plan.source_name[0],
           plan.source_count > 1 ? plan.source_name[1] : "");
    return 0;
}

static int cmd_paths(int argc, char **argv) {
    char dir[PC_IMPORT_PATH_MAX] = "", cur[PC_IMPORT_PATH_MAX] = "", staging[PC_IMPORT_PATH_MAX] = "";
    if (argc < 3) return 2;
    (void)pc_import_config_dir(argv[2], dir, sizeof(dir));
    (void)pc_import_current_dir(argv[2], cur, sizeof(cur));
    (void)pc_import_staging_dir(argv[2], staging, sizeof(staging));
    printf("dir=%s\ncurrent=%s\nstaging=%s\n", dir, cur, staging);
    return 0;
}

static int cmd_state(int argc, char **argv) {
    PcImportDiscState state;
    char disc[PC_IMPORT_PATH_MAX] = "";
    char reason[PC_IMPORT_ERR_MAX] = "";
    if (argc < 3) return 2;
    state = pc_import_check_config(argv[2], disc, sizeof(disc), reason, sizeof(reason));
    printf("state=%d\ndisc=%s\nreason=%s\n", (int)state, disc, reason);
    return 0;
}

static int cmd_import(int argc, char **argv) {
    PcImportPlan plan;
    char err[PC_IMPORT_ERR_MAX] = "";
    char disc[PC_IMPORT_PATH_MAX] = "";
    int rc;
    if (argc < 4) return 2;
    if (pc_import_make_plan((const char *const *)&argv[3], argc - 3, &plan, err, sizeof(err)) != 0) {
        printf("rc=1\nstage=plan\nerr=%s\n", err);
        return 0;
    }
    progress_max = progress_total = 0;
    progress_calls = 0;
    rc = pc_import_run(argv[2], &plan, on_progress, NULL, disc, sizeof(disc), err, sizeof(err));
    printf("rc=%d\nstage=run\nerr=%s\ndisc=%s\nmax=%llu\ntotal=%llu\ncalls=%d\n",
           rc, err, disc, (unsigned long long)progress_max, (unsigned long long)progress_total, progress_calls);
    return 0;
}

static int cmd_misc(int argc, char **argv) {
    if (argc < 3) return 2;
    if (strcmp(argv[2], "format") == 0 && argc >= 4) {
        char out[48];
        pc_import_format_size(strtoull(argv[3], NULL, 10), out, sizeof(out));
        printf("format=%s\n", out);
    } else if (strcmp(argv[2], "free") == 0 && argc >= 4) {
        uint64_t bytes = 0;
        int rc = pc_import_free_bytes(argv[3], &bytes);
        printf("rc=%d\nbytes=%llu\n", rc, (unsigned long long)bytes);
    } else if (strcmp(argv[2], "cue") == 0 && argc >= 4) {
        char out[512] = "";
        int rc = pc_import_synthetic_cue(argv[3], out, sizeof(out));
        printf("rc=%d\ncue=", rc);
        for (size_t i = 0; rc == 0 && out[i] != 0; i++) {
            if (out[i] == '\n') printf("\\n");
            else putchar(out[i]);
        }
        printf("\n");
    } else {
        return 2;
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    if (strcmp(argv[1], "plan") == 0) return cmd_plan(argc, argv);
    if (strcmp(argv[1], "paths") == 0) return cmd_paths(argc, argv);
    if (strcmp(argv[1], "state") == 0) return cmd_state(argc, argv);
    if (strcmp(argv[1], "import") == 0) return cmd_import(argc, argv);
    if (strcmp(argv[1], "misc") == 0) return cmd_misc(argc, argv);
    return 2;
}
'''


@pytest.fixture(scope="module")
def import_probe(tmp_path_factory):
    work = tmp_path_factory.mktemp("user-import-probe")
    source = work / "probe.c"
    source.write_text(IMPORT_PROBE)
    program = work / "probe"
    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if cc is None:
        pytest.skip("no C compiler")
    r = subprocess.run([cc, "-std=c17", "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'src/pc/game'}",
                        str(source), str(ROOT / "src/pc/game/user_import.c"),
                        str(ROOT / "src/pc/game/user_config.c"), str(ROOT / "src/pc/game/user_paths.c"),
                        "-o", str(program)], capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, r.stderr
    return program


def run_probe(program, *args):
    p = subprocess.run([str(program), *(str(a) for a in args)], capture_output=True, text=True, timeout=30)
    assert p.returncode == 0, p.stdout + p.stderr
    values = {}
    lines = p.stdout.splitlines()
    i = 0
    while i < len(lines):
        line = lines[i]
        if "=" in line:
            key, value = line.split("=", 1)
            values[key] = value
        i += 1
    return values


def make_import_sources(tmp_path):
    src = tmp_path / "sources"
    src.mkdir()
    (src / "game.chd").write_bytes(b"VALID CHD" + b"\0" * 128)
    (src / "MML.cue").write_text('REM VALID\nFILE "MML.bin" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n')
    (src / "MML.bin").write_bytes(b"VALID BIN" + b"\1" * (256 * 1024 + 17))
    (src / "single.bin").write_bytes(b"VALID SINGLE" + b"\2" * (128 * 1024 + 3))
    (src / "bad.chd").write_bytes(b"FOREIGN DISC" + b"\0" * 64)
    (src / "text.txt").write_text("VALID but not a disc\n")
    (src / "empty.chd").write_bytes(b"")
    (src / ".bin").write_text("VALID\n")
    (src / 'bad"name.chd').write_bytes(b"VALID CHD\n")
    return src


def test_import_plan_classifies_chd_cue_bin_and_single_bin(tmp_path, import_probe):
    src = make_import_sources(tmp_path)
    chd = run_probe(import_probe, "plan", src / "game.chd")
    assert chd["rc"] == "0" and chd["kind"] == "1"
    assert chd["disc"] == "game.chd" and chd["cue"] == "" and chd["bin"] == ""
    assert chd["rel"] == "import/current/game.chd"
    assert int(chd["total"]) == (src / "game.chd").stat().st_size
    assert chd["source0"] == "game.chd"

    cue = run_probe(import_probe, "plan", src / "MML.bin", src / "MML.cue")
    assert cue["rc"] == "0" and cue["kind"] == "2"
    assert cue["disc"] == "MML.cue" and cue["cue"] == "MML.cue" and cue["bin"] == "MML.bin"
    assert cue["source0"] == "MML.cue" and cue["source1"] == "MML.bin"
    assert cue["rel"] == "import/current/MML.cue"
    assert int(cue["total"]) == (src / "MML.cue").stat().st_size + (src / "MML.bin").stat().st_size

    single = run_probe(import_probe, "plan", src / "single.bin")
    assert single["rc"] == "0" and single["kind"] == "3"
    assert single["disc"] == "single.cue" and single["cue"] == "single.cue" and single["bin"] == "single.bin"
    assert single["rel"] == "import/current/single.cue"
    expected_cue = 'FILE "single.bin" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n'
    assert int(single["total"]) == (src / "single.bin").stat().st_size + len(expected_cue)

    for args, needle in [
        ((src / "MML.cue",), "together with its .bin"),
        ((src / "text.txt",), "Unsupported file"),
        ((src / "game.chd", src / "MML.cue"), "one disc image at a time"),
        ((src / "missing.chd",), "Cannot read"),
        ((src / "empty.chd",), "empty"),
        ((src / ".bin",), "not usable"),
        ((src / 'bad"name.chd',), "contains a character"),
    ]:
        out = run_probe(import_probe, "plan", *args)
        assert out["rc"] == "1" and needle in out["err"], out


def test_import_paths_format_free_and_synthetic_cue(tmp_path, import_probe):
    config = tmp_path / "Documents" / "Mega Man Legends PC" / "config.ini"
    paths = run_probe(import_probe, "paths", config)
    assert paths["dir"] == str(config.parent)
    assert paths["current"] == str(config.parent / "import/current")
    assert paths["staging"] == str(config.parent / "import/staging")

    assert run_probe(import_probe, "misc", "format", "0")["format"] == "0 B"
    assert run_probe(import_probe, "misc", "format", "512")["format"] == "512 B"
    assert run_probe(import_probe, "misc", "format", "1536")["format"] == "1.5 KB"
    assert run_probe(import_probe, "misc", "format", "1048576")["format"] == "1.0 MB"
    assert run_probe(import_probe, "misc", "format", str(1024 ** 3))["format"] == "1.0 GB"

    free = run_probe(import_probe, "misc", "free", tmp_path)
    assert free["rc"] == "0" and int(free["bytes"]) > 0

    cue = run_probe(import_probe, "misc", "cue", "single.bin")
    assert cue["rc"] == "0"
    assert cue["cue"] == 'FILE \"single.bin\" BINARY\\n  TRACK 01 MODE2/2352\\n    INDEX 01 00:00:00\\n'
    assert run_probe(import_probe, "misc", "cue", 'bad"name.bin')["rc"] == "-1"


def test_import_check_config_reports_missing_valid_and_invalid(tmp_path, import_probe):
    home = tmp_path / "home"
    config = home / "Documents" / "Mega Man Legends PC" / "config.ini"
    state = run_probe(import_probe, "state", config)
    assert state["state"] == "1" and state["reason"] == ""

    config.parent.mkdir(parents=True)
    config.write_text("[game]\nscale=2\n")
    assert run_probe(import_probe, "state", config)["state"] == "1"

    current = config.parent / "import" / "current"
    current.mkdir(parents=True)
    (current / "MML.chd").write_bytes(b"VALID DISC")
    config.write_text("[game]\ndisc=import/current/MML.chd\n")
    state = run_probe(import_probe, "state", config)
    assert state["state"] == "0" and state["disc"] == str(current / "MML.chd") and state["reason"] == ""

    (current / "MML.chd").write_bytes(b"FOREIGN DISC")
    state = run_probe(import_probe, "state", config)
    assert state["state"] == "2" and "not Mega Man Legends (USA)" in state["reason"]

    config.write_text("[game]\ndisc=import/current/missing.chd\n")
    state = run_probe(import_probe, "state", config)
    assert state["state"] == "2" and state["reason"] == "file not found"
    assert state["disc"] == str(current / "missing.chd")


def test_import_run_copies_validates_persists_replaces_and_rejects(tmp_path, import_probe):
    src = make_import_sources(tmp_path)
    config = tmp_path / "Documents" / "Mega Man Legends PC" / "config.ini"
    current = config.parent / "import" / "current"
    staging = config.parent / "import" / "staging"
    previous = config.parent / "import" / "previous"
    config.parent.mkdir(parents=True)
    config.write_text("[game]\nscale=3\n\n[audio]\nvolume=42\n")

    first = run_probe(import_probe, "import", config, src / "game.chd")
    assert first["rc"] == "0" and first["err"] == ""
    assert int(first["max"]) == int(first["total"]) > 0 and int(first["calls"]) > 0
    assert first["disc"] == str(current / "game.chd")
    assert (current / "game.chd").read_bytes() == (src / "game.chd").read_bytes()
    assert not staging.exists() and not previous.exists()
    text = config.read_text()
    assert "scale=3" in text and "volume=42" in text
    assert "disc=import/current/game.chd" in text
    assert str(current / "game.chd") in text        # recent1
    state = run_probe(import_probe, "state", config)
    assert state["state"] == "0" and state["disc"] == str(current / "game.chd")

    second = run_probe(import_probe, "import", config, src / "MML.cue", src / "MML.bin")
    assert second["rc"] == "0" and second["err"] == ""
    assert second["disc"] == str(current / "MML.cue")
    assert sorted(p.name for p in current.iterdir()) == ["MML.bin", "MML.cue"]
    assert (current / "MML.bin").read_bytes() == (src / "MML.bin").read_bytes()
    assert "disc=import/current/MML.cue" in config.read_text()
    assert not previous.exists() and not staging.exists()

    before_config = config.read_text()
    before_cue = (current / "MML.cue").read_bytes()
    rejected = run_probe(import_probe, "import", config, src / "bad.chd")
    assert rejected["rc"] == "-1" and "not Mega Man Legends (USA)" in rejected["err"]
    assert rejected["disc"] == ""
    assert sorted(p.name for p in current.iterdir()) == ["MML.bin", "MML.cue"]
    assert (current / "MML.cue").read_bytes() == before_cue
    assert config.read_text() == before_config
    assert not staging.exists() and not previous.exists()

    # A single .bin import generates a valid single-track cue and stores the cue path.
    config2 = tmp_path / "second" / "config.ini"
    bin_import = run_probe(import_probe, "import", config2, src / "single.bin")
    assert bin_import["rc"] == "0", bin_import
    cur2 = config2.parent / "import" / "current"
    assert sorted(p.name for p in cur2.iterdir()) == ["single.bin", "single.cue"]
    assert (cur2 / "single.cue").read_text() == 'FILE "single.bin" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n'
    assert "disc=import/current/single.cue" in config2.read_text()
    assert run_probe(import_probe, "state", config2)["state"] == "0"


def test_import_rejects_bad_plan_and_keeps_config(tmp_path, import_probe):
    src = make_import_sources(tmp_path)
    config = tmp_path / "config.ini"
    config.parent.mkdir(parents=True, exist_ok=True)
    config.write_text("[game]\nscale=2\n")
    out = run_probe(import_probe, "import", config, src / "MML.cue")
    assert out["rc"] == "1" and out["stage"] == "plan"
    assert "together with its .bin" in out["err"]
    assert config.read_text() == "[game]\nscale=2\n"
    assert not (config.parent / "import").exists()


TOUCH_PROBE = r"""
#include "touch_pad.h"
#include "pad.h"
#include <stdio.h>
#include <string.h>

static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; fprintf(stderr, "touch_probe: FAILED: %s (line %d)\n", #c, __LINE__); } } while (0)

static uint16_t target_pad_bit(int target) {
    switch (target) {
    case PC_TOUCH_TARGET_CROSS: return PC_PAD_CROSS;
    case PC_TOUCH_TARGET_CIRCLE: return PC_PAD_CIRCLE;
    case PC_TOUCH_TARGET_SQUARE: return PC_PAD_SQUARE;
    case PC_TOUCH_TARGET_TRIANGLE: return PC_PAD_TRIANGLE;
    case PC_TOUCH_TARGET_L1: return PC_PAD_L1;
    case PC_TOUCH_TARGET_L2: return PC_PAD_L2;
    case PC_TOUCH_TARGET_R1: return PC_PAD_R1;
    case PC_TOUCH_TARGET_R2: return PC_PAD_R2;
    case PC_TOUCH_TARGET_START: return PC_PAD_START;
    case PC_TOUCH_TARGET_SELECT: return PC_PAD_SELECT;
    default: return 0;
    }
}

static void test_config_and_layout(void) {
    PcTouchConfig cfg;
    PcTouchLayout layout;
    int t, u;

    pc_touch_config_init(&cfg);
    CHECK(cfg.enabled == 1 && cfg.layout == PC_TOUCH_LAYOUT_DPAD && cfg.lefty == 0);
    CHECK(cfg.opacity == 55 && cfg.scale == 100 && cfg.deadzone == 20);
    CHECK(cfg.camera_drag == 0 && cfg.haptic == 1);
    CHECK(strcmp(pc_touch_layout_name(PC_TOUCH_LAYOUT_DPAD), "dpad") == 0);
    CHECK(strcmp(pc_touch_layout_name(PC_TOUCH_LAYOUT_ANALOG), "analog") == 0);
    CHECK(pc_touch_layout_parse("analog") == PC_TOUCH_LAYOUT_ANALOG);
    CHECK(pc_touch_layout_parse("bogus") == PC_TOUCH_LAYOUT_DPAD);
    CHECK(pc_touch_layout_parse(NULL) == PC_TOUCH_LAYOUT_DPAD);
    cfg.opacity = 999; cfg.scale = -5; cfg.deadzone = 99; cfg.layout = 7; cfg.enabled = 2; cfg.lefty = -1;
    pc_touch_config_clamp(&cfg);
    CHECK(cfg.opacity == PC_TOUCH_MAX_OPACITY && cfg.scale == PC_TOUCH_MIN_SCALE);
    CHECK(cfg.deadzone == PC_TOUCH_MAX_DEADZONE && cfg.layout == PC_TOUCH_LAYOUT_DPAD);
    CHECK(cfg.enabled == 1 && cfg.lefty == 1);

    pc_touch_config_init(&cfg);
    pc_touch_layout_compute(&cfg, 844.0f, 390.0f, 59.0f, 0.0f, 59.0f, 21.0f, &layout);
    CHECK(layout.region[PC_TOUCH_TARGET_DPAD].present);
    CHECK(!layout.region[PC_TOUCH_TARGET_ANALOG].present);
    for (t = 1; t < PC_TOUCH_TARGET_COUNT; t++) {
        PcTouchRegion r = layout.region[t];
        if (!r.present) continue;
        CHECK(r.cx - r.rx >= layout.safe_x0 - 1e-4f && r.cx + r.rx <= layout.safe_x1 + 1e-4f);
        CHECK(r.cy - r.ry >= layout.safe_y0 - 1e-4f && r.cy + r.ry <= layout.safe_y1 + 1e-4f);
        CHECK(pc_touch_hit_test(&layout, r.cx, r.cy) == t);
    }
    /* Dynamic Island / notch safe area: left/right insets keep the movement control off the notch and the face
     * cluster inside the right safe edge; home-indicator inset keeps the bottom controls above it. */
    CHECK(layout.safe_x0 > 0.069f && layout.safe_x0 < 0.071f);
    CHECK(layout.safe_x1 > 0.929f && layout.safe_x1 < 0.931f);
    CHECK(layout.safe_y1 < 0.947f);
    CHECK(layout.region[PC_TOUCH_TARGET_DPAD].cx < layout.region[PC_TOUCH_TARGET_CROSS].cx);
    CHECK(pc_touch_hit_test(&layout, 0.001f, 0.999f) == PC_TOUCH_TARGET_NONE);

    /* Every scale in range keeps all regions in the safe area and non-overlapping. */
    for (int scale = 50; scale <= 150; scale += 100) {
        pc_touch_config_init(&cfg);
        cfg.scale = scale;
        pc_touch_layout_compute(&cfg, 844.0f, 390.0f, 59.0f, 0.0f, 59.0f, 21.0f, &layout);
        for (t = 1; t < PC_TOUCH_TARGET_COUNT; t++) {
            PcTouchRegion r = layout.region[t];
            if (!r.present) continue;
            CHECK(r.cx - r.rx >= layout.safe_x0 - 1e-4f && r.cx + r.rx <= layout.safe_x1 + 1e-4f);
            CHECK(r.cy - r.ry >= layout.safe_y0 - 1e-4f && r.cy + r.ry <= layout.safe_y1 + 1e-4f);
            for (u = t + 1; u < PC_TOUCH_TARGET_COUNT; u++) {
                PcTouchRegion q = layout.region[u];
                float dx, dy, ri, rj;
                if (!q.present) continue;
                dx = (r.cx - q.cx) * 844.0f;
                dy = (r.cy - q.cy) * 390.0f;
                ri = r.rx * 844.0f;
                rj = q.rx * 844.0f;
                CHECK(dx * dx + dy * dy >= (ri + rj - 0.6f) * (ri + rj - 0.6f));
            }
        }
    }

    /* Over-large insets and tiny windows degrade to a sane on-screen layout instead of negative/empty regions. */
    pc_touch_config_init(&cfg);
    pc_touch_layout_compute(&cfg, 100.0f, 100.0f, 80.0f, 80.0f, 80.0f, 80.0f, &layout);
    CHECK(layout.safe_x0 < layout.safe_x1 && layout.safe_y0 < layout.safe_y1);
    CHECK(layout.region[PC_TOUCH_TARGET_DPAD].present && layout.region[PC_TOUCH_TARGET_CROSS].present);
    pc_touch_layout_compute(&cfg, 0.0f, 100.0f, 0.0f, 0.0f, 0.0f, 0.0f, &layout);
    CHECK(!layout.region[PC_TOUCH_TARGET_DPAD].present);
    pc_touch_layout_compute(NULL, 844.0f, 390.0f, 0.0f, 0.0f, 0.0f, 0.0f, &layout);
    CHECK(layout.region[PC_TOUCH_TARGET_DPAD].present);

    /* Analog layout replaces the d-pad target and mirrors with lefty. */
    pc_touch_config_init(&cfg);
    cfg.layout = PC_TOUCH_LAYOUT_ANALOG;
    pc_touch_layout_compute(&cfg, 844.0f, 390.0f, 59.0f, 0.0f, 59.0f, 21.0f, &layout);
    CHECK(!layout.region[PC_TOUCH_TARGET_DPAD].present && layout.region[PC_TOUCH_TARGET_ANALOG].present);
    CHECK(pc_touch_hit_test(&layout, layout.region[PC_TOUCH_TARGET_ANALOG].cx,
                            layout.region[PC_TOUCH_TARGET_ANALOG].cy) == PC_TOUCH_TARGET_ANALOG);

    pc_touch_config_init(&cfg);
    cfg.lefty = 1;
    pc_touch_layout_compute(&cfg, 844.0f, 390.0f, 59.0f, 0.0f, 59.0f, 21.0f, &layout);
    {
        float mid = (layout.safe_x0 + layout.safe_x1) * 0.5f;
        CHECK(layout.region[PC_TOUCH_TARGET_DPAD].cx > mid);
        CHECK(layout.region[PC_TOUCH_TARGET_CROSS].cx < mid);
        CHECK(layout.region[PC_TOUCH_TARGET_L1].cx < mid);
        CHECK(layout.region[PC_TOUCH_TARGET_R1].cx > mid);
    }
}

static void test_buttons_and_dpad(void) {
    PcTouchConfig cfg;
    PcTouchLayout layout;
    PcTouchPad pad;
    PcTouchSnapshot snap;
    int t;
    uint64_t id = 1;

    pc_touch_config_init(&cfg);
    pc_touch_layout_compute(&cfg, 844.0f, 390.0f, 59.0f, 0.0f, 59.0f, 21.0f, &layout);
    pc_touch_pad_init(&pad, &cfg);
    pc_touch_pad_set_layout(&pad, &layout);

    for (t = PC_TOUCH_TARGET_CROSS; t <= PC_TOUCH_TARGET_SELECT; t++) {
        PcTouchRegion r = layout.region[t];
        uint16_t bit = target_pad_bit(t);
        CHECK(bit != 0);
        pc_touch_pad_finger_down(&pad, id, r.cx, r.cy);
        CHECK(pc_touch_pad_mask(&pad) == bit);
        CHECK(pc_touch_pad_take_press_edges(&pad) == bit);
        pc_touch_pad_finger_up(&pad, id++);
        CHECK(pc_touch_pad_mask(&pad) == 0);
    }

    /* d-pad deadzone, cardinal directions and diagonal (8-way) movement. */
    {
        PcTouchRegion r = layout.region[PC_TOUCH_TARGET_DPAD];
        pc_touch_pad_finger_down(&pad, 50, r.cx, r.cy);
        CHECK(pc_touch_pad_mask(&pad) == 0);
        CHECK((pc_touch_pad_snapshot(&pad, &snap), snap.finger_count == 1));
        pc_touch_pad_finger_motion(&pad, 50, r.cx + r.rx * 0.10f, r.cy);
        CHECK(pc_touch_pad_mask(&pad) == 0);
        pc_touch_pad_finger_motion(&pad, 50, r.cx + r.rx * 0.50f, r.cy);
        CHECK(pc_touch_pad_mask(&pad) == PC_PAD_RIGHT);
        pc_touch_pad_finger_motion(&pad, 50, r.cx + r.rx * 0.55f, r.cy - r.ry * 0.55f);
        CHECK(pc_touch_pad_mask(&pad) == (PC_PAD_RIGHT | PC_PAD_UP));
        pc_touch_pad_finger_motion(&pad, 50, r.cx - r.rx * 0.90f, r.cy);
        CHECK(pc_touch_pad_mask(&pad) == PC_PAD_LEFT);
        pc_touch_pad_finger_motion(&pad, 50, r.cx, r.cy + r.ry * 0.90f);
        CHECK(pc_touch_pad_mask(&pad) == PC_PAD_DOWN);
        pc_touch_pad_snapshot(&pad, &snap);
        CHECK(snap.stick_y > 0.8f && snap.active_targets == PC_TOUCH_TARGET_BIT(PC_TOUCH_TARGET_DPAD));
        pc_touch_pad_finger_up(&pad, 50);
        CHECK(pc_touch_pad_mask(&pad) == 0 && pc_touch_pad_finger_count(&pad) == 0);
    }

    /* Analog layout and configurable deadzone (0 = off, 50 = clamped max). */
    cfg.layout = PC_TOUCH_LAYOUT_ANALOG;
    cfg.deadzone = 50;
    pc_touch_layout_compute(&cfg, 844.0f, 390.0f, 59.0f, 0.0f, 59.0f, 21.0f, &layout);
    pc_touch_pad_init(&pad, &cfg);
    pc_touch_pad_set_layout(&pad, &layout);
    {
        PcTouchRegion r = layout.region[PC_TOUCH_TARGET_ANALOG];
        pc_touch_pad_finger_down(&pad, 60, r.cx + r.rx * 0.40f, r.cy);
        CHECK(pc_touch_pad_mask(&pad) == 0);
        pc_touch_pad_finger_motion(&pad, 60, r.cx + r.rx * 0.70f, r.cy);
        CHECK(pc_touch_pad_mask(&pad) == PC_PAD_RIGHT);
        pc_touch_pad_finger_up(&pad, 60);
        cfg.deadzone = 0;
        pc_touch_layout_compute(&cfg, 844.0f, 390.0f, 59.0f, 0.0f, 59.0f, 21.0f, &layout);
        pc_touch_pad_set_layout(&pad, &layout);
        pc_touch_pad_finger_down(&pad, 61, r.cx + r.rx * 0.05f, r.cy);
        CHECK(pc_touch_pad_mask(&pad) == PC_PAD_RIGHT);
        pc_touch_pad_finger_up(&pad, 61);
    }
}

static void test_multitouch_and_edges(void) {
    PcTouchConfig cfg;
    PcTouchLayout layout;
    PcTouchPad pad;
    PcTouchSnapshot snap;
    PcTouchRegion d, cross, r1;
    uint64_t id;

    pc_touch_config_init(&cfg);
    pc_touch_layout_compute(&cfg, 844.0f, 390.0f, 59.0f, 0.0f, 59.0f, 21.0f, &layout);
    pc_touch_pad_init(&pad, &cfg);
    pc_touch_pad_set_layout(&pad, &layout);
    d = layout.region[PC_TOUCH_TARGET_DPAD];
    cross = layout.region[PC_TOUCH_TARGET_CROSS];
    r1 = layout.region[PC_TOUCH_TARGET_R1];

    /* simultaneous move + fire + shoulder */
    pc_touch_pad_finger_down(&pad, 1, d.cx + d.rx * 0.6f, d.cy);
    pc_touch_pad_finger_down(&pad, 2, cross.cx, cross.cy);
    pc_touch_pad_finger_down(&pad, 3, r1.cx, r1.cy);
    CHECK(pc_touch_pad_mask(&pad) == (PC_PAD_RIGHT | PC_PAD_CROSS | PC_PAD_R1));
    CHECK(pc_touch_pad_finger_count(&pad) == 3);
    pc_touch_pad_snapshot(&pad, &snap);
    CHECK(snap.finger_count == 3);
    CHECK((snap.active_targets & PC_TOUCH_TARGET_BIT(PC_TOUCH_TARGET_CROSS)) != 0);
    /* releasing one leaves the others */
    pc_touch_pad_finger_up(&pad, 2);
    CHECK(pc_touch_pad_mask(&pad) == (PC_PAD_RIGHT | PC_PAD_R1));
    /* unknown ids never change the mask */
    pc_touch_pad_finger_motion(&pad, 99, d.cx, d.cy);
    pc_touch_pad_finger_up(&pad, 99);
    pc_touch_pad_finger_cancel(&pad, 99);
    CHECK(pc_touch_pad_mask(&pad) == (PC_PAD_RIGHT | PC_PAD_R1));
    /* d-pad steering continues while another finger holds R1 */
    pc_touch_pad_finger_motion(&pad, 1, d.cx, d.cy - d.ry * 0.6f);
    CHECK(pc_touch_pad_mask(&pad) == (PC_PAD_UP | PC_PAD_R1));
    /* a touch that starts outside every control is not captured by moving into one */
    pc_touch_pad_finger_down(&pad, 4, 0.50f, 0.50f);
    CHECK(pc_touch_pad_finger_count(&pad) == 2);
    pc_touch_pad_finger_motion(&pad, 4, cross.cx, cross.cy);
    CHECK(pc_touch_pad_mask(&pad) == (PC_PAD_UP | PC_PAD_R1));

    /* sliding far off a face button releases it; sliding back re-presses it */
    pc_touch_pad_finger_down(&pad, 5, cross.cx, cross.cy);
    CHECK((pc_touch_pad_mask(&pad) & PC_PAD_CROSS) != 0);
    pc_touch_pad_finger_motion(&pad, 5, 0.5f, 0.5f);
    CHECK((pc_touch_pad_mask(&pad) & PC_PAD_CROSS) == 0);
    pc_touch_pad_finger_motion(&pad, 5, cross.cx, cross.cy);
    CHECK((pc_touch_pad_mask(&pad) & PC_PAD_CROSS) != 0);
    pc_touch_pad_finger_up(&pad, 5);
    CHECK((pc_touch_pad_mask(&pad) & PC_PAD_CROSS) == 0);

    /* release the early fingers so the remaining checks see only their own presses */
    pc_touch_pad_finger_up(&pad, 1);
    pc_touch_pad_finger_up(&pad, 3);
    CHECK(pc_touch_pad_mask(&pad) == 0);

    /* duplicate down for the same id assigns the new control instead of sticking the old one */
    pc_touch_pad_finger_down(&pad, 6, d.cx + d.rx * 0.6f, d.cy);
    CHECK((pc_touch_pad_mask(&pad) & PC_PAD_RIGHT) != 0);
    pc_touch_pad_finger_down(&pad, 6, cross.cx, cross.cy);
    CHECK((pc_touch_pad_mask(&pad) & PC_PAD_RIGHT) == 0);
    CHECK(pc_touch_pad_mask(&pad) == PC_PAD_CROSS);
    pc_touch_pad_finger_cancel(&pad, 6);
    CHECK((pc_touch_pad_mask(&pad) & PC_PAD_CROSS) == 0);

    /* press edges are consumed once; release_all clears every finger and its mask */
    pc_touch_pad_take_press_edges(&pad);
    pc_touch_pad_finger_down(&pad, 7, cross.cx, cross.cy);
    CHECK(pc_touch_pad_take_press_edges(&pad) == PC_PAD_CROSS);
    CHECK(pc_touch_pad_take_press_edges(&pad) == 0);
    pc_touch_pad_release_all(&pad);
    CHECK(pc_touch_pad_mask(&pad) == 0 && pc_touch_pad_finger_count(&pad) == 0);
    CHECK(pc_touch_pad_take_press_edges(&pad) == 0);

    /* more fingers than slots are ignored without touching the existing mask */
    for (id = 100; id < 100 + PC_TOUCH_MAX_FINGERS + 3; id++) {
        pc_touch_pad_finger_down(&pad, id, cross.cx, cross.cy);
    }
    CHECK(pc_touch_pad_finger_count(&pad) == PC_TOUCH_MAX_FINGERS);
    CHECK(pc_touch_pad_mask(&pad) == PC_PAD_CROSS);
    pc_touch_pad_release_all(&pad);
}

static void test_camera_drag(void) {
    PcTouchConfig cfg;
    PcTouchLayout layout;
    PcTouchPad pad;
    PcTouchSnapshot snap;
    float start_x = 0.50f, start_y = 0.55f;

    pc_touch_config_init(&cfg);
    cfg.camera_drag = 1;
    pc_touch_layout_compute(&cfg, 844.0f, 390.0f, 59.0f, 0.0f, 59.0f, 21.0f, &layout);
    pc_touch_pad_init(&pad, &cfg);
    pc_touch_pad_set_layout(&pad, &layout);
    CHECK(pc_touch_hit_test(&layout, start_x, start_y) == PC_TOUCH_TARGET_NONE);
    {
        float step = (layout.drag_threshold + 8.0f) / 844.0f;
        pc_touch_pad_finger_down(&pad, 1, start_x, start_y);
        pc_touch_pad_snapshot(&pad, &snap);
        CHECK(pc_touch_pad_mask(&pad) == 0);
        CHECK((snap.active_targets & PC_TOUCH_TARGET_BIT(PC_TOUCH_TARGET_CAMERA)) != 0);
        pc_touch_pad_finger_motion(&pad, 1, start_x - step, start_y);
        CHECK(pc_touch_pad_mask(&pad) == PC_PAD_L1);
        pc_touch_pad_finger_motion(&pad, 1, start_x, start_y);
        CHECK(pc_touch_pad_mask(&pad) == 0);
        pc_touch_pad_finger_motion(&pad, 1, start_x + step, start_y);
        CHECK(pc_touch_pad_mask(&pad) == PC_PAD_R1);
        pc_touch_pad_finger_up(&pad, 1);
        CHECK(pc_touch_pad_mask(&pad) == 0);
    }
    /* disabled by default: an empty-area touch is ignored */
    pc_touch_config_init(&cfg);
    pc_touch_layout_compute(&cfg, 844.0f, 390.0f, 59.0f, 0.0f, 59.0f, 21.0f, &layout);
    pc_touch_pad_init(&pad, &cfg);
    pc_touch_pad_set_layout(&pad, &layout);
    pc_touch_pad_finger_down(&pad, 2, start_x, start_y);
    CHECK(pc_touch_pad_finger_count(&pad) == 0 && pc_touch_pad_mask(&pad) == 0);
}

int main(void) {
    test_config_and_layout();
    test_buttons_and_dpad();
    test_multitouch_and_edges();
    test_camera_drag();
    if (failed) {
        printf("touch_probe: FAIL (%d of %d)\n", failed, checks);
        return 1;
    }
    printf("touch_probe: PASS (%d checks)\n", checks);
    return 0;
}
"""


def test_touch_pad_layout_hit_testing_deadzone_multitouch_and_config(tmp_path):
    """issue #29: pure-C touch layout/hit-test/deadzone/multitouch/camera-drag/config clamping."""
    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if cc is None:
        pytest.skip("no C compiler")
    src = tmp_path / "touch_probe.c"
    src.write_text(TOUCH_PROBE)
    exe = tmp_path / "touch_probe"
    r = subprocess.run([cc, "-std=gnu17", "-DVERSION_PC", "-DNON_MATCHING", "-funsigned-char",
                        "-Wall", "-Wextra", "-Werror", "-Iinclude", f"-I{ROOT / 'src/pc/runtime'}",
                        str(src), str(ROOT / "src/pc/runtime/touch_pad.c"), "-o", str(exe)],
                       capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, r.stderr
    p = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
    assert p.returncode == 0, p.stdout + p.stderr
    assert "touch_probe: PASS" in p.stdout


def test_ios_bundle_verifier_requires_file_sharing_keys(tmp_path):
    bundle = tmp_path / f"{APP_NAME}.app"
    bundle.mkdir()
    program = bundle / "pc_game"
    program.write_bytes(fake_macho())
    program.chmod(0o755)
    (bundle / "PkgInfo").write_bytes(b"APPL????")
    info = ios_app.make_info_plist(APP_NAME, APP_ID, "1.0", "16.0", "simulator")
    info["UIFileSharingEnabled"] = False
    (bundle / "Info.plist").write_bytes(plistlib.dumps(info))
    with pytest.raises(ios_app.BuildError, match="UIFileSharingEnabled"):
        ios_app.verify_bundle(bundle)
