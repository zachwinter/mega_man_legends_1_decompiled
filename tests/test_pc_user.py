"""Player config/path tests use temporary homes and synthetic text, never a disc.

The small integration tests use the user's read-only disc when a built game is available.
"""
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile
import time

import pytest

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = ROOT / "build/pc/pc_game"
LAUNCHER_DEMO = ROOT / "build/pc/pc_launcher_demo"
CHD = ROOT / "disks/us/MEGAMAN_LEGENDS.chd"
APP_NAME = re.search(r'#define PC_APP_NAME "([^"]+)"', (ROOT / "src/pc/sdl/app_identity.h").read_text()).group(1)
MACOS_APP_DIR = Path("Library/Application Support") / f"{APP_NAME} PC"


def run(args, **kwargs):
    return subprocess.run([str(a) for a in args], capture_output=True, text=True, timeout=30, **kwargs)


@pytest.mark.skipif(not LAUNCHER_DEMO.is_file(), reason="build pc_launcher_demo first")
def test_launcher_demo_warns_about_invalid_scale(tmp_path):
    p = run([LAUNCHER_DEMO, "--test"], env={**os.environ, "TMPDIR": str(tmp_path)})
    assert p.returncode == 0, p.stdout + p.stderr
    prefix = f"pc_game: config {tmp_path}/launcher-"
    suffix = "/settings.ini:3: invalid scale; using default"
    assert any(line.startswith(prefix) and line.endswith(suffix) for line in p.stderr.splitlines()), p.stderr


@pytest.fixture(scope="module")
def parser(tmp_path_factory):
    work = tmp_path_factory.mktemp("player-parser")
    source = work / "probe.c"
    source.write_text(r'''
#include "user_config.h"
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

int pc_user_renderer_available(const char *name) {
    return strcmp(name, "auto") == 0 || strcmp(name, "software") == 0;
}

int main(int argc, char **argv) {
    PcUserPaths paths;
    PcUserConfig config;
    char err[512];
    int i, created;
    const char *platform_name = getenv("MML_TEST_PLATFORM");
    PcUserPlatform platform = PC_USER_PLATFORM_NATIVE;
    if (platform_name != NULL && strcmp(platform_name, "xdg") == 0) platform = PC_USER_PLATFORM_XDG;
    if (platform_name != NULL && strcmp(platform_name, "macos") == 0) platform = PC_USER_PLATFORM_MACOS;
    if (platform_name != NULL && strcmp(platform_name, "ios") == 0) platform = PC_USER_PLATFORM_IOS;
    if (pc_user_paths_for(platform, &paths, err, sizeof(err)) != 0) {
        fprintf(stderr, "%s\n", err); return 2;
    }
    printf("config=%s\ndata=%s\ncard=%s\ncard2_default=%s\n", paths.config, paths.data, paths.card1, paths.card2);
    if (argc > 1 && strcmp(argv[1], "paths") == 0) return 0;
    if (argc > 1 && strcmp(argv[1], "roots") == 0) {
        printf("documents=%s\napp_support=%s\n", paths.documents, paths.app_support);
        return 0;
    }
    if (pc_user_config_load(paths.config, &config, &created, err, sizeof(err)) != 0) {
        fprintf(stderr, "%s\n", err); return 2;
    }
    if (argc > 1) {
        if (strcmp(argv[1], "edit") == 0 || strcmp(argv[1], "fail") == 0) {
            config.volume = 37;
            config.mute = 1;
            strcpy(config.renderer, "software");
            config.filter = PC_USER_FILTER_LINEAR;
            config.fit = PC_USER_FIT_INTEGER;
            config.card2 = 1;
            config.skip = 1;
            strcpy(config.card1, argv[2]);
            strcpy(config.card2_path, argv[3]);
            strcpy(config.disc, argv[4]);
        }
        if (strcmp(argv[1], "touchedit") == 0) {
            config.touch_enabled = 0;
            config.touch_opacity = 80;
            config.touch_scale = 125;
            strcpy(config.touch_layout, "rotary");
            config.touch_deadzone = 35;
            config.touch_lefty = 1;
            config.touch_camera_drag = 1;
            config.touch_haptic = 0;
            config.touch_rotary_gain = 150;
            config.touch_rotary_threshold = 45;
            config.touch_rotary_hysteresis = 12;
            config.touch_rotary_deadzone = 3;
            config.touch_rotary_activation = 40;
            config.touch_rotary_invert = 1;
            strcpy(config.touch_rotary_camera, "pulse");
            config.touch_rotary_pulse_period = 10;
            config.touch_rotary_pulse_duty = 30;
        }
        if (strcmp(argv[1], "motiontouchedit") == 0) {
            config.motion_enabled = 1;
            strcpy(config.motion_mode, "both");
            strcpy(config.motion_camera_source, "twist");
            config.motion_tilt_sensitivity = 150;
            config.motion_tilt_full_scale = 40;
            config.motion_tilt_deadzone = 12;
            config.motion_tilt_hysteresis = 5;
            config.motion_invert_x = 1;
            config.motion_invert_y = 1;
            config.motion_smoothing_ms = 120;
            config.motion_rotation_full_scale = 200;
            config.motion_camera_sensitivity = 130;
            config.motion_camera_threshold = 45;
            config.motion_camera_hysteresis = 15;
            config.motion_camera_pulse = 1;
            config.motion_camera_pulse_period = 12;
            config.motion_camera_pulse_duty = 40;
            config.motion_recenter_on_start = 0;
            config.motion_debug = 1;
            config.motion_debug_interval = 15;
            config.motion_gesture_hold_ms = 120;
            strcpy(config.motion_lift_button, "triangle");
            config.motion_lift_threshold = 50;
            config.motion_lift_confirm_frames = 3;
            config.motion_lift_cooldown_ms = 500;
            strcpy(config.motion_shake_button, "circle");
            config.motion_shake_threshold = 80;
            config.motion_shake_window_ms = 240;
            config.motion_shake_cooldown_ms = 600;
            strcpy(config.motion_twist_button, "square");
            config.motion_twist_threshold = 120;
            config.motion_twist_cooldown_ms = 700;
            strcpy(config.motion_flick_button, "l1");
            config.motion_flick_threshold = 240;
            config.motion_flick_cooldown_ms = 450;
        }
        if (strcmp(argv[1], "fail") == 0) {
            const struct rlimit limit = {8, 8};
            if (signal(SIGXFSZ, SIG_IGN) == SIG_ERR || setrlimit(RLIMIT_FSIZE, &limit) != 0) return 3;
        }
        if (strcmp(argv[1], "recent") == 0) {
            for (i = 2; i < argc; i++) pc_user_config_add_recent(&config, argv[i]);
        }
        if (pc_user_config_save(paths.config, &config, err, sizeof(err)) != 0) {
            fprintf(stderr, "%s\n", err); return 4;
        }
    }
    printf("created=%d\n", created);
    printf("disc=%s\nscale=%d\nfullscreen=%d\nlatency=%d\n", config.disc, config.scale, config.fullscreen, config.audio_latency);
    printf("monitor=%d\nfilter=%d\nfit=%d\nrenderer=%s\nvolume=%d\nmute=%d\n",
           config.monitor, config.filter, config.fit, config.renderer, config.volume, config.mute);
    printf("card1=%s\ncard2=%d\ncard2_path=%s\nskip=%d\n", config.card1, config.card2, config.card2_path, config.skip);
    printf("touch.enabled=%d\ntouch.opacity=%d\ntouch.scale=%d\ntouch.layout=%s\n",
           config.touch_enabled, config.touch_opacity, config.touch_scale, config.touch_layout);
    printf("touch.deadzone=%d\ntouch.lefty=%d\ntouch.camera_drag=%d\ntouch.haptic=%d\n",
           config.touch_deadzone, config.touch_lefty, config.touch_camera_drag, config.touch_haptic);
    printf("touch.rotary_gain=%d\ntouch.rotary_threshold=%d\ntouch.rotary_hysteresis=%d\ntouch.rotary_deadzone=%d\n",
           config.touch_rotary_gain, config.touch_rotary_threshold, config.touch_rotary_hysteresis,
           config.touch_rotary_deadzone);
    printf("touch.rotary_activation=%d\ntouch.rotary_invert=%d\ntouch.rotary_camera=%s\n",
           config.touch_rotary_activation, config.touch_rotary_invert, config.touch_rotary_camera);
    printf("touch.rotary_pulse_period=%d\ntouch.rotary_pulse_duty=%d\n",
           config.touch_rotary_pulse_period, config.touch_rotary_pulse_duty);
    printf("motion.enabled=%d\nmotion.mode=%s\nmotion.camera_source=%s\n",
           config.motion_enabled, config.motion_mode, config.motion_camera_source);
    printf("motion.tilt=%d/%d/%d/%d\ninvert=%d/%d\nsmoothing=%d\nrotation=%d\n",
           config.motion_tilt_sensitivity, config.motion_tilt_full_scale, config.motion_tilt_deadzone,
           config.motion_tilt_hysteresis, config.motion_invert_x, config.motion_invert_y,
           config.motion_smoothing_ms, config.motion_rotation_full_scale);
    printf("motion.camera=%d/%d/%d/%d/%d/%d\n",
           config.motion_camera_sensitivity, config.motion_camera_threshold, config.motion_camera_hysteresis,
           config.motion_camera_pulse, config.motion_camera_pulse_period, config.motion_camera_pulse_duty);
    printf("motion.misc=%d/%d/%d/%d\n", config.motion_recenter_on_start, config.motion_debug,
           config.motion_debug_interval, config.motion_gesture_hold_ms);
    printf("motion.lift=%s/%d/%d/%d\n", config.motion_lift_button, config.motion_lift_threshold,
           config.motion_lift_confirm_frames, config.motion_lift_cooldown_ms);
    printf("motion.shake=%s/%d/%d/%d\n", config.motion_shake_button, config.motion_shake_threshold,
           config.motion_shake_window_ms, config.motion_shake_cooldown_ms);
    printf("motion.twist=%s/%d/%d\n", config.motion_twist_button, config.motion_twist_threshold,
           config.motion_twist_cooldown_ms);
    printf("motion.flick=%s/%d/%d\n", config.motion_flick_button, config.motion_flick_threshold,
           config.motion_flick_cooldown_ms);
    for (i = 0; i < PC_USER_RECENT_MAX; i++) printf("recent%d=%s\n", i + 1, config.recent[i]);
    for (i = 0; i < PC_USER_BUTTONS; i++) {
        printf("key.%s=%s\npad.%s=%s\n", pc_user_button_name(i), config.keyboard[i], pc_user_button_name(i), config.gamepad[i]);
    }
    return 0;
}
''')
    program = work / "probe"
    p = run(["gcc", "-std=c17", "-Wall", "-Wextra", "-Werror", "-Isrc/pc/game", source,
             "src/pc/game/user_config.c", "src/pc/game/user_paths.c", "-o", program], cwd=ROOT)
    assert p.returncode == 0, p.stderr
    return program


@pytest.fixture
def player_env(tmp_path):
    return {**os.environ, "HOME": str(tmp_path / "home"), "XDG_CONFIG_HOME": str(tmp_path / "config"),
            "XDG_DATA_HOME": str(tmp_path / "data"), "SDL_VIDEO_DRIVER": "dummy", "SDL_AUDIO_DRIVER": "dummy"}


def settings(env, text):
    path = Path(env["XDG_CONFIG_HOME"]) / "mml-pc/config.ini"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)
    return path


def macos_env(player_env, platform="macos"):
    env = {**player_env, "MML_TEST_PLATFORM": platform}
    env.pop("XDG_CONFIG_HOME", None)
    env.pop("XDG_DATA_HOME", None)
    return env


def macos_dir(env):
    return Path(env["HOME"]) / MACOS_APP_DIR


def parsed(parser, env):
    p = run([parser], env=env)
    assert p.returncode == 0, p.stderr
    return dict(line.split("=", 1) for line in p.stdout.splitlines()), p.stderr


def test_xdg_resolution_has_no_side_effects(parser, player_env, tmp_path):
    p = run([parser, "paths"], env=player_env, cwd=tmp_path)
    assert p.returncode == 0
    values = dict(line.split("=", 1) for line in p.stdout.splitlines())
    assert values == {"config": f"{tmp_path}/config/mml-pc/config.ini", "data": f"{tmp_path}/data/mml-pc",
                      "card": f"{tmp_path}/data/mml-pc/card1.mcd", "card2_default": f"{tmp_path}/data/mml-pc/card2.mcd"}
    assert not list(tmp_path.iterdir())


@pytest.mark.parametrize("xdg", ["", "relative/path"])
def test_home_fallback_and_first_use(parser, player_env, xdg):
    player_env.update(MML_TEST_PLATFORM="xdg", XDG_CONFIG_HOME=xdg, XDG_DATA_HOME=xdg)
    got, warnings = parsed(parser, player_env)
    assert got["config"] == player_env["HOME"] + "/.config/mml-pc/config.ini"
    assert got["card"] == player_env["HOME"] + "/.local/share/mml-pc/card1.mcd"
    assert got["scale"] == "2" and got["fullscreen"] == got["latency"] == "0" and not warnings
    assert got["monitor"] == got["filter"] == got["fit"] == got["mute"] == got["card2"] == got["skip"] == "0"
    assert got["volume"] == "100" and got["renderer"] == "auto"
    assert got["card1"] == got["card2_path"] == ""
    assert all(got[f"recent{i}"] == "" for i in range(1, 9))
    assert got["created"] == "1"
    template = Path(got["config"])
    before = template.read_bytes()
    assert run([parser, "save"], env=player_env).returncode == 0
    again, _ = parsed(parser, player_env)
    assert template.read_bytes() == before and again["created"] == "0"
    assert not Path(got["card"]).exists()  # card creation belongs to the validated game startup


def test_absolute_xdg_does_not_require_home(parser, player_env):
    player_env.pop("HOME")
    assert run([parser, "paths"], env=player_env).returncode == 0


def test_missing_or_relative_home_without_xdg_is_an_error(parser, player_env):
    player_env.update(MML_TEST_PLATFORM="xdg", HOME="relative", XDG_CONFIG_HOME="", XDG_DATA_HOME="")
    p = run([parser], env=player_env)
    assert p.returncode == 2 and "absolute HOME" in p.stderr


def test_long_paths_fail_without_truncation(parser, player_env):
    player_env["XDG_CONFIG_HOME"] = "/" + "x" * 4095
    assert run([parser], env=player_env).returncode == 2


def test_native_platform_default_paths(parser, player_env):
    """The compiled-in platform default: Application Support on macOS, XDG elsewhere."""
    env = macos_env(player_env)
    del env["MML_TEST_PLATFORM"]  # use PC_USER_PLATFORM_NATIVE
    p = run([parser, "paths"], env=env, cwd=Path(player_env["HOME"]).parent)
    assert p.returncode == 0, p.stderr
    values = dict(line.split("=", 1) for line in p.stdout.splitlines())
    if sys.platform == "darwin":
        base = Path(player_env["HOME"]) / MACOS_APP_DIR
    else:
        base = Path(player_env["HOME"]) / ".config/mml-pc"
        data = Path(player_env["HOME"]) / ".local/share/mml-pc"
    if sys.platform == "darwin":
        assert values == {"config": f"{base}/config.ini", "data": f"{base}",
                          "card": f"{base}/card1.mcd", "card2_default": f"{base}/card2.mcd"}
    else:
        assert values == {"config": f"{base}/config.ini", "data": f"{data}",
                          "card": f"{data}/card1.mcd", "card2_default": f"{data}/card2.mcd"}
    assert not Path(player_env["HOME"]).exists()


def test_macos_paths_resolve_under_application_support(parser, player_env, tmp_path):
    env = macos_env(player_env)
    p = run([parser, "paths"], env=env, cwd=tmp_path)
    assert p.returncode == 0, p.stderr
    values = dict(line.split("=", 1) for line in p.stdout.splitlines())
    base = f"{player_env['HOME']}/Library/Application Support/{APP_NAME} PC"
    assert values == {"config": f"{base}/config.ini", "data": base,
                      "card": f"{base}/card1.mcd", "card2_default": f"{base}/card2.mcd"}
    assert not list(tmp_path.iterdir())


@pytest.mark.parametrize("xdg", ["", "relative/path"])
def test_macos_first_use_creates_config_and_resolves_relative_paths(parser, player_env, tmp_path, xdg):
    """Fresh macOS run makes the Application Support folder and config; relative disc/card paths stay beside it.
    Empty or relative XDG values do not redirect macOS away from the native location."""
    env = {**macos_env(player_env), "XDG_CONFIG_HOME": xdg, "XDG_DATA_HOME": xdg}
    p = run([parser], env=env, cwd=tmp_path)
    assert p.returncode == 0, p.stderr
    got = dict(line.split("=", 1) for line in p.stdout.splitlines())
    path = macos_dir(env) / "config.ini"
    assert got["config"] == str(path) and got["card"] == str(path.parent / "card1.mcd")
    assert got["created"] == "1" and got["scale"] == "2" and path.is_file()
    assert path.parent.is_dir() and not (path.parent / "card1.mcd").exists()
    before = path.read_bytes()
    assert run([parser, "save"], env=env, cwd=tmp_path).returncode == 0
    assert path.read_bytes() == before and parsed(parser, env)[0]["created"] == "0"

    path.write_text(f"disc=images/my disc.chd\n[cards]\ncard1=\"saves/my card.mcd\"\n"
                    f"card2_path=saves/card two.mcd\n")
    got, warnings = parsed(parser, env)
    assert not warnings
    assert got["disc"] == str(path.parent / "images/my disc.chd")
    assert got["card1"] == str(path.parent / "saves/my card.mcd")
    assert got["card2_path"] == str(path.parent / "saves/card two.mcd")


def test_macos_xdg_environment_overrides(parser, player_env, tmp_path):
    env = {**macos_env(player_env),
           "XDG_CONFIG_HOME": str(tmp_path / "xdg-config"),
           "XDG_DATA_HOME": str(tmp_path / "xdg-data")}
    p = run([parser, "paths"], env=env, cwd=tmp_path)
    assert p.returncode == 0, p.stderr
    values = dict(line.split("=", 1) for line in p.stdout.splitlines())
    assert values == {"config": f"{tmp_path}/xdg-config/mml-pc/config.ini",
                      "data": f"{tmp_path}/xdg-data/mml-pc",
                      "card": f"{tmp_path}/xdg-data/mml-pc/card1.mcd",
                      "card2_default": f"{tmp_path}/xdg-data/mml-pc/card2.mcd"}


def test_macos_xdg_data_override_is_independent(parser, player_env, tmp_path):
    env = {**macos_env(player_env), "XDG_DATA_HOME": str(tmp_path / "cards-only")}
    p = run([parser, "paths"], env=env, cwd=tmp_path)
    assert p.returncode == 0, p.stderr
    values = dict(line.split("=", 1) for line in p.stdout.splitlines())
    base = f"{player_env['HOME']}/Library/Application Support/{APP_NAME} PC"
    assert values == {"config": f"{base}/config.ini", "data": f"{tmp_path}/cards-only/mml-pc",
                      "card": f"{tmp_path}/cards-only/mml-pc/card1.mcd",
                      "card2_default": f"{tmp_path}/cards-only/mml-pc/card2.mcd"}


@pytest.mark.parametrize("home", [None, "relative"])
def test_macos_missing_or_relative_home_without_xdg_is_an_error(parser, player_env, home):
    env = macos_env(player_env)
    if home is None:
        env.pop("HOME")
    else:
        env["HOME"] = home
    p = run([parser], env=env)
    assert p.returncode == 2 and "absolute HOME" in p.stderr and "Application Support" in p.stderr


def test_macos_long_paths_fail_without_truncation(parser, player_env):
    env = {**macos_env(player_env), "HOME": "/" + "x" * 4080}
    p = run([parser], env=env)
    assert p.returncode == 2 and "shorter than" in p.stderr


def ios_env(player_env, home):
    env = {**player_env, "MML_TEST_PLATFORM": "ios", "HOME": str(home)}
    return env


def test_ios_paths_use_container_documents_and_ignore_xdg(parser, player_env, tmp_path):
    """iOS paths stay inside the app container under Documents/Mega Man Legends PC; absolute XDG overrides are ignored."""
    home = tmp_path / "Containers/Data/Application/ABCDEF"
    env = {**ios_env(player_env, home),
           "XDG_CONFIG_HOME": str(tmp_path / "outside-config"),
           "XDG_DATA_HOME": str(tmp_path / "outside-data")}
    p = run([parser, "paths"], env=env, cwd=tmp_path)
    assert p.returncode == 0, p.stderr
    base = home / "Documents" / f"{APP_NAME} PC"
    values = dict(line.split("=", 1) for line in p.stdout.splitlines())
    assert values == {"config": f"{base}/config.ini", "data": str(base),
                      "card": f"{base}/card1.mcd", "card2_default": f"{base}/card2.mcd"}
    assert not home.exists() and not (tmp_path / "outside-config").exists() and not (tmp_path / "outside-data").exists()
    p = run([parser, "roots"], env=env, cwd=tmp_path)
    assert p.returncode == 0, p.stderr
    roots = dict(line.split("=", 1) for line in p.stdout.splitlines())
    assert roots["documents"] == f"{home}/Documents"
    assert roots["app_support"] == f"{home}/Library/Application Support/{APP_NAME} PC"


def test_ios_first_use_creates_config_in_container_and_persists(parser, player_env, tmp_path):
    home = tmp_path / "Containers/Data/Application/ABCDEF"
    env = ios_env(player_env, home)
    p = run([parser], env=env, cwd=tmp_path)
    assert p.returncode == 0, p.stderr
    got = dict(line.split("=", 1) for line in p.stdout.splitlines())
    base = home / "Documents" / f"{APP_NAME} PC"
    path = base / "config.ini"
    assert got["config"] == str(path) and got["card"] == str(base / "card1.mcd")
    assert got["created"] == "1" and path.is_file()
    assert not (home / "Library").exists() and not (base / "card1.mcd").exists()
    before = path.read_bytes()
    again, warnings = parsed(parser, env)
    assert not warnings and again["created"] == "0" and path.read_bytes() == before
    path.write_text('disc=discs/MML.chd\n[cards]\ncard1="saves/my card.mcd"\n')
    got, warnings = parsed(parser, env)
    assert not warnings
    assert got["disc"] == str(base / "discs/MML.chd")
    assert got["card1"] == str(base / "saves/my card.mcd")


def test_ios_missing_or_relative_home_is_an_error(parser, player_env):
    for home in (None, "relative/path"):
        env = ios_env(player_env, home if home is not None else "/unused")
        if home is None:
            env.pop("HOME")
        p = run([parser], env=env)
        assert p.returncode == 2 and "iOS player paths" in p.stderr and "Documents" in p.stderr


def test_ios_long_paths_fail_without_truncation(parser, player_env):
    env = ios_env(player_env, "/" + "x" * 4080)
    p = run([parser], env=env)
    assert p.returncode == 2 and "shorter than" in p.stderr


def test_settings_whitespace_relative_disc_and_all_buttons(parser, player_env):
    names = "select l3 r3 start up right down left l2 r2 l1 r1 triangle circle cross square".split()
    path = settings(player_env, " ; comment\r\n[game]\r\n disc = images/my disc.chd \r\nscale=8\nfullscreen=true\naudio_latency=180\n"
                    "[keyboard]\n" + "".join(f"{n}=Space\n" for n in names) +
                    "[gamepad]\n" + "".join(f"{n}=south\n" for n in names))
    got, warnings = parsed(parser, player_env)
    assert not warnings
    assert got["disc"] == str(path.parent / "images/my disc.chd")
    assert (got["scale"], got["fullscreen"], got["latency"]) == ("8", "1", "180")
    assert all(got[f"key.{n}"] == "Space" and got[f"pad.{n}"] == "south" for n in names)


def test_touch_settings_defaults_parse_save_and_validation(parser, player_env):
    """issues #29/#32: [touch] keys parse, clamp via the same invalid-value rules and persist through save."""
    got, warnings = parsed(parser, player_env)
    assert not warnings
    assert (got["touch.enabled"], got["touch.opacity"], got["touch.scale"]) == ("1", "55", "100")
    assert got["touch.layout"] == "dpad"
    assert (got["touch.deadzone"], got["touch.lefty"], got["touch.camera_drag"], got["touch.haptic"]) == ("20", "0", "0", "1")
    assert (got["touch.rotary_gain"], got["touch.rotary_threshold"], got["touch.rotary_hysteresis"],
            got["touch.rotary_deadzone"]) == ("100", "30", "8", "1")
    assert (got["touch.rotary_activation"], got["touch.rotary_invert"], got["touch.rotary_camera"]) == ("35", "0", "hold")
    assert (got["touch.rotary_pulse_period"], got["touch.rotary_pulse_duty"]) == ("8", "50")

    settings(player_env, "[touch]\nenabled=0\nopacity=80\nscale=125\nlayout=rotary\n"
                        "deadzone=35\nlefty=1\ncamera_drag=1\nhaptic=0\n"
                        "rotary_gain=150\nrotary_threshold=45\nrotary_hysteresis=12\nrotary_deadzone=3\n"
                        "rotary_activation=40\nrotary_invert=1\nrotary_camera=pulse\n"
                        "rotary_pulse_period=10\nrotary_pulse_duty=30\n")
    got, warnings = parsed(parser, player_env)
    assert not warnings
    assert (got["touch.enabled"], got["touch.opacity"], got["touch.scale"]) == ("0", "80", "125")
    assert got["touch.layout"] == "rotary"
    assert (got["touch.deadzone"], got["touch.lefty"], got["touch.camera_drag"], got["touch.haptic"]) == ("35", "1", "1", "0")
    assert (got["touch.rotary_gain"], got["touch.rotary_threshold"], got["touch.rotary_hysteresis"],
            got["touch.rotary_deadzone"]) == ("150", "45", "12", "3")
    assert (got["touch.rotary_activation"], got["touch.rotary_invert"], got["touch.rotary_camera"]) == ("40", "1", "pulse")
    assert (got["touch.rotary_pulse_period"], got["touch.rotary_pulse_duty"]) == ("10", "30")

    settings(player_env, "[touch]\nopacity=0\nscale=999\nlayout=keyboard\ndeadzone=-1\nlefty=2\n"
                        "rotary_gain=24\nrotary_threshold=181\nrotary_hysteresis=91\nrotary_deadzone=46\n"
                        "rotary_activation=101\nrotary_invert=2\nrotary_camera=camera\n"
                        "rotary_pulse_period=1\nrotary_pulse_duty=4\n")
    got, warnings = parsed(parser, player_env)
    assert (got["touch.opacity"], got["touch.scale"], got["touch.layout"], got["touch.deadzone"], got["touch.lefty"]) == (
        "55", "100", "dpad", "20", "0")
    assert (got["touch.rotary_gain"], got["touch.rotary_threshold"], got["touch.rotary_hysteresis"],
            got["touch.rotary_deadzone"]) == ("100", "30", "8", "1")
    assert (got["touch.rotary_activation"], got["touch.rotary_invert"], got["touch.rotary_camera"]) == ("35", "0", "hold")
    assert (got["touch.rotary_pulse_period"], got["touch.rotary_pulse_duty"]) == ("8", "50")
    assert len(warnings.splitlines()) == 14
    assert all("invalid" in line for line in warnings.splitlines())

    settings(player_env, "")
    p = run([parser, "touchedit"], env=player_env)
    assert p.returncode == 0, p.stderr
    got, warnings = parsed(parser, player_env)
    assert not warnings
    assert (got["touch.enabled"], got["touch.opacity"], got["touch.scale"], got["touch.layout"]) == ("0", "80", "125", "rotary")
    assert (got["touch.deadzone"], got["touch.lefty"], got["touch.camera_drag"], got["touch.haptic"]) == ("35", "1", "1", "0")
    assert (got["touch.rotary_gain"], got["touch.rotary_threshold"], got["touch.rotary_hysteresis"],
            got["touch.rotary_deadzone"]) == ("150", "45", "12", "3")
    assert (got["touch.rotary_activation"], got["touch.rotary_invert"], got["touch.rotary_camera"]) == ("40", "1", "pulse")
    assert (got["touch.rotary_pulse_period"], got["touch.rotary_pulse_duty"]) == ("10", "30")
    path = Path(player_env["XDG_CONFIG_HOME"]) / "mml-pc/config.ini"
    saved = path.read_text()
    assert "enabled=0" in saved and "layout=rotary" in saved and "camera_drag=1" in saved
    assert "rotary_camera=pulse" in saved and "rotary_threshold=45" in saved and "rotary_invert=1" in saved


def test_motion_settings_defaults_parse_save_and_validation(parser, player_env):
    """issue #33: [motion] defaults off, keys parse/clamp, persist through save and validate buttons/modes."""
    got, warnings = parsed(parser, player_env)
    assert not warnings
    assert (got["motion.enabled"], got["motion.mode"], got["motion.camera_source"]) == ("0", "off", "roll")
    assert got["motion.tilt"] == "100/30/8/3"
    assert got["invert"] == "0/0" and got["smoothing"] == "60" and got["rotation"] == "120"
    assert got["motion.camera"] == "100/35/10/0/8/50"
    assert got["motion.misc"] == "1/0/30/90"
    assert got["motion.lift"] == "cross/35/2/350"
    assert got["motion.shake"] == "none/60/180/400"
    assert got["motion.twist"] == "none/90/400"
    assert got["motion.flick"] == "none/180/300"

    settings(player_env, "[motion]\nenabled=1\nmode=both\ncamera_source=twist\n"
                        "tilt_sensitivity=150\ntilt_full_scale=40\ntilt_deadzone=12\ntilt_hysteresis=5\n"
                        "invert_x=1\ninvert_y=1\nsmoothing_ms=120\nrotation_full_scale=200\n"
                        "camera_sensitivity=130\ncamera_threshold=45\ncamera_hysteresis=15\n"
                        "camera_pulse=1\ncamera_pulse_period=12\ncamera_pulse_duty=40\n"
                        "recenter_on_start=0\ndebug=1\ndebug_interval=15\ngesture_hold_ms=120\n"
                        "lift_button=triangle\nlift_threshold=50\nlift_confirm_frames=3\nlift_cooldown_ms=500\n"
                        "shake_button=circle\nshake_threshold=80\nshake_window_ms=240\nshake_cooldown_ms=600\n"
                        "twist_button=square\ntwist_threshold=120\ntwist_cooldown_ms=700\n"
                        "flick_button=l1\nflick_threshold=240\nflick_cooldown_ms=450\n")
    got, warnings = parsed(parser, player_env)
    assert not warnings
    assert (got["motion.enabled"], got["motion.mode"], got["motion.camera_source"]) == ("1", "both", "twist")
    assert got["motion.tilt"] == "150/40/12/5" and got["invert"] == "1/1"
    assert got["smoothing"] == "120" and got["rotation"] == "200"
    assert got["motion.camera"] == "130/45/15/1/12/40"
    assert got["motion.misc"] == "0/1/15/120"
    assert got["motion.lift"] == "triangle/50/3/500"
    assert got["motion.shake"] == "circle/80/240/600"
    assert got["motion.twist"] == "square/120/700"
    assert got["motion.flick"] == "l1/240/450"

    settings(player_env, "[motion]\nenabled=2\nmode=spin\ncamera_source=flick\ntilt_sensitivity=24\n"
                        "tilt_full_scale=81\ntilt_deadzone=46\ntilt_hysteresis=31\ninvert_x=2\ninvert_y=-1\n"
                        "smoothing_ms=501\nrotation_full_scale=721\ncamera_sensitivity=25x\n"
                        "camera_threshold=4\ncamera_hysteresis=51\ncamera_pulse=2\ncamera_pulse_period=1\n"
                        "camera_pulse_duty=4\nrecenter_on_start=3\ndebug=2\ndebug_interval=0\n"
                        "gesture_hold_ms=19\nlift_button=select+start\nlift_threshold=9\n"
                        "lift_confirm_frames=11\nlift_cooldown_ms=49\nshake_button=jump\n"
                        "shake_threshold=151\nshake_window_ms=29\nshake_cooldown_ms=2001\n"
                        "twist_button=none\ntwist_threshold=14\ntwist_cooldown_ms=49\n"
                        "flick_button=run\nflick_threshold=29\nflick_cooldown_ms=2001\n")
    got, warnings = parsed(parser, player_env)
    assert (got["motion.enabled"], got["motion.mode"], got["motion.camera_source"]) == ("0", "off", "roll")
    assert got["motion.tilt"] == "100/30/8/3" and got["invert"] == "0/0"
    assert got["smoothing"] == "60" and got["rotation"] == "120"
    assert got["motion.camera"] == "100/35/10/0/8/50"
    assert got["motion.misc"] == "1/0/30/90"
    assert got["motion.lift"] == "cross/35/2/350"
    assert got["motion.shake"] == "none/60/180/400"
    assert got["motion.twist"] == "none/90/400"
    assert got["motion.flick"] == "none/180/300"
    assert len(warnings.splitlines()) == 34

    settings(player_env, "")
    p = run([parser, "motiontouchedit"], env=player_env)
    assert p.returncode == 0, p.stderr
    got, warnings = parsed(parser, player_env)
    assert not warnings
    assert (got["motion.enabled"], got["motion.mode"], got["motion.camera_source"]) == ("1", "both", "twist")
    assert got["motion.tilt"] == "150/40/12/5" and got["invert"] == "1/1"
    assert got["smoothing"] == "120" and got["rotation"] == "200"
    assert got["motion.camera"] == "130/45/15/1/12/40"
    assert got["motion.misc"] == "0/1/15/120"
    assert got["motion.lift"] == "triangle/50/3/500"
    assert got["motion.shake"] == "circle/80/240/600"
    assert got["motion.twist"] == "square/120/700"
    assert got["motion.flick"] == "l1/240/450"
    saved = (Path(player_env["XDG_CONFIG_HOME"]) / "mml-pc/config.ini").read_text()
    assert "[motion]" in saved
    for needle in ("motion_enabled", "enabled=1", "mode=both", "camera_source=twist", "lift_button=triangle",
                   "shake_button=circle", "twist_button=square", "flick_button=l1", "tilt_deadzone=12",
                   "camera_threshold=45", "debug=1"):
        if needle == "motion_enabled":
            assert "motion_enabled" not in saved
        else:
            assert needle in saved, needle


@pytest.mark.parametrize("key,value,field,default", [
    ("scale", "0", "scale", "2"), ("scale", "9", "scale", "2"), ("scale", "2junk", "scale", "2"),
    ("scale", "99999999999999999999999", "scale", "2"), ("fullscreen", "yes", "fullscreen", "0"),
    ("audio_latency", "19", "latency", "0"), ("audio_latency", "181", "latency", "0"),
    ("audio_latency", "-20", "latency", "0"), ("disc", "", "disc", "")])
def test_invalid_values_warn_once_and_default(parser, player_env, key, value, field, default):
    settings(player_env, f"{key}={value}\n")
    got, warnings = parsed(parser, player_env)
    assert got[field] == default
    assert len(warnings.splitlines()) == 1 and f"invalid {key}; using default" in warnings


def test_bad_duplicate_resets_to_default(parser, player_env):
    settings(player_env, "scale=4\nscale=bad\nfullscreen=1\nfullscreen=bad\naudio_latency=20\naudio_latency=bad\n")
    got, warnings = parsed(parser, player_env)
    assert (got["scale"], got["fullscreen"], got["latency"]) == ("2", "0", "0")
    assert len(warnings.splitlines()) == 3


@pytest.mark.parametrize("section,key,value,default", [
    ("display", "monitor", "-1", "0"), ("display", "monitor", "2147483648", "0"),
    ("display", "filter", "cubic", "0"), ("display", "fit", "crop", "0"),
    ("display", "renderer", "missing", "auto"), ("audio", "volume", "101", "100"),
    ("audio", "volume", "-1", "100"), ("audio", "mute", "true", "0"),
    ("cards", "card1", '"unterminated', ""), ("cards", "card2", "2", "0"),
    ("cards", "card2_path", r'"bad\q"', ""), ("launcher", "skip", "2", "0"),
    *[("launcher", f"recent{i}", '"unterminated', "") for i in range(1, 9)],
])
def test_invalid_launcher_values(parser, player_env, section, key, value, default):
    settings(player_env, f"[{section}]\n{key}={value}\n")
    got, warnings = parsed(parser, player_env)
    assert got[key] == default
    assert len(warnings.splitlines()) == 1 and f"invalid {key}; using default" in warnings


def test_save_preserves_crlf_unknown_lines_and_shadowed_values(parser, player_env):
    path = settings(player_env, "")
    source = (b" ; heading\r\n[game]\r\n disc = before.chd \r\n"
              b"[audio]\r\nvolume=20\r\n\r\n[future]\r\nreserved = x ; #\r\n"
              b"[audio]\r\n  volume \t=  090  \r\n; audio options\r\n"
              b"[display]\r\nmonitor=2\r\n# display comment\r\n[future]\r\nkeep=yes")
    path.write_bytes(source)
    path.chmod(0o640)
    assert run([parser, "save"], env=player_env).returncode == 0
    assert path.read_bytes() == source
    first = str(path.parent / 'my é =#; " card.mcd')
    second = str(path.parent / 'path with "quotes" and a \\ ')
    disc_path = str(path.parent / "disc ending in whitespace ")
    p = run([parser, "edit", first, second, disc_path], env=player_env)
    assert p.returncode == 0, p.stderr
    updated = path.read_bytes()
    assert updated.startswith(source.replace(b" disc = before.chd ",
                                              f'# mml-pc: quoted disc paths\r\n disc = "{disc_path}" '.encode())
                              .replace(b" 090  \r\n; audio options\r\n", b" 37  \r\nmute=1\r\n; audio options\r\n")
                              .replace(b"# display comment\r\n", b"filter=linear\r\nfit=integer\r\nrenderer=software\r\n# display comment\r\n"))
    assert b"keep=yes\r\n# Memory cards\r\n[cards]\r\n" in updated
    assert updated.endswith(b"# Launcher settings and recent discs\r\n[launcher]\r\nskip=1\r\n")
    assert path.stat().st_mode & 0o777 == 0o640
    got, _ = parsed(parser, player_env)
    assert (got["card1"], got["card2_path"], got["disc"]) == (first, second, disc_path)
    assert tuple(got[key] for key in ("monitor", "filter", "fit", "renderer", "mute", "volume", "card2", "skip")) == (
        "2", "1", "1", "software", "1", "37", "1", "1")
    assert run([parser, "save"], env=player_env).returncode == 0
    assert path.read_bytes() == updated


def test_save_through_symlink_preserves_link_and_uses_config_directory(parser, player_env, tmp_path):
    path = settings(player_env, "")
    target = tmp_path / "redirected.ini"
    target.write_bytes(b"[game]\ndisc=relative.chd\n[audio]\nvolume=20\n\n# end\n")
    target.chmod(0o640)
    path.unlink()
    path.symlink_to(os.path.relpath(target, path.parent))
    p = run([parser, "edit", "", "", str(path.parent / "relative.chd")], env=player_env)
    assert p.returncode == 0, p.stderr
    assert path.is_symlink() and path.resolve() == target
    assert target.stat().st_mode & 0o777 == 0o640
    assert b"volume=37\nmute=1\n\n# end\n" in target.read_bytes()
    got, warnings = parsed(parser, player_env)
    assert not warnings and got["disc"] == str(path.parent / "relative.chd")



def test_disc_quotes_stay_literal_in_legacy_configs(parser, player_env):
    path = settings(player_env, '[game]\ndisc="literal.chd"\n')
    got, warnings = parsed(parser, player_env)
    assert not warnings and got["disc"] == str(path.parent / '"literal.chd"')


def test_save_failure_keeps_original_and_cleans_temp(parser, player_env):
    source = "[audio]\nvolume=50\n"
    path = settings(player_env, source)
    p = run([parser, "fail", "/card1", "/card2", "/disc"], env=player_env)
    assert p.returncode == 4 and "cannot save config" in p.stderr
    assert path.read_text() == source
    assert list(path.parent.iterdir()) == [path]


def test_recent_disc_paths_deduplicate_and_cap(parser, player_env, tmp_path):
    files = [tmp_path / f"disc {i} = #;é.chd" for i in range(9)]
    files[2].touch()
    alias = tmp_path / "alias.chd"
    alias.symlink_to(files[2])
    p = run([parser, "recent", *files, alias, f"./ghost/../{files[4].name}"], env=player_env, cwd=tmp_path)
    assert p.returncode == 0, p.stderr
    got, warnings = parsed(parser, player_env)
    assert not warnings
    assert [got[f"recent{i}"] for i in range(1, 9)] == [
        str(files[i]) for i in (4, 2, 8, 7, 6, 5, 3, 1)]


def test_bad_lines_and_sections_do_not_hide_following_settings(parser, player_env):
    path = settings(player_env, "")
    path.write_bytes(b"x" * 5000 + b"\nscale=3\n[unknown]\nscale=8\n[game]\nno equals\nscale=6\x00junk\nfullscreen=1\n")
    got, warnings = parsed(parser, player_env)
    assert got["scale"] == "3" and got["fullscreen"] == "1"
    assert len(warnings.splitlines()) == 5


def test_bindings_too_long_empty_and_unknown_button(parser, player_env):
    settings(player_env, "[keyboard]\ncross=\ntriangle=" + "z" * 64 + "\nwrong=Z\n[gamepad]\nl2=left_trigger\n")
    got, warnings = parsed(parser, player_env)
    assert got["key.cross"] == got["key.triangle"] == "" and got["pad.l2"] == "left_trigger"
    assert len(warnings.splitlines()) == 3


def test_parent_that_is_a_file_is_an_error(parser, player_env):
    Path(player_env["XDG_CONFIG_HOME"]).write_text("keep")
    p = run([parser], env=player_env)
    assert p.returncode == 2 and "cannot open config" in p.stderr
    assert Path(player_env["XDG_CONFIG_HOME"]).read_text() == "keep"


def test_sdl_bindings_and_fullscreen_on_dummy_driver(tmp_path):
    """Real SDL mapping calls, synthetic keys and a virtual gamepad; no physical devices or display."""
    install = ROOT / "build/pc/sdl3/install"
    if not (install / "lib/pkgconfig/sdl3.pc").is_file():
        pytest.skip("build SDL3 first")
    source = tmp_path / "sdl_probe.c"
    source.write_text(r'''
#include "video.h"
#include "pad_sdl.h"
#include <assert.h>
#include <string.h>
PcPadSource pc_pad_set_source(PcPadSource source) { (void)source; return NULL; }
static void key(SDL_Scancode sc, int down) {
    SDL_Event e; memset(&e, 0, sizeof(e));
    e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP; e.key.scancode = sc; e.key.down = down;
    pc_pad_sdl_handle_event(&e);
}
static bool admit(SDL_JoystickID id, void *user) { return id == *(SDL_JoystickID *)user; }
int main(void) {
    char err[256]; PcVideo *v; SDL_JoystickID id; SDL_Joystick *stick; SDL_VirtualJoystickDesc desc;
    SDL_Window **windows; SDL_Event e; int count;
    PcUserConfig config = {.monitor = 1, .fit = PC_USER_FIT_INTEGER, .filter = PC_USER_FILTER_LINEAR, .renderer = "software"};
    SDL_RendererLogicalPresentation fit;
    static const u8 rgb[12] = {0};
    assert(pc_user_renderer_available("auto") && pc_user_renderer_available("software"));
    assert(!pc_user_renderer_available("not-a-renderer"));
    for (int i = 0; i < SDL_GetNumRenderDrivers(); i++) {
        const char *name = SDL_GetRenderDriver(i);
        assert(pc_user_renderer_available(name));
        puts(name);
    }
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SDL_SetHint(SDL_HINT_AUTO_UPDATE_JOYSTICKS, "0");
    assert(pc_video_bind(0, PC_PAD_CROSS, "Space") == 0);
    assert(pc_video_bind(0, PC_PAD_START, "Tab") == 0);
    assert(pc_video_bind(0, PC_PAD_SQUARE, "none") == 0);
    assert(pc_video_bind(0, PC_PAD_CIRCLE, "not a key") == -1);
    assert(pc_video_bind(0, PC_PAD_CIRCLE, "Escape") == -1);
    assert(pc_video_bind(0, PC_PAD_CIRCLE, "F11") == -1);
    assert(pc_video_bind(1, PC_PAD_CROSS, "east") == 0);
    assert(pc_video_bind(1, PC_PAD_CIRCLE, "none") == 0);
    assert(pc_video_bind(1, PC_PAD_L2, "south") == 0);
    assert(pc_video_bind(1, PC_PAD_R2, "left_trigger") == 0);
    assert(pc_video_bind(1, PC_PAD_TRIANGLE, "invalid") == -1);
    pc_pad_sdl_set_admit_filter(admit, &id); id = 0;
    v = pc_video_open_player(2, 0, &config, 1, err, sizeof(err)); assert(v);
    assert(pc_video_present(v, rgb, 2, 2, err, sizeof(err)) == 0);
    key(SDL_SCANCODE_Z, 1); key(SDL_SCANCODE_RETURN, 1); key(SDL_SCANCODE_KP_ENTER, 1); key(SDL_SCANCODE_A, 1);
    assert(pc_pad_sdl_mask() == 0);
    key(SDL_SCANCODE_SPACE, 1); key(SDL_SCANCODE_TAB, 1); key(SDL_SCANCODE_X, 1);
    assert(pc_pad_sdl_mask() == (PC_PAD_CROSS | PC_PAD_START | PC_PAD_CIRCLE));
    memset(&e, 0, sizeof(e)); e.type = SDL_EVENT_WINDOW_FOCUS_LOST; pc_pad_sdl_handle_event(&e);
    assert(pc_pad_sdl_mask() == 0);
    memset(&desc, 0, sizeof(desc)); desc.version = sizeof(desc); desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT; desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT; desc.name = "player binding test";
    desc.axis_mask = (1u << SDL_GAMEPAD_AXIS_COUNT) - 1; desc.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1;
    id = SDL_AttachVirtualJoystick(&desc); assert(id); stick = SDL_OpenJoystick(id); assert(stick);
    assert(pc_video_pump(v) == 0); assert(pc_pad_sdl_gamepad_count() == 1);
    assert(SDL_SetJoystickVirtualAxis(stick, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, -32768));
    assert(SDL_SetJoystickVirtualAxis(stick, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, -32768));
    assert(SDL_SetJoystickVirtualButton(stick, SDL_GAMEPAD_BUTTON_EAST, true)); SDL_UpdateJoysticks();
    assert(pc_pad_sdl_mask() == PC_PAD_CROSS);
    assert(SDL_SetJoystickVirtualButton(stick, SDL_GAMEPAD_BUTTON_EAST, false));
    assert(SDL_SetJoystickVirtualButton(stick, SDL_GAMEPAD_BUTTON_SOUTH, true)); SDL_UpdateJoysticks();
    assert(pc_pad_sdl_mask() == PC_PAD_L2);
    assert(SDL_SetJoystickVirtualButton(stick, SDL_GAMEPAD_BUTTON_SOUTH, false));
    assert(SDL_SetJoystickVirtualAxis(stick, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 32767)); SDL_UpdateJoysticks();
    assert(pc_pad_sdl_mask() == PC_PAD_R2);
    windows = SDL_GetWindows(&count); assert(windows && count == 1);
    SDL_Renderer *renderer = SDL_GetRenderer(windows[0]);
    assert(renderer && strcmp(SDL_GetRendererName(renderer), "software") == 0);
    assert(SDL_GetRenderLogicalPresentation(renderer, NULL, NULL, &fit) && fit == SDL_LOGICAL_PRESENTATION_INTEGER_SCALE);
    assert(SDL_GetWindowFlags(windows[0]) & SDL_WINDOW_FULLSCREEN);
    assert(SDL_GetDisplayForWindow(windows[0]) == SDL_GetPrimaryDisplay());
    memset(&e, 0, sizeof(e)); e.type = SDL_EVENT_KEY_DOWN; e.key.scancode = SDL_SCANCODE_F11;
    assert(SDL_PushEvent(&e)); assert(pc_video_pump(v) == 0);
    assert(!(SDL_GetWindowFlags(windows[0]) & SDL_WINDOW_FULLSCREEN));
    e.key.repeat = true; assert(SDL_PushEvent(&e)); assert(pc_video_pump(v) == 0);
    assert(!(SDL_GetWindowFlags(windows[0]) & SDL_WINDOW_FULLSCREEN));
    e.key.repeat = false; assert(SDL_PushEvent(&e)); assert(pc_video_pump(v) == 0);
    assert(SDL_GetWindowFlags(windows[0]) & SDL_WINDOW_FULLSCREEN);
    SDL_free(windows); SDL_CloseJoystick(stick); assert(SDL_DetachVirtualJoystick(id)); pc_video_close(v);
    return 0;
}
''')
    env = {**os.environ, "PKG_CONFIG_PATH": str(install / "lib/pkgconfig")}
    flags = run(["pkg-config", "--static", "--libs", "sdl3"], env=env)
    assert flags.returncode == 0, flags.stderr
    program = tmp_path / "sdl_probe"
    c_sources = [source, "src/pc/sdl/video.c", "src/pc/sdl/pad_sdl.c", "src/pc/runtime/touch_pad.c", "src/pc/runtime/motion_pad.c", "src/pc/runtime/pc_log.c", "src/pc/sdl/app_identity.c",
                 "src/pc/gpu/presenter.c", "src/pc/gpu/temporal.c"]
    common = ["-std=gnu17", "-Wall", "-Wextra", "-Werror", "-DVERSION_PC", "-DNON_MATCHING", "-Iinclude",
              "-Isrc/pc/runtime", "-Isrc/pc/sdl", f"-I{install}/include"]
    if sys.platform == "darwin":
        # Darwin video.c includes the C-only Metal presenter header, so the SDL probe links the presenter objects
        # and the pure-C capability policy (with the runtime's arena/fatal stubs for gpu_front.c).
        c_sources = c_sources + ["src/pc/gpu/cap_policy.c", "src/pc/gpu/gpu_front.c", "src/pc/gpu/flicker.c",
                                 "src/pc/gpu/gpu_soft.c", "src/pc/gpu/gpu_classic.c"]
        gpustub = tmp_path / "sdl_probe-gpustub.c"
        gpustub.write_text('unsigned char g_arena[4];\nunsigned char g_arena_end[4];\n'
                           'void ps1_fatal(const char *fmt, ...) { (void)fmt; __builtin_trap(); }\n')
        objects = []
        for i, src in enumerate(c_sources):
            obj = tmp_path / f"sdl_probe-{i}.o"
            r = run(["clang", *common, "-c", str(src), "-o", str(obj)], cwd=ROOT)
            assert r.returncode == 0, r.stderr
            objects.append(str(obj))
        mm_obj = tmp_path / "sdl_probe-metal.o"
        r = run(["clang++", "-Wall", "-Wextra", "-Werror", "-DVERSION_PC", "-DNON_MATCHING", "-funsigned-char",
                 "-Iinclude", "-Isrc/pc/runtime", "-Isrc/pc/sdl", "-Isrc/pc/gpu", f"-I{install}/include",
                 "-std=gnu++17", "-mmacosx-version-min=11.0",
                 "-c", "src/pc/gpu/metal/metal_presenter.mm", "-o", str(mm_obj)], cwd=ROOT)
        assert r.returncode == 0, r.stderr
        objects.append(str(mm_obj))
        stub_obj = tmp_path / "sdl_probe-gpustub.o"
        r = run(["clang", *common, "-c", str(gpustub), "-o", str(stub_obj)], cwd=ROOT)
        assert r.returncode == 0, r.stderr
        objects.append(str(stub_obj))
        p = run(["clang++", *objects, *shlex.split(flags.stdout), "-framework", "Metal", "-framework", "Foundation",
                 "-framework", "QuartzCore", "-Wl,-weak_framework,MetalFX", "-lm", "-o", program], cwd=ROOT)
    else:
        p = run(["gcc", *common, *c_sources, "-o", program, *shlex.split(flags.stdout)], cwd=ROOT)
    assert p.returncode == 0, p.stderr
    p = run([program], cwd=tmp_path, env={**os.environ, "SDL_VIDEO_DRIVER": "dummy", "SDL_RENDER_DRIVER": "software"})
    assert p.returncode == 0, p.stderr
    assert "software" in p.stdout.splitlines()
    print("Static SDL3 render drivers:", ", ".join(p.stdout.splitlines()))


@pytest.fixture(scope="module")
def disc_check(tmp_path_factory):
    if sys.platform == "darwin":
        pytest.skip("GNU ld --wrap/--gc-sections fixture is Linux-only")
    build = ROOT / "build/pc"
    archive = build / "libpcrt.a"
    chdr = build / "chdr/libchdr-static.a"
    if not archive.is_file() or not chdr.is_file():
        pytest.skip("build PC runtime and libchdr first")
    work = tmp_path_factory.mktemp("disc-check")
    source = work / "disc_check.c"
    source.write_text(r'''
#include "user_config.h"
#include "cd_image.h"
#include <stdlib.h>
int __real_pc_cd_image_read(PcCdImage *, s32, u8 *, char *, size_t);
int __wrap_pc_cd_image_read(PcCdImage *image, s32 lba, u8 *out, char *err, size_t size) {
    if (lba == 18 && getenv("MML_TEST_FAIL_EXE_READ")) {
        snprintf(err, size, "injected read failure at sector %d", lba);
        return -1;
    }
    return __real_pc_cd_image_read(image, lba, out, err, size);
}
int main(int argc, char **argv) {
    char err[512] = "unchanged";
    if (argc != 2) return 2;
    int r = pc_user_disc_check(argv[1], err, sizeof(err));
    if (err[0]) puts(err);
    return r == 0 ? 0 : 1;
}
''')
    program = work / "disc_check"
    deps = sorted((build / "chdr/deps").glob("*/*.a"))
    p = run(["gcc", "-m64", "-std=c17", "-Wall", "-Wextra", "-Werror", "-DVERSION_PC", "-no-pie", "-Wl,--gc-sections",
             "-Isrc/pc/game", "-Isrc/pc/cd", "-Iinclude", "-Isrc/pc/runtime", "-Wl,--wrap=pc_cd_image_read",
             source, archive, chdr, *deps, "-lm", "-o", program], cwd=ROOT)
    assert p.returncode == 0, p.stderr
    return program


def test_disc_check_uses_the_release_fingerprint():
    import yaml

    manifest = yaml.safe_load((ROOT / "config/disc.us.yaml").read_text())
    sha1 = manifest["files"]["ROCK_NEO.EXE"]
    assert f'#define US_EXE_SHA1 "{sha1}"' in (ROOT / "src/pc/cd/cd_exe.c").read_text()


def test_disc_check_rejects_bad_inputs(disc_check, tmp_path):
    non_disc = tmp_path / "note.txt"
    non_disc.write_text("Synthetic text file.\n")
    cue = tmp_path / "test.cue"
    cue.write_text('FILE "track.bin" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n')
    cases = [(tmp_path / "missing.chd", "file not found"), (non_disc, "not a CHD or CUE file"),
             (cue, "cannot open the BIN file named by this CUE")]
    for path, expected in cases:
        p = run([disc_check, path], cwd=tmp_path)
        assert p.returncode == 1 and p.stdout == f"{expected}\n" and not p.stderr
    (tmp_path / "track.bin").write_bytes(bytes(2352 * 20))
    p = run([disc_check, cue], cwd=tmp_path)
    assert p.returncode == 1 and p.stdout == "this is not Mega Man Legends (USA)\n" and not p.stderr


def test_disc_check_distinguishes_read_error_from_wrong_exe(disc_check, tmp_path):
    cue = tmp_path / "test.cue"
    cue.write_text('FILE "track.bin" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n')
    sectors = bytearray(2352 * 20)
    for lba in range(16, 20):
        sectors[lba * 2352 + 12:lba * 2352 + 16] = bytes((0, 2, 0x16 + lba - 16, 2))
    pvd, directory = 16 * 2352 + 24, 17 * 2352 + 24
    sectors[pvd:pvd + 7] = b"\x01CD001\x01"
    sectors[pvd + 158:pvd + 162] = (17).to_bytes(4, "little")
    sectors[pvd + 166:pvd + 170] = (2048).to_bytes(4, "little")
    identifier = b"ROCK_NEO.EXE;1"
    sectors[directory] = 33 + len(identifier)
    sectors[directory + 2:directory + 6] = (18).to_bytes(4, "little")
    sectors[directory + 10:directory + 14] = (2052).to_bytes(4, "little")
    sectors[directory + 32] = len(identifier)
    sectors[directory + 33:directory + 33 + len(identifier)] = identifier
    (tmp_path / "track.bin").write_bytes(sectors)
    p = run([disc_check, cue], cwd=tmp_path)
    assert p.returncode == 1 and p.stdout == "this is not Mega Man Legends (USA)\n"
    p = run([disc_check, cue], cwd=tmp_path, env={**os.environ, "MML_TEST_FAIL_EXE_READ": "1"})
    assert p.returncode == 1 and p.stdout.startswith("cannot read this disc image:")
    assert "injected read failure at sector 18" in p.stdout



@pytest.mark.skipif(not CHD.is_file(), reason="user's read-only CHD needed")
def test_disc_check_accepts_us_chd(disc_check):
    start = time.perf_counter()
    p = run([disc_check, CHD])
    elapsed = time.perf_counter() - start
    assert p.returncode == 0 and not p.stdout and not p.stderr, p
    print(f"US CHD disc check including process launch: {elapsed * 1000:.1f} ms")


@pytest.mark.skipif(not PROGRAM.is_file(), reason="build pc_game first")
def test_bypass_first_run_names_config_and_disc_flags(player_env, tmp_path):
    p = run([PROGRAM, "--no-launcher"], cwd=tmp_path, env=player_env)
    path = Path(player_env["XDG_CONFIG_HOME"]) / "mml-pc/config.ini"
    assert p.returncode == 2 and str(path) in p.stderr and "--chd FILE" in p.stderr and "--cue FILE" in p.stderr
    assert len(p.stderr.splitlines()) == 1 and path.is_file()
    assert f"created player settings {path}." in p.stderr and f" {ROOT}/docs/playing.md." in p.stderr
    assert not Path(player_env["XDG_DATA_HOME"]).exists()
    p = run([PROGRAM, "--no-launcher"], cwd=tmp_path, env=player_env)  # a later run without a disc says so; nothing is rewritten
    assert p.returncode == 2 and len(p.stderr.splitlines()) == 1 and f"no disc is set in {path}." in p.stderr


@pytest.mark.skipif(not PROGRAM.is_file(), reason="build pc_game first")
def test_game_uses_launcher_entry_rules(player_env, tmp_path):
    player_env["SDL_VIDEO_DRIVER"] = "mml-test-no-such-driver"
    path = Path(player_env["XDG_CONFIG_HOME"]) / "mml-pc/config.ini"
    p = run([PROGRAM], cwd=tmp_path, env=player_env)
    assert p.returncode == 2 and "launcher: SDL_Init" in p.stderr and not path.exists()
    settings(player_env, "[launcher]\nskip=1\n")
    p = run([PROGRAM], cwd=tmp_path, env=player_env)
    assert p.returncode == 2 and "no disc is set" in p.stderr
    p = run([PROGRAM, "--launcher"], cwd=tmp_path, env=player_env)
    assert p.returncode == 2 and "launcher: SDL_Init" in p.stderr
    for args in (["--play", "--chd", "missing.chd"], ["--no-launcher", "--chd", "missing.chd"]):
        p = run([PROGRAM, *args], cwd=tmp_path, env=player_env)
        assert p.returncode == 2 and "missing.chd" in p.stderr and "launcher:" not in p.stderr



def test_first_run_line_compiles_with_a_percent_in_the_root(tmp_path):
    """The guide path is an fprintf argument, not part of the format: a clone under `mml%s` still builds under -Werror."""
    ninja = ROOT / "build/pc/build.ninja"
    if not ninja.is_file():
        pytest.skip("configure the PC build first")
    cmd = subprocess.run(["ninja", "-f", str(ninja), "-t", "commands", "build/pc/obj/src/pc/game/pc_main.o"], cwd=ROOT,
                         capture_output=True, text=True, check=True).stdout.splitlines()[-1]
    words = shlex.split(cmd)
    root = tmp_path / "mml%s%d%n"
    words = [f'-DPC_REPO_ROOT="{root}"' if w.startswith("-DPC_REPO_ROOT=") else w for w in words]
    i = words.index("-o")
    del words[i:i + 2]
    words = [w for w in words if w not in ("-MMD", "-c")]
    i = words.index("-MF")
    del words[i:i + 2]
    assert any(w == f'-DPC_REPO_ROOT="{root}"' for w in words)
    p = subprocess.run([*words, "-fsyntax-only"], cwd=ROOT, capture_output=True, text=True)
    assert p.returncode == 0, p.stderr[-2000:]


@pytest.fixture
def disc():
    if not PROGRAM.is_file() or not CHD.is_file():
        pytest.skip("built game and user's read-only CHD needed")
    return CHD


def test_headless_player_from_temp_cwd(disc, player_env, tmp_path):
    settings(player_env, f"disc={disc}\nscale=3\nfullscreen=true\naudio_latency=20\n")
    p = run([PROGRAM, "--play", "--headless", "--frames", "2"], cwd=tmp_path, env=player_env)
    assert p.returncode == 0, p.stderr
    assert "frames 2 reached" in p.stdout
    card = Path(player_env["XDG_DATA_HOME"]) / "mml-pc/card1.mcd"
    assert card.stat().st_size == 131072
    assert not (Path(player_env["XDG_DATA_HOME"]) / "mml-port").exists()


def test_no_arguments_with_disc_opens_window(disc, player_env, tmp_path):
    settings(player_env, f"disc={disc}\n")
    player_env["SDL_VIDEO_DRIVER"] = "mml-test-no-such-driver"
    p = run([PROGRAM], cwd=tmp_path, env=player_env)
    assert p.returncode == 2 and "SDL_Init" in p.stderr


def test_window_player_settings_and_invalid_bindings(disc, player_env, tmp_path):
    settings(player_env, f"disc={disc}\nscale=3\nfullscreen=true\naudio_latency=20\n"
                        "[display]\nmonitor=999\nfilter=linear\nfit=stretch\nrenderer=software\n"
                        "[keyboard]\ncross=not-a-key\n[gamepad]\ncross=not-a-button\n")
    player_env["SDL_RENDER_DRIVER"] = "software"
    p = run([PROGRAM, "--play", "--no-launcher", "--frames", "2", "--card1-scratch", "--no-audio", "--scale", "1"],
            cwd=tmp_path, env=player_env)
    assert p.returncode == 0, p.stderr
    assert p.stderr.count("using default") == 2
    assert p.stderr.count("display 999 is unavailable; using the primary display") == 1
    assert "video=dummy renderer=software" in p.stderr
    assert "invalid keyboard.cross" in p.stderr and "invalid gamepad.cross" in p.stderr
    assert "frames 2 reached" in p.stdout


def test_explicit_disc_overrides_config_and_scratch_makes_no_data(disc, player_env, tmp_path):
    settings(player_env, "disc=/missing/disc.chd\n")
    p = run([PROGRAM, "--play", "--headless", "--chd", disc, "--frames", "1", "--card1-scratch"],
            cwd=tmp_path, env=player_env)
    assert p.returncode == 0, p.stderr
    assert not Path(player_env["XDG_DATA_HOME"]).exists()


def test_developer_mode_ignores_player_config(disc, player_env, tmp_path):
    settings(player_env, "disc=/missing/disc.chd\nscale=8\nfullscreen=true\naudio_latency=180\n"
                         "[cards]\ncard1=unused.mcd\ncard2=1\ncard2_path=unused2.mcd\n")
    p = run([PROGRAM, "--chd", disc, "--frames", "1"], cwd=tmp_path, env=player_env)
    assert p.returncode == 0, p.stderr
    assert (Path(player_env["XDG_DATA_HOME"]) / "mml-port/cards/card1.mcd").stat().st_size == 131072
    assert not (Path(player_env["XDG_DATA_HOME"]) / "mml-pc").exists()


def test_player_config_cards_use_host_paths_and_cli_overrides(disc, player_env, tmp_path):
    path = settings(player_env, f"disc={disc}\n[cards]\ncard1=primary.mcd\ncard2=1\ncard2_path=secondary.mcd\n")
    cmd = [PROGRAM, "--play", "--headless", "--frames", "1"]
    explicit = tmp_path / "explicit.mcd"
    p = run([*cmd, "--no-card1", "--card2", explicit], cwd=tmp_path, env=player_env)
    assert p.returncode == 0, p.stderr
    assert explicit.stat().st_size == 131072
    assert not (path.parent / "primary.mcd").exists() and not (path.parent / "secondary.mcd").exists()
    p = run(cmd, cwd=tmp_path, env=player_env)
    assert p.returncode == 0, p.stderr
    assert (path.parent / "primary.mcd").stat().st_size == (path.parent / "secondary.mcd").stat().st_size == 131072
    settings(player_env, f"disc={disc}\n[cards]\ncard2=1\n")
    p = run([*cmd, "--card1-scratch", "--card2-scratch"], cwd=tmp_path, env=player_env)
    assert p.returncode == 0 and not Path(player_env["XDG_DATA_HOME"]).exists(), p.stderr
    p = run([*cmd, "--card1-scratch", "--no-card2"], cwd=tmp_path, env=player_env)
    assert p.returncode == 0 and not Path(player_env["XDG_DATA_HOME"]).exists(), p.stderr
    p = run([*cmd, "--card1-scratch"], cwd=tmp_path, env=player_env)
    assert p.returncode == 0, p.stderr
    assert (Path(player_env["XDG_DATA_HOME"]) / "mml-pc/card2.mcd").stat().st_size == 131072


@pytest.mark.parametrize("headless", [True, False], ids=["headless", "dummy-audio-device"])
def test_player_volume_and_mute_preserve_ramhash_and_wav(disc, player_env, tmp_path, headless):
    cmd = [PROGRAM, "--play", "--no-launcher", "--frames", "60", "--card1-scratch"]
    if headless:
        cmd.append("--headless")
    player_env["SDL_RENDER_DRIVER"] = "software"
    with tempfile.TemporaryDirectory(prefix="player-audio-", dir=ROOT / "build") as out:
        outputs = []
        for volume, mute in ((100, 0), (0, 1)):
            settings(player_env, f"disc={disc}\n[audio]\nvolume={volume}\nmute={mute}\n")
            ram, wav = Path(out) / f"ram-{mute}.json", Path(out) / f"audio-{mute}.wav"
            p = run([*cmd, "--ramhash", ram, "--audio-wav", wav], cwd=tmp_path, env=player_env)
            assert p.returncode == 0, p.stderr
            assert ("pc_game: audio: output:" in p.stderr) == (not headless)
            outputs.append((ram.read_bytes(), wav.read_bytes()))
        assert outputs[0] == outputs[1]
        assert len(outputs[0][1]) > 44
