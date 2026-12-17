"""macOS/Darwin SDL3 runtime validation: the real src/pc/sdl/{video,audio,pad_sdl,app_identity}.c sources built and run
against the pinned static SDL3 (or Homebrew SDL3 when the pinned tree is not built). Covers the Darwin video startup path
(no X11 GLX fork/EGL retry), dummy video window/pacing/filter/fullscreen/keyboard/pad behavior, Cocoa renderer selection and
fullscreen toggling when a window server is available, the CoreAudio-compiled audio output on SDL's dummy device (latency,
gain/mute, null and fallback), and the virtual gamepad input path. Skipped on non-Darwin hosts."""
import functools
import os
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
pytestmark = pytest.mark.skipif(sys.platform != "darwin", reason="macOS SDL3/Darwin runtime tests")
CLANG = shutil.which("clang") or shutil.which("cc")
NM = shutil.which("nm")


def run(args, **kwargs):
    return subprocess.run(args, cwd=ROOT, capture_output=True, text=True, timeout=120, **kwargs)


@functools.lru_cache(maxsize=None)
def sdl_pkg_flags(*args):
    if not shutil.which("pkg-config"):
        pytest.skip("pkg-config is needed for SDL3")
    env = dict(os.environ)
    pinned = ROOT / "build/pc/sdl3/install"
    if (pinned / "lib/pkgconfig/sdl3.pc").is_file():
        env["PKG_CONFIG_PATH"] = str(pinned / "lib/pkgconfig")
    r = subprocess.run(["pkg-config", *args, "sdl3"], cwd=ROOT, env=env, capture_output=True, text=True)
    if r.returncode != 0:
        pytest.skip(f"SDL3 pkg-config not available: {r.stderr.strip()}")
    return tuple(shlex.split(r.stdout))


def sdl_cflags():
    return list(sdl_pkg_flags("--static", "--cflags"))


def sdl_libs():
    return list(sdl_pkg_flags("--static", "--libs"))


DARWIN_FLAGS = ["-std=gnu17", "-O2", "-g", "-DVERSION_PC", "-DNON_MATCHING", "-funsigned-char", "-fno-strict-aliasing",
                "-fwrapv", "-fcommon", "-fdata-sections", "-ffunction-sections", "-Wall", "-Wextra", "-Werror",
                "-Iinclude", "-Isrc/pc/runtime", "-Isrc/pc/gpu", "-Isrc/pc/gte", "-Isrc/pc/cd", "-Isrc/pc/data",
                "-Isrc/pc/card", "-Isrc/pc/sdl", "-Isrc/pc/spu", "-Isrc/pc/game", "-mmacosx-version-min=11.0"]


METAL_LIBS = ["-framework", "Metal", "-framework", "Foundation", "-framework", "QuartzCore", "-Wl,-weak_framework,MetalFX"]


def compile_probe(tmp_path, name, source, sources=(), defines=(), extra_sources_text=None):
    if CLANG is None:
        pytest.skip("no clang/cc")
    src = tmp_path / f"{name}.c"
    src.write_text(source)
    all_sources = [str(src)]
    for rel in sources:
        all_sources.append(str(ROOT / rel))
    if extra_sources_text:
        for suffix, text in extra_sources_text.items():
            extra = tmp_path / f"{name}-{suffix}.c"
            extra.write_text(text)
            all_sources.append(str(extra))
    gpustub = tmp_path / f"{name}-gpustub.c"
    gpustub.write_text('unsigned char g_arena[4];\nunsigned char g_arena_end[4];\n'
                       'void ps1_fatal(const char *fmt, ...) { (void)fmt; __builtin_trap(); }\n')
    all_sources.append(str(gpustub))
    exe = tmp_path / name
    base_flags = [f for f in DARWIN_FLAGS if not f.startswith("-std=")]
    objects = []
    for i, path in enumerate(all_sources):
        objcxx = path.endswith((".mm", ".m"))
        flags = [CLANG, *base_flags, "-std=gnu++17" if objcxx else "-std=gnu17", *defines, *sdl_cflags()]
        obj = tmp_path / f"{name}-{i}.o"
        r = run([*flags, "-c", path, "-o", str(obj)])
        if r.returncode != 0:
            pytest.fail("compile failed:\n" + " ".join([*flags, "-c", path]) + "\n" + r.stderr)
        objects.append(str(obj))
    cmd = [CLANG, *base_flags, *objects, *sdl_libs(), *METAL_LIBS, "-lm", "-o", str(exe)]
    r = run(cmd)
    if r.returncode != 0:
        pytest.fail("link failed:\n" + " ".join(cmd) + "\n" + r.stderr)
    return exe


VIDEO_RUNTIME_PROBE = r'''
#undef SDL_CreateWindowAndRenderer
#undef SDL_SetHintWithPriority
#undef SDL_SetTextureScaleMode
#include "video.h"
#include "app_identity.h"
#include "pad_sdl.h"
#include <SDL3/SDL.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int n_checks, n_failed;
static void check(int ok, const char *what, int line) {
    n_checks++;
    if (!ok) { n_failed++; fprintf(stderr, "video_probe.c:%d: FAILED: %s\n", line, what); }
}
#define CHECK(c) check((c) != 0, #c, __LINE__)

/* the probe links no runtime library: pad_sdl's only runtime dependency is the source hook */
PcPadSource pc_pad_set_source(PcPadSource source) { (void)source; return NULL; }

static void push_key(SDL_Scancode sc, SDL_Keycode key, int down, int repeat) {
    SDL_Event e;
    memset(&e, 0, sizeof(e));
    e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    e.key.scancode = sc; e.key.key = key; e.key.down = down != 0; e.key.repeat = repeat != 0;
    CHECK(SDL_PushEvent(&e));
}

static void fill(u8 *rgb, u32 w, u32 h) {
    u32 x, y;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            u8 *p = rgb + ((size_t)y * w + x) * 3;
            p[0] = (u8)(x * 7 + y); p[1] = (u8)(x + y * 3); p[2] = (u8)(x ^ y);
        }
}

static SDL_Window *only_window(void) {
    int n = 0;
    SDL_Window **ws = SDL_GetWindows(&n);
    SDL_Window *w = (ws && n == 1) ? ws[0] : NULL;
    SDL_free(ws);
    return w;
}

int main(void) {
    static u8 pic[320 * 480 * 3];
    char err[256] = "";
    PcUserConfig cfg;
    PcVideo *v;
    SDL_Window *w;
    SDL_Renderer *r;
    SDL_RendererLogicalPresentation lp;
    int lw = 0, lh = 0;

    CHECK(SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "dummy", SDL_HINT_OVERRIDE));
    CHECK(SDL_SetHintWithPriority(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1", SDL_HINT_OVERRIDE));

    pc_app_identity_init();
    CHECK(strcmp(SDL_GetAppMetadataProperty(SDL_PROP_APP_METADATA_NAME_STRING), PC_APP_NAME) == 0);
    CHECK(strcmp(SDL_GetAppMetadataProperty(SDL_PROP_APP_METADATA_IDENTIFIER_STRING), PC_APP_ID) == 0);
    {
        SDL_Surface *icon = pc_app_icon_create();
        CHECK(icon != NULL && icon->w == 128 && icon->h == 128);
        if (icon) {
            Uint8 rr = 0, gg = 0, bb = 0, aa = 0;
            CHECK(SDL_ReadSurfacePixel(icon, 0, 0, &rr, &gg, &bb, &aa) && aa == 255 && bb > rr && bb > gg);
            SDL_DestroySurface(icon);
        }
        CHECK(pc_user_renderer_available("auto") && pc_user_renderer_available("software"));
        CHECK(!pc_user_renderer_available("not-a-renderer"));
    }

    memset(&cfg, 0, sizeof(cfg));
    snprintf(cfg.renderer, sizeof(cfg.renderer), "software");
    cfg.fit = PC_USER_FIT_INTEGER;
    cfg.filter = PC_USER_FILTER_LINEAR;
    {
        PcUserConfig u;
        PcTouchConfig tc;
        memset(&u, 0, sizeof(u));
        u.touch_enabled = 1;
        u.touch_opacity = 55;
        u.touch_scale = 100;
        u.touch_deadzone = 20;
        u.touch_haptic = 1;
        snprintf(u.touch_layout, sizeof(u.touch_layout), "rotary");
        u.touch_rotary_gain = 150;
        u.touch_rotary_threshold = 45;
        u.touch_rotary_hysteresis = 12;
        u.touch_rotary_deadzone = 3;
        u.touch_rotary_activation = 40;
        u.touch_rotary_invert = 1;
        snprintf(u.touch_rotary_camera, sizeof(u.touch_rotary_camera), "pulse");
        u.touch_rotary_pulse_period = 10;
        u.touch_rotary_pulse_duty = 30;
        tc = pc_video_touch_config_from_user(&u);
        CHECK(tc.layout == PC_TOUCH_LAYOUT_ROTARY && tc.rotary_gain == 150 && tc.rotary_threshold == 45);
        CHECK(tc.rotary_hysteresis == 12 && tc.rotary_deadzone == 3 && tc.rotary_activation == 40);
        CHECK(tc.rotary_invert == 1 && tc.rotary_camera == PC_TOUCH_CAMERA_PULSE);
        CHECK(tc.rotary_pulse_period == 10 && tc.rotary_pulse_duty == 30);
        tc = pc_video_touch_config_from_user(NULL);
        CHECK(tc.layout == PC_TOUCH_LAYOUT_DPAD && tc.rotary_camera == PC_TOUCH_CAMERA_HOLD);
        {
            PcMotionConfig mc;
            PcUserConfig m;

            memset(&m, 0, sizeof(m));
            m.motion_enabled = 1;
            snprintf(m.motion_mode, sizeof(m.motion_mode), "both");
            snprintf(m.motion_camera_source, sizeof(m.motion_camera_source), "twist");
            m.motion_tilt_sensitivity = 150;
            m.motion_tilt_deadzone = 12;
            m.motion_camera_threshold = 45;
            m.motion_smoothing_ms = 120;
            m.motion_camera_pulse = 1;
            snprintf(m.motion_lift_button, sizeof(m.motion_lift_button), "triangle");
            m.motion_lift_threshold = 50;
            snprintf(m.motion_shake_button, sizeof(m.motion_shake_button), "circle");
            snprintf(m.motion_twist_button, sizeof(m.motion_twist_button), "square");
            snprintf(m.motion_flick_button, sizeof(m.motion_flick_button), "l1");
            mc = pc_video_motion_config_from_user(&m);
            CHECK(mc.enabled == 1 && mc.mode == PC_MOTION_MODE_BOTH && mc.camera_source == PC_MOTION_CAMERA_TWIST);
            CHECK(mc.tilt_sensitivity == 150 && mc.tilt_deadzone == 12 && mc.camera_threshold == 45);
            CHECK(mc.smoothing_ms == 120 && mc.camera_pulse == 1);
            CHECK(mc.lift_button == PC_PAD_TRIANGLE && mc.lift_threshold == 50);
            CHECK(mc.shake_button == PC_PAD_CIRCLE && mc.twist_button == PC_PAD_SQUARE && mc.flick_button == PC_PAD_L1);
            mc = pc_video_motion_config_from_user(NULL);
            CHECK(mc.enabled == 0 && mc.mode == PC_MOTION_MODE_OFF && mc.lift_button == PC_PAD_CROSS);
        }
    }
    v = pc_video_open_player(2, 0, &cfg, 0, err, sizeof(err));
    CHECK(v != NULL);
    if (!v) { fprintf(stderr, "video_probe: open failed: %s\n", err); return 1; }
    w = only_window();
    r = w ? SDL_GetRenderer(w) : NULL;
    CHECK(w != NULL && r != NULL);
    CHECK(strcmp(SDL_GetRendererName(r), "software") == 0);
    CHECK(strcmp(SDL_GetCurrentVideoDriver(), "dummy") == 0);
    CHECK((SDL_GetWindowFlags(w) & SDL_WINDOW_RESIZABLE) != 0);
    {
        int ww = 0, wh = 0;
        SDL_GetWindowSize(w, &ww, &wh);
        CHECK(ww == 640 && wh == 480);       /* scale 2 */
    }
    pc_app_icon_set(w);                      /* best effort: no crash on a driver without icons */

    fill(pic, 320, 240);
    CHECK(pc_video_present(v, pic, 320, 240, err, sizeof(err)) == 0);
    CHECK(pc_video_presented(v) == 1);
    CHECK(SDL_GetRenderLogicalPresentation(r, &lw, &lh, &lp) && lw == 320 && lh == 240 && lp == SDL_LOGICAL_PRESENTATION_INTEGER_SCALE);

    CHECK(SDL_SetWindowSize(w, 700, 500));
    {
        SDL_Event e;
        memset(&e, 0, sizeof(e));
        e.type = SDL_EVENT_WINDOW_RESIZED; e.window.data1 = 700; e.window.data2 = 500;
        CHECK(SDL_PushEvent(&e));
    }
    CHECK(pc_video_pump(v) == 0);
    {
        int ww = 0, wh = 0;
        SDL_GetWindowSize(w, &ww, &wh);
        CHECK(ww == 700 && wh == 500);
    }
    fill(pic, 256, 240);
    CHECK(pc_video_present(v, pic, 256, 240, err, sizeof(err)) == 0);
    CHECK(SDL_GetRenderLogicalPresentation(r, &lw, &lh, &lp) && lw == 256 && lh == 240);
    CHECK(pc_video_present(v, pic, 0, 240, err, sizeof(err)) != 0);

    /* F11 toggles fullscreen (repeats ignored), Escape asks to quit; the quit flag stays. */
    {
        int before = !!(SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN);
        push_key(SDL_SCANCODE_F11, SDLK_F11, 1, 0);
        CHECK(pc_video_pump(v) == 0);
        CHECK(!!(SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN) != before);
        int after = !!(SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN);
        push_key(SDL_SCANCODE_F11, SDLK_F11, 1, 1);
        CHECK(pc_video_pump(v) == 0);
        CHECK(!!(SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN) == after);
        push_key(SDL_SCANCODE_F11, SDLK_F11, 1, 0);
        CHECK(pc_video_pump(v) == 0);
        CHECK(!!(SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN) == before);
    }
    push_key(SDL_SCANCODE_ESCAPE, SDLK_ESCAPE, 1, 0);
    CHECK(pc_video_pump(v) == 1);
    CHECK(pc_video_pump(v) == 1);
    pc_video_close(v);

    v = pc_video_open(1, 0, err, sizeof(err));
    CHECK(v != NULL);
    if (v) {
        SDL_Event e;
        memset(&e, 0, sizeof(e)); e.type = SDL_EVENT_QUIT;
        CHECK(SDL_PushEvent(&e));
        CHECK(pc_video_pump(v) == 1);
        pc_video_close(v);
    }
    v = pc_video_open(1, 0, err, sizeof(err));
    CHECK(v != NULL);
    if (v) {
        SDL_Event e;
        memset(&e, 0, sizeof(e)); e.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
        CHECK(SDL_PushEvent(&e));
        CHECK(pc_video_pump(v) == 1);
        pc_video_close(v);
    }

    /* Fullscreen requested at open. */
    v = pc_video_open_player(1, 0, &cfg, 1, err, sizeof(err));
    CHECK(v != NULL);
    if (v) {
        w = only_window();
        CHECK(w != NULL && (SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN));
        pc_video_close(v);
    }

    /* stretch and letterbox fit modes */
    cfg.fit = PC_USER_FIT_STRETCH;
    v = pc_video_open_player(1, 0, &cfg, 0, err, sizeof(err));
    CHECK(v != NULL);
    if (v) {
        w = only_window(); r = w ? SDL_GetRenderer(w) : NULL;
        CHECK(pc_video_present(v, pic, 256, 240, err, sizeof(err)) == 0);
        CHECK(SDL_GetRenderLogicalPresentation(r, &lw, &lh, &lp) && lp == SDL_LOGICAL_PRESENTATION_STRETCH);
        pc_video_close(v);
    }
    cfg.fit = 0;
    v = pc_video_open_player(1, 0, &cfg, 0, err, sizeof(err));
    CHECK(v != NULL);
    if (v) {
        w = only_window(); r = w ? SDL_GetRenderer(w) : NULL;
        CHECK(pc_video_present(v, pic, 256, 240, err, sizeof(err)) == 0);
        CHECK(SDL_GetRenderLogicalPresentation(r, &lw, &lh, &lp) && lp == SDL_LOGICAL_PRESENTATION_LETTERBOX);
        pc_video_close(v);
    }

    /* 60 Hz pacing: the first present is immediate, each later one waits out the rest of 1/60 s. */
    v = pc_video_open(1, 1, err, sizeof(err));
    CHECK(v != NULL);
    if (v) {
        Uint64 t0, t1;
        u32 i;
        t0 = SDL_GetTicksNS();
        for (i = 0; i < 6; i++) {
            CHECK(pc_video_present(v, pic, 256, 240, err, sizeof(err)) == 0);
        }
        t1 = SDL_GetTicksNS();
        CHECK(t1 - t0 >= 5ull * 16000000ull);
        pc_video_measure(v);
        CHECK(pc_video_present(v, pic, 256, 240, err, sizeof(err)) == 0);
        pc_video_close(v);
    }

    /* MML_TOUCH_INJECT hook: a scripted touch drives the real video pump -> pad_sdl -> pad mask path. */
    {
        PcTouchConfig tcfg;
        PcTouchLayout tlayout;
        PcTouchRegion r;
        char script[160];

        pc_touch_config_init(&tcfg);
        pc_touch_layout_compute(&tcfg, 320.0f, 240.0f, 0.0f, 0.0f, 0.0f, 0.0f, &tlayout);
        r = tlayout.region[PC_TOUCH_TARGET_CROSS];
        snprintf(script, sizeof(script), "0:down:41:%.5f:%.5f;1:up:41", (double)r.cx, (double)r.cy);
        CHECK(setenv("MML_TOUCH_INJECT", script, 1) == 0);
        v = pc_video_open(1, 0, err, sizeof(err));
        CHECK(v != NULL);
        if (v) {
            CHECK(pc_video_pump(v) == 0);
            CHECK((pc_pad_sdl_mask() & PC_PAD_CROSS) != 0);
            CHECK(pc_video_pump(v) == 0);
            CHECK((pc_pad_sdl_mask() & PC_PAD_CROSS) == 0);
            pc_video_close(v);
        }
        unsetenv("MML_TOUCH_INJECT");
    }

    if (n_failed) { printf("pc-sdl-video-probe: FAIL (%d of %d)\n", n_failed, n_checks); return 1; }
    printf("pc-sdl-video-probe: PASS (%d checks; Darwin dummy video)\n", n_checks);
    return 0;
}
'''

# Darwin uses compile-time API renaming instead of GNU ld --wrap: compile video.c with these SDL calls renamed,
# and provide the forwarding wrappers in the probe.
VIDEO_FALLBACK_PROBE = r'''
#undef SDL_CreateWindowAndRenderer
#undef SDL_SetHintWithPriority
#undef SDL_SetTextureScaleMode
#include "video.h"
#include "pad_sdl.h"
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int n_checks, n_failed;
static void check(int ok, const char *what, int line) {
    n_checks++;
    if (!ok) { n_failed++; fprintf(stderr, "fallback_probe.c:%d: FAILED: %s\n", line, what); }
}
#define CHECK(c) check((c) != 0, #c, __LINE__)

PcPadSource pc_pad_set_source(PcPadSource source) { (void)source; return NULL; }

static int fail_remaining, attempts, egl_hint_calls, scale_mode_calls;
static int seen_egl[8];
static char seen_renderer[8][64];
static SDL_ScaleMode last_scale_mode;
static char last_hint_name[128], last_hint_value[128];

bool probe_SetHintWithPriority(const char *name, const char *value, SDL_HintPriority priority) {
    if (strcmp(name, SDL_HINT_VIDEO_FORCE_EGL) == 0) egl_hint_calls++;
    snprintf(last_hint_name, sizeof(last_hint_name), "%s", name ? name : "");
    snprintf(last_hint_value, sizeof(last_hint_value), "%s", value ? value : "");
    return SDL_SetHintWithPriority(name, value, priority);
}

bool probe_CreateWindowAndRenderer(const char *title, int w, int h, SDL_WindowFlags flags,
                                   SDL_Window **window, SDL_Renderer **renderer) {
    int i = attempts++;
    if (i < 8) {
        const char *renderer_hint = SDL_GetHint(SDL_HINT_RENDER_DRIVER);
        snprintf(seen_renderer[i], sizeof(seen_renderer[i]), "%s", renderer_hint ? renderer_hint : "");
        seen_egl[i] = SDL_GetHint(SDL_HINT_VIDEO_FORCE_EGL) != NULL;
    }
    if (attempts <= fail_remaining) {
        SDL_SetError("injected backend failure");
        return false;
    }
    return SDL_CreateWindowAndRenderer(title, w, h, flags, window, renderer);
}

bool probe_SetTextureScaleMode(SDL_Texture *texture, SDL_ScaleMode mode) {
    scale_mode_calls++;
    last_scale_mode = mode;
    return SDL_SetTextureScaleMode(texture, mode);
}

static void reset_wrap(void) {
    attempts = 0; egl_hint_calls = 0; scale_mode_calls = 0;
    memset(seen_egl, 0, sizeof(seen_egl));
    memset(seen_renderer, 0, sizeof(seen_renderer));
    last_scale_mode = SDL_SCALEMODE_INVALID;
    last_hint_name[0] = last_hint_value[0] = 0;
}

static int test_fallback(int failures) {
    char err[256] = "";
    PcVideo *v;
    int i, want_attempts = failures < 3 ? failures + 1 : 3;

    reset_wrap();
    fail_remaining = failures;
    v = pc_video_open(1, 0, err, sizeof(err));
    CHECK((v != NULL) == (failures < 3));
    CHECK(attempts == want_attempts);
    CHECK(egl_hint_calls == 0);              /* no Linux GLX/EGL retry hint on macOS */
    for (i = 0; i < attempts && i < 8; i++) {
        CHECK(seen_egl[i] == 0);
        if (i < 2) CHECK(seen_renderer[i][0] == 0);
    }
    if (attempts == 3) CHECK(strcmp(seen_renderer[2], "software") == 0);
    if (v == NULL) {
        printf("err=%s\n", err);
        CHECK(strstr(err, "injected backend failure") != NULL);
    }
    if (v) {
        int count = 0;
        SDL_Window **ws = SDL_GetWindows(&count);
        CHECK(ws != NULL && count == 1);
        if (ws && count == 1 && failures == 2) CHECK(strcmp(SDL_GetRendererName(SDL_GetRenderer(ws[0])), "software") == 0);
        SDL_free(ws);
        pc_video_close(v);
    }
    return n_failed;
}

int main(int argc, char **argv) {
    SDL_setenv_unsafe("SDL_VIDEO_DRIVER", "dummy", 1);
    SDL_unsetenv_unsafe("SDL_RENDER_DRIVER");
    SDL_unsetenv_unsafe("SDL_VIDEO_FORCE_EGL");

    if (argc == 3 && strcmp(argv[1], "fallback") == 0) {
        int failures = atoi(argv[2]);
        test_fallback(failures);
        if (n_failed) { printf("pc-sdl-fallback-probe: FAIL (%d of %d)\n", n_failed, n_checks); return 1; }
        printf("pc-sdl-fallback-probe: PASS (%d checks; failures=%d)\n", n_checks, failures);
        return 0;
    }

    if (argc == 2 && strcmp(argv[1], "filter") == 0) {
        char err[256] = "";
        static const u8 pic[3] = {1, 2, 3};
        PcUserConfig cfg;
        PcVideo *v;
        int wcount = 0;
        SDL_Window **ws;

        memset(&cfg, 0, sizeof(cfg));
        snprintf(cfg.renderer, sizeof(cfg.renderer), "software");
        cfg.filter = PC_USER_FILTER_LINEAR;
        cfg.fit = PC_USER_FIT_4_3;
        reset_wrap();
        fail_remaining = 0;
        v = pc_video_open_player(1, 0, &cfg, 0, err, sizeof(err));
        CHECK(v != NULL);
        if (v) {
            CHECK(strcmp(last_hint_name, SDL_HINT_RENDER_DRIVER) == 0 && strcmp(last_hint_value, "software") == 0);
            CHECK(pc_video_present(v, pic, 1, 1, err, sizeof(err)) == 0);
            CHECK(scale_mode_calls > 0 && last_scale_mode == SDL_SCALEMODE_LINEAR);
            ws = SDL_GetWindows(&wcount);
            CHECK(ws && wcount == 1 && strcmp(SDL_GetRendererName(SDL_GetRenderer(ws[0])), "software") == 0);
            SDL_free(ws);
            pc_video_close(v);
        }
        reset_wrap();
        fail_remaining = 0;
        v = pc_video_open(1, 0, err, sizeof(err));
        CHECK(v != NULL);
        if (v) {
            CHECK(pc_video_present(v, pic, 1, 1, err, sizeof(err)) == 0);
            CHECK(scale_mode_calls > 0 && last_scale_mode == SDL_SCALEMODE_NEAREST);
            pc_video_close(v);
        }
        if (n_failed) { printf("pc-sdl-fallback-probe: FAIL (%d of %d)\n", n_failed, n_checks); return 1; }
        printf("pc-sdl-fallback-probe: PASS (%d checks; filter modes)\n", n_checks);
        return 0;
    }
    fprintf(stderr, "usage: fallback_probe fallback N | filter\n");
    return 2;
}
'''

COCOA_PROBE = r'''
#include "video.h"
#include "app_identity.h"
#include "pad_sdl.h"
#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>

static int n_checks, n_failed;
static void check(int ok, const char *what, int line) {
    n_checks++;
    if (!ok) { n_failed++; fprintf(stderr, "cocoa_probe.c:%d: FAILED: %s\n", line, what); }
}
#define CHECK(c) check((c) != 0, #c, __LINE__)

PcPadSource pc_pad_set_source(PcPadSource source) { (void)source; return NULL; }

static SDL_Window *only_window(void) {
    int n = 0;
    SDL_Window **ws = SDL_GetWindows(&n);
    SDL_Window *w = (ws && n == 1) ? ws[0] : NULL;
    SDL_free(ws);
    return w;
}

static void push_key(SDL_Scancode sc, SDL_Keycode key, int down) {
    SDL_Event e;
    memset(&e, 0, sizeof(e));
    e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    e.key.scancode = sc; e.key.key = key; e.key.down = down != 0;
    CHECK(SDL_PushEvent(&e));
}

static int open_renderer(const char *renderer, const char *expect, int fullscreen) {
    char err[256] = "";
    PcUserConfig cfg;
    PcVideo *v;
    SDL_Window *w;
    SDL_Renderer *r;
    const char *name;

    memset(&cfg, 0, sizeof(cfg));
    snprintf(cfg.renderer, sizeof(cfg.renderer), "%s", renderer);
    v = pc_video_open_player(1, 0, &cfg, fullscreen, err, sizeof(err));
    CHECK(v != NULL);
    if (!v) { fprintf(stderr, "cocoa_probe: open %s failed: %s\n", renderer, err); return -1; }
    w = only_window();
    r = w ? SDL_GetRenderer(w) : NULL;
    name = r ? SDL_GetRendererName(r) : "";
    CHECK(w != NULL && r != NULL);
    CHECK(strcmp(SDL_GetCurrentVideoDriver(), "cocoa") == 0);
    if (expect && expect[0]) CHECK(strcmp(name, expect) == 0);
    if (fullscreen) CHECK(w && (SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN));
    pc_video_close(v);
    return 0;
}

int main(void) {
    static u8 pic[320 * 240 * 3];
    char err[256] = "";
    PcVideo *v;
    SDL_Window *w;
    SDL_Renderer *r;
    SDL_RendererLogicalPresentation lp;
    int lw = 0, lh = 0;
    int i;

    for (i = 0; i < (int)sizeof(pic); i++) pic[i] = (u8)(i * 7);
    /* Cocoa needs a window server; a headless host skips (77). */
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        printf("pc-sdl-cocoa-probe: SKIP (%s)\n", SDL_GetError());
        return 77;
    }
    printf("driver=%s\n", SDL_GetCurrentVideoDriver());
    SDL_Quit();
    pc_app_identity_init();
    CHECK(strcmp(SDL_GetAppMetadataProperty(SDL_PROP_APP_METADATA_NAME_STRING), PC_APP_NAME) == 0);
    CHECK(strcmp(SDL_GetAppMetadataProperty(SDL_PROP_APP_METADATA_IDENTIFIER_STRING), PC_APP_ID) == 0);
    {
        SDL_Surface *icon = pc_app_icon_create();
        CHECK(icon != NULL && icon->w == 128 && icon->h == 128);
        if (icon) SDL_DestroySurface(icon);
    }

    /* Default selection on Cocoa (Metal in the pinned build), plus explicit software/opengl/metal when available. */
    {
        PcUserConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        v = pc_video_open_player(1, 0, &cfg, 0, err, sizeof(err));
        CHECK(v != NULL);
        if (!v) { printf("pc-sdl-cocoa-probe: SKIP (no window: %s)\n", err); return 77; }
        w = only_window(); r = w ? SDL_GetRenderer(w) : NULL;
        CHECK(w != NULL && r != NULL);
        CHECK(strcmp(SDL_GetCurrentVideoDriver(), "cocoa") == 0);
        {
            const char *name = r ? SDL_GetRendererName(r) : "";
            printf("default_renderer=%s\n", name);
            CHECK(strcmp(name, "metal") == 0 || strcmp(name, "opengl") == 0 || strcmp(name, "software") == 0);
        }
        pc_app_icon_set(w);
        CHECK(pc_video_present(v, pic, 320, 240, err, sizeof(err)) == 0);
        CHECK(SDL_GetRenderLogicalPresentation(r, &lw, &lh, &lp) && lw == 320 && lh == 240 &&
              lp == SDL_LOGICAL_PRESENTATION_LETTERBOX);
        CHECK((SDL_GetWindowFlags(w) & SDL_WINDOW_RESIZABLE) != 0);
        CHECK(SDL_SetWindowSize(w, 700, 500));
        {
            SDL_Event e;
            memset(&e, 0, sizeof(e));
            e.type = SDL_EVENT_WINDOW_RESIZED; e.window.data1 = 700; e.window.data2 = 500;
            CHECK(SDL_PushEvent(&e));
        }
        CHECK(pc_video_pump(v) == 0);
        CHECK(pc_video_present(v, pic, 256, 240, err, sizeof(err)) == 0);
        CHECK(SDL_GetRenderLogicalPresentation(r, &lw, &lh, &lp) && lw == 256 && lh == 240);
        pc_video_close(v);
    }
    CHECK(open_renderer("software", "software", 0) == 0);
    CHECK(open_renderer("opengl", "opengl", 0) == 0);
    if (pc_user_renderer_available("metal")) CHECK(open_renderer("metal", "metal", 0) == 0);

    /* Fullscreen toggling (spaces disabled by the test environment so the transition is synchronous), F11 and Escape. */
    {
        PcUserConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        snprintf(cfg.renderer, sizeof(cfg.renderer), "software");
        cfg.filter = PC_USER_FILTER_LINEAR;
        cfg.fit = PC_USER_FIT_STRETCH;
        v = pc_video_open_player(1, 0, &cfg, 0, err, sizeof(err));
        CHECK(v != NULL);
        if (!v) return 1;
        w = only_window();
        CHECK(pc_video_present(v, pic, 320, 240, err, sizeof(err)) == 0);
        CHECK(!(SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN));
        CHECK(pc_video_set_fullscreen(v, 1, err, sizeof(err)) == 0);
        CHECK(SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN);
        CHECK(pc_video_set_fullscreen(v, 0, err, sizeof(err)) == 0);
        CHECK(!(SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN));
        push_key(SDL_SCANCODE_F11, SDLK_F11, 1);
        CHECK(pc_video_pump(v) == 0);
        CHECK(SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN);
        push_key(SDL_SCANCODE_F11, SDLK_F11, 0);
        push_key(SDL_SCANCODE_F11, SDLK_F11, 1);
        CHECK(pc_video_pump(v) == 0);
        CHECK(!(SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN));
        push_key(SDL_SCANCODE_ESCAPE, SDLK_ESCAPE, 1);
        CHECK(pc_video_pump(v) == 1);
        pc_video_close(v);
    }
    CHECK(open_renderer("software", "software", 1) == 0);

    /* close request ends the run */
    v = pc_video_open(1, 0, err, sizeof(err));
    CHECK(v != NULL);
    if (v) {
        SDL_Event e;
        memset(&e, 0, sizeof(e)); e.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
        CHECK(SDL_PushEvent(&e));
        CHECK(pc_video_pump(v) == 1);
        pc_video_close(v);
    }

    if (n_failed) { printf("pc-sdl-cocoa-probe: FAIL (%d of %d)\n", n_failed, n_checks); return 1; }
    printf("pc-sdl-cocoa-probe: PASS (%d checks; Cocoa)\n", n_checks);
    return 0;
}
'''

AUDIO_PROBE = r'''
#undef SDL_OpenAudioDeviceStream
#undef SDL_SetAudioStreamGain
#include "audio.h"
#include "cd_drive.h"
#include "clock.h"
#include "snd.h"
#include "sound_clock.h"
#include "spu.h"
#include "xa.h"
#include <SDL3/SDL.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int n_checks, n_failed;
static void check(int ok, const char *what, int line) {
    n_checks++;
    if (!ok) { n_failed++; fprintf(stderr, "audio_probe.c:%d: FAILED: %s\n", line, what); }
}
#define CHECK(c) check((c) != 0, #c, __LINE__)

/* the runtime stubs audio.c needs (no runtime library in this probe) */
void pc_cd_get_stats(PcCdStats *out) { memset(out, 0, sizeof(*out)); }
uint64_t pc_clock_now(void) { return 0; }
u32 pc_clock_vblanks(void) { return 0; }
void pc_snd_seq_tick(void) {}
void pc_sound_set_sink(const PcSoundSink *sink) { (void)sink; }
unsigned pc_spu_cd_input(const int16_t *lr, unsigned frames, int16_t vol_l, int16_t vol_r) {
    (void)lr; (void)vol_l; (void)vol_r; return frames;
}
void pc_spu_cd_volume(int16_t *lr) { lr[0] = lr[1] = 0; }
void pc_spu_render(int16_t *out, unsigned frames) { memset(out, 0, (size_t)frames * 4u); }
int pc_wav_close(PcWavOut *w) { (void)w; return 0; }
u32 pc_wav_data_bytes(const PcWavOut *w) { (void)w; return 0; }
u32 pc_wav_write(PcWavOut *w, const s16 *lr, u32 nframes) { (void)w; (void)lr; return nframes; }
void pc_xa_resampler_reset(PcXaResampler *r) { (void)r; }
void pc_xa_sink_init(PcXaSink *sink, PcXaRawFn raw, PcXaOutFn out, void *user) {
    (void)raw; (void)out; (void)user; memset(sink, 0, sizeof(*sink));
}
void pc_xa_sink_install(PcXaSink *sink) { (void)sink; }
void pc_xa_sink_remove(void) {}
void pc_xa_to_sound(const s16 *samples, int channels, u32 frames, u32 rate, void *user) {
    (void)samples; (void)channels; (void)frames; (void)rate; (void)user;
}

static int open_calls, gain_calls;
static SDL_AudioSpec opened_spec;
static SDL_AudioStreamCallback opened_callback;
static void *opened_user;
static float last_gain;

SDL_AudioStream *probe_OpenAudioDeviceStream(SDL_AudioDeviceID devid, const SDL_AudioSpec *spec,
                                             SDL_AudioStreamCallback callback, void *userdata) {
    open_calls++;
    if (spec) opened_spec = *spec;
    opened_callback = callback;
    opened_user = userdata;
    return SDL_OpenAudioDeviceStream(devid, spec, callback, userdata);
}

bool probe_SetAudioStreamGain(SDL_AudioStream *stream, float gain) {
    gain_calls++;
    last_gain = gain;
    return SDL_SetAudioStreamGain(stream, gain);
}

static void dummy_driver(void) {
    CHECK(SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy", SDL_HINT_OVERRIDE));
}

int main(void) {
    static s16 lr[2 * 16000];
    char warn[256] = "";
    PcAudioOut *out;
    PcAudioStats s;
    int i;

    for (i = 0; i < (int)(sizeof(lr) / sizeof(lr[0])); i++) lr[i] = (s16)(i * 13);

    CHECK(pc_audio_open(0, 0, NULL, warn, sizeof(warn)) == NULL);    /* neither device nor WAV */
    out = pc_audio_open_null();
    CHECK(out != NULL);
    if (out) {
        pc_audio_put(out, lr, 1000);
        s = pc_audio_stats(out);
        CHECK(s.frames_in == 1000 && s.frames_device == 0 && s.dropped == 0 && s.queued_bytes == 0 && s.device == 0);
        CHECK(pc_audio_wav(out) == NULL);
        pc_audio_set_suspended(out, 1);
        pc_audio_set_suspended(out, 0);
        CHECK(pc_audio_close(out, 0) == 0);
    }

    /* lifecycle suspend/resume on a ring-only output: queued frames are discarded and the stats invariant holds */
    out = pc_audio_test_open_ring();
    CHECK(out != NULL);
    if (out) {
        s16 tmp[200 * 2];
        pc_audio_put(out, lr, 5000);
        s = pc_audio_stats(out);
        CHECK(s.frames_in == 5000 && s.queued_bytes == 5000u * 4u && s.frames_device == 0 && s.dropped == 0);
        pc_audio_set_suspended(out, 1);
        s = pc_audio_stats(out);
        CHECK(s.queued_bytes == 0 && s.frames_device == 5000 && s.dropped == 0 && s.frames_in == 5000);
        pc_audio_set_suspended(out, 1); /* idempotent */
        CHECK(pc_audio_stats(out).frames_device == 5000);
        pc_audio_put(out, lr, 1000);
        pc_audio_set_suspended(out, 0);
        s = pc_audio_stats(out);
        CHECK(s.queued_bytes == 0 && s.frames_device == 6000 && s.frames_in == 6000);
        pc_audio_put(out, lr, 100);
        CHECK(pc_audio_test_drain(out, tmp, 100) == 100);
        CHECK(pc_audio_stats(out).queued_bytes == 0);
        CHECK(pc_audio_close(out, 0) == 0);
    }

    /* SDL_OpenAudioDeviceStream gets the 44.1 kHz s16 stereo spec and the callback; gain sets the stream gain. */
    dummy_driver();
    open_calls = gain_calls = 0;
    out = pc_audio_open_with_gain(1, 0, NULL, 0.37f, warn, sizeof(warn));
    CHECK(out != NULL && pc_audio_stats(out).device == 1);
    if (out) {
        CHECK(pc_audio_stats(out).target_frames == PC_AUDIO_TARGET_FRAMES);
        CHECK(open_calls == 1);
        CHECK(opened_spec.format == SDL_AUDIO_S16 && opened_spec.channels == 2 && opened_spec.freq == (int)PC_SOUND_RATE);
        CHECK(opened_callback != NULL && opened_user == out);
        CHECK(gain_calls == 1 && fabsf(last_gain - 0.37f) < 1e-6f);
        CHECK(pc_audio_close(out, 0) == 0);
    }

    /* latency target clamps to 20..180 ms (882..7938 frames), and mute passes gain 0. */
    dummy_driver();
    out = pc_audio_open_with_gain(1, 100, NULL, 0.0f, warn, sizeof(warn));
    CHECK(out != NULL && pc_audio_stats(out).target_frames == 882);
    if (out) {
        CHECK(fabsf(last_gain) < 1e-6f);
        CHECK(pc_audio_close(out, 0) == 0);
    }
    dummy_driver();
    out = pc_audio_open(1, 100000, NULL, warn, sizeof(warn));
    CHECK(out != NULL && pc_audio_stats(out).target_frames == 7938);
    if (out) CHECK(pc_audio_close(out, 0) == 0);

    /* unity gain leaves the stream's own gain alone */
    dummy_driver();
    gain_calls = 0;
    out = pc_audio_open(1, 0, NULL, warn, sizeof(warn));
    CHECK(out != NULL);
    if (out) {
        CHECK(gain_calls == 0);
        pc_audio_test_pause(out, 1);
        {
            Uint64 t0 = SDL_GetTicksNS();
            u32 put = 0, over = 0, k;
            for (k = 0; k < 200; k++) {
                u32 n = 1u + (k * 7919u) % 10000u;
                pc_audio_put(out, lr, n);
                put += n;
                if (pc_audio_stats(out).queued_bytes > PC_AUDIO_QUEUE_CAP_FRAMES * 4u) over++;
            }
            s = pc_audio_stats(out);
            CHECK(SDL_GetTicksNS() - t0 < 2000000000ull);
            CHECK(over == 0);
            CHECK(s.frames_in == put && s.frames_device == 0);
            CHECK(s.queued_bytes == PC_AUDIO_QUEUE_CAP_FRAMES * 4u && s.dropped > 0);
        }
        CHECK(pc_audio_close(out, 0) == 0);
    }

    /* the callback drains an unpaused dummy device; puts never block */
    dummy_driver();
    out = pc_audio_open(1, 0, NULL, warn, sizeof(warn));
    CHECK(out != NULL);
    if (out) {
        for (i = 0; i < 30; i++) {
            pc_audio_put(out, lr, 735);
            SDL_Delay(15);
        }
        s = pc_audio_stats(out);
        CHECK(s.device == 1 && s.frames_in == 30u * 735u);
        CHECK(s.frames_device > 0);
        CHECK(s.frames_in == s.frames_device + s.queued_bytes / 4u + s.dropped);
        CHECK(pc_audio_close(out, 0) == 0);
    }

    /* lifecycle suspend/resume on a real (dummy) device stream: pause, drop stale data, resume and keep playing */
    dummy_driver();
    out = pc_audio_open(1, 0, NULL, warn, sizeof(warn));
    CHECK(out != NULL);
    if (out) {
        pc_audio_put(out, lr, 735);
        SDL_Delay(5);
        pc_audio_set_suspended(out, 1);
        s = pc_audio_stats(out);
        CHECK(s.queued_bytes == 0);
        CHECK(s.frames_in == s.frames_device + s.queued_bytes / 4u + s.dropped);
        pc_audio_set_suspended(out, 0);
        for (i = 0; i < 10; i++) {
            pc_audio_put(out, lr, 735);
            SDL_Delay(10);
        }
        s = pc_audio_stats(out);
        CHECK(s.device == 1);
        CHECK(s.frames_in == s.frames_device + s.queued_bytes / 4u + s.dropped);
        CHECK(pc_audio_close(out, 0) == 0);
    }

    /* a driver that cannot open falls back to the null output with a warning, not NULL */
    CHECK(SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "no-such-driver", SDL_HINT_OVERRIDE));
    warn[0] = 0;
    out = pc_audio_open(1, 0, NULL, warn, sizeof(warn));
    CHECK(out != NULL && pc_audio_stats(out).device == 0 && warn[0] != 0);
    if (out) CHECK(pc_audio_close(out, 0) == 0);
    SDL_ResetHint(SDL_HINT_AUDIO_DRIVER);
    SDL_Quit();

    if (n_failed) { printf("pc-sdl-audio-probe: FAIL (%d of %d)\n", n_failed, n_checks); return 1; }
    printf("pc-sdl-audio-probe: PASS (%d checks; Darwin dummy audio)\n", n_checks);
    return 0;
}
'''

PAD_PROBE = r'''
#include "pad_sdl.h"
#include <SDL3/SDL.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int n_checks, n_failed;
static void check(int ok, const char *what, int line) {
    n_checks++;
    if (!ok) { n_failed++; fprintf(stderr, "pad_probe.c:%d: FAILED: %s\n", line, what); }
}
#define CHECK(c) check((c) != 0, #c, __LINE__)

PcPadSource pc_pad_set_source(PcPadSource source) { (void)source; return NULL; }

#define MAX_ADMITTED 4
static SDL_JoystickID admitted[MAX_ADMITTED];
static int n_admitted;

static bool admit_ours(SDL_JoystickID id, void *user) {
    int i;
    (void)user;
    for (i = 0; i < n_admitted; i++) if (admitted[i] == id) return true;
    return false;
}

static void push_key(SDL_Scancode sc, int down) {
    SDL_Event e;
    memset(&e, 0, sizeof(e));
    e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    e.key.scancode = sc; e.key.down = down != 0;
    pc_pad_sdl_handle_event(&e);
}

static int attach_pad(SDL_Joystick **joy_out, SDL_JoystickID *id_out, const char *name, int admit) {
    SDL_VirtualJoystickDesc desc;
    SDL_Event ev;
    SDL_JoystickID id;

    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = 6;
    desc.nbuttons = 15;
    desc.name = name;
    id = SDL_AttachVirtualJoystick(&desc);
    if (id == 0) return -1;
    *joy_out = SDL_OpenJoystick(id);
    if (*joy_out == NULL) return -1;
    *id_out = id;
    if (admit) {
        CHECK(n_admitted < MAX_ADMITTED);
        if (n_admitted < MAX_ADMITTED) admitted[n_admitted++] = id;
    }
    SDL_UpdateJoysticks();
    while (SDL_PollEvent(&ev)) pc_pad_sdl_handle_event(&ev);
    return 0;
}

static void detach_pad(SDL_Joystick *joy, SDL_JoystickID id) {
    SDL_Event ev;
    SDL_CloseJoystick(joy);
    CHECK(SDL_DetachVirtualJoystick(id));
    SDL_UpdateJoysticks();
    while (SDL_PollEvent(&ev)) pc_pad_sdl_handle_event(&ev);
}

static void trigger_at(SDL_Joystick *joy, SDL_JoystickID id, SDL_GamepadAxis axis, int value) {
    int raw, found = 0;
    for (raw = 2 * value - 32770; raw <= 2 * value - 32764 && !found; raw++) {
        if (raw < -32768 || raw > 32767) continue;
        CHECK(SDL_SetJoystickVirtualAxis(joy, (int)axis, (Sint16)raw));
        SDL_UpdateJoysticks();
        found = SDL_GetGamepadAxis(SDL_GetGamepadFromID(id), axis) == value;
    }
    CHECK(found);
}

int main(void) {
    SDL_Joystick *pa = NULL, *pb = NULL;
    SDL_JoystickID ida = 0, idb = 0;

    CHECK(SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "dummy", SDL_HINT_OVERRIDE));
    CHECK(SDL_SetHintWithPriority(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1", SDL_HINT_OVERRIDE));
    CHECK(SDL_SetHintWithPriority(SDL_HINT_AUTO_UPDATE_JOYSTICKS, "0", SDL_HINT_OVERRIDE));
    CHECK(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD));
    CHECK(strcmp(SDL_GetCurrentVideoDriver(), "dummy") == 0);

    pc_pad_sdl_set_admit_filter(admit_ours, NULL);
    CHECK(attach_pad(&pa, &ida, "mac probe pad", 1) == 0);
    CHECK(pc_pad_sdl_init() == 0);
    CHECK(pc_pad_sdl_gamepad_count() == 1);

    /* keyboard defaults and focus loss */
    CHECK(pc_pad_sdl_mask() == 0);
    push_key(SDL_SCANCODE_Z, 1);
    CHECK((pc_pad_sdl_mask() & PC_PAD_CROSS) != 0);
    push_key(SDL_SCANCODE_RETURN, 1);
    CHECK((pc_pad_sdl_mask() & PC_PAD_START) != 0);
    {
        SDL_Event e;
        memset(&e, 0, sizeof(e));
        e.type = SDL_EVENT_WINDOW_FOCUS_LOST;
        pc_pad_sdl_handle_event(&e);
    }
    CHECK(pc_pad_sdl_mask() == 0);

    /* virtual gamepad buttons, triggers and stick */
    CHECK(SDL_SetJoystickVirtualButton(pa, SDL_GAMEPAD_BUTTON_SOUTH, true));
    SDL_UpdateJoysticks();
    CHECK(pc_pad_sdl_mask() == PC_PAD_CROSS);
    CHECK(SDL_SetJoystickVirtualButton(pa, SDL_GAMEPAD_BUTTON_SOUTH, false));
    CHECK(SDL_SetJoystickVirtualButton(pa, SDL_GAMEPAD_BUTTON_EAST, true));
    SDL_UpdateJoysticks();
    CHECK(pc_pad_sdl_mask() == PC_PAD_CIRCLE);
    CHECK(SDL_SetJoystickVirtualButton(pa, SDL_GAMEPAD_BUTTON_EAST, false));
    trigger_at(pa, ida, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, PC_PAD_SDL_TRIGGER_MIN);
    CHECK(pc_pad_sdl_mask() == PC_PAD_L2);
    trigger_at(pa, ida, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 0);
    CHECK(SDL_SetJoystickVirtualAxis(pa, SDL_GAMEPAD_AXIS_LEFTX, 16000));
    CHECK(SDL_SetJoystickVirtualAxis(pa, SDL_GAMEPAD_AXIS_LEFTY, -16000));
    SDL_UpdateJoysticks();
    CHECK(pc_pad_sdl_mask() == 0);
    CHECK(SDL_SetJoystickVirtualAxis(pa, SDL_GAMEPAD_AXIS_LEFTY, -PC_PAD_SDL_STICK_MIN));
    SDL_UpdateJoysticks();
    CHECK((pc_pad_sdl_mask() & PC_PAD_UP) != 0);
    CHECK(SDL_SetJoystickVirtualAxis(pa, SDL_GAMEPAD_AXIS_LEFTY, 0));
    CHECK(SDL_SetJoystickVirtualAxis(pa, SDL_GAMEPAD_AXIS_LEFTX, 0));
    SDL_UpdateJoysticks();

    /* hot-plug second admitted pad, ORed; unplug removes only its contribution */
    CHECK(attach_pad(&pb, &idb, "mac probe pad 2", 1) == 0);
    CHECK(pc_pad_sdl_gamepad_count() == 2);
    CHECK(SDL_SetJoystickVirtualButton(pa, SDL_GAMEPAD_BUTTON_SOUTH, true));
    CHECK(SDL_SetJoystickVirtualButton(pb, SDL_GAMEPAD_BUTTON_EAST, true));
    SDL_UpdateJoysticks();
    CHECK(pc_pad_sdl_mask() == (PC_PAD_CROSS | PC_PAD_CIRCLE));
    detach_pad(pb, idb);
    CHECK(pc_pad_sdl_gamepad_count() == 1);
    CHECK(pc_pad_sdl_mask() == PC_PAD_CROSS);
    CHECK(SDL_SetJoystickVirtualButton(pa, SDL_GAMEPAD_BUTTON_SOUTH, false));
    SDL_UpdateJoysticks();

    /* binding validation: Escape and F11 stay with the window; gamepad positional names */
    CHECK(pc_pad_sdl_bind(0, PC_PAD_CROSS, "Space") == 0);
    CHECK(pc_pad_sdl_bind(0, PC_PAD_CIRCLE, "Escape") == -1);
    CHECK(pc_pad_sdl_bind(0, PC_PAD_CIRCLE, "F11") == -1);
    CHECK(pc_pad_sdl_bind(1, PC_PAD_CROSS, "east") == 0);
    CHECK(pc_pad_sdl_bind(1, PC_PAD_L2, "left_trigger") == 0);
    CHECK(strcmp(pc_pad_sdl_default_name(0, PC_PAD_START), "Return") == 0);
    CHECK(strcmp(pc_pad_sdl_default_name(1, PC_PAD_L2), "left_trigger") == 0);
    push_key(SDL_SCANCODE_SPACE, 1);
    CHECK((pc_pad_sdl_mask() & PC_PAD_CROSS) != 0);
    push_key(SDL_SCANCODE_SPACE, 0);
    CHECK(SDL_SetJoystickVirtualButton(pa, SDL_GAMEPAD_BUTTON_EAST, true));
    SDL_UpdateJoysticks();
    CHECK((pc_pad_sdl_mask() & PC_PAD_CROSS) != 0);
    CHECK(SDL_SetJoystickVirtualButton(pa, SDL_GAMEPAD_BUTTON_EAST, false));
    SDL_UpdateJoysticks();

    /* touch controls (issue #29): layout/hit-test/script/multitouch mask ORed with the gamepad */
    {
        PcTouchConfig tcfg;
        PcTouchLayout tlayout;
        PcTouchSnapshot tsnap;
        PcTouchRegion r;
        SDL_Event e;
        char script[160];

        pc_touch_config_init(&tcfg);
        pc_pad_sdl_set_touch_config(&tcfg);
        pc_pad_sdl_touch_set_viewport(844, 390, 59, 0, 59, 21);
        CHECK(pc_pad_sdl_touch_enabled());
        CHECK(pc_pad_sdl_touch_state(&tcfg, &tlayout, &tsnap));
        CHECK(tlayout.region[PC_TOUCH_TARGET_CROSS].present);
        r = tlayout.region[PC_TOUCH_TARGET_DPAD];
        memset(&e, 0, sizeof(e));
        e.type = SDL_EVENT_FINGER_DOWN; e.tfinger.touchID = 1; e.tfinger.fingerID = 21;
        e.tfinger.x = r.cx + r.rx * 0.6f; e.tfinger.y = r.cy;
        pc_pad_sdl_handle_event(&e);
        CHECK(pc_pad_sdl_mask() == PC_PAD_RIGHT);
        CHECK(pc_pad_sdl_touch_take_press_edge() != 0);
        CHECK(!pc_pad_sdl_touch_take_press_edge());
        r = tlayout.region[PC_TOUCH_TARGET_CROSS];
        memset(&e, 0, sizeof(e));
        e.type = SDL_EVENT_FINGER_DOWN; e.tfinger.touchID = 1; e.tfinger.fingerID = 22;
        e.tfinger.x = r.cx; e.tfinger.y = r.cy;
        pc_pad_sdl_handle_event(&e);
        CHECK(pc_pad_sdl_mask() == (PC_PAD_RIGHT | PC_PAD_CROSS));
        /* gamepad input coexists (OR) with touch */
        CHECK(SDL_SetJoystickVirtualButton(pa, SDL_GAMEPAD_BUTTON_WEST, true));
        SDL_UpdateJoysticks();
        CHECK(pc_pad_sdl_mask() == (PC_PAD_RIGHT | PC_PAD_CROSS | PC_PAD_SQUARE));
        CHECK(SDL_SetJoystickVirtualButton(pa, SDL_GAMEPAD_BUTTON_WEST, false));
        SDL_UpdateJoysticks();
        CHECK(pc_pad_sdl_mask() == (PC_PAD_RIGHT | PC_PAD_CROSS));
        /* focus loss releases every touch finger */
        memset(&e, 0, sizeof(e)); e.type = SDL_EVENT_WINDOW_FOCUS_LOST;
        pc_pad_sdl_handle_event(&e);
        CHECK(pc_pad_sdl_mask() == 0);
        /* camera/analog layouts and geometry changes release held fingers */
        r = tlayout.region[PC_TOUCH_TARGET_CROSS];
        memset(&e, 0, sizeof(e));
        e.type = SDL_EVENT_FINGER_DOWN; e.tfinger.touchID = 1; e.tfinger.fingerID = 23;
        e.tfinger.x = r.cx; e.tfinger.y = r.cy;
        pc_pad_sdl_handle_event(&e);
        CHECK(pc_pad_sdl_mask() == PC_PAD_CROSS);
        pc_pad_sdl_touch_set_viewport(390, 844, 0, 59, 0, 59);
        CHECK(pc_pad_sdl_mask() == 0);
        (void)pc_pad_sdl_touch_take_dirty();
        /* injection script: down at frame 0, up at frame 1 */
        pc_pad_sdl_touch_set_viewport(844, 390, 59, 0, 59, 21);
        pc_touch_layout_compute(&tcfg, 844.0f, 390.0f, 59.0f, 0.0f, 59.0f, 21.0f, &tlayout);
        r = tlayout.region[PC_TOUCH_TARGET_CROSS];
        snprintf(script, sizeof(script), "0:down:31:%.5f:%.5f;1:up:31", (double)r.cx, (double)r.cy);
        CHECK(pc_pad_sdl_touch_script_load(script) == 0);
        pc_pad_sdl_touch_script_tick();
        CHECK(pc_pad_sdl_mask() == PC_PAD_CROSS);
        pc_pad_sdl_touch_script_tick();
        CHECK(pc_pad_sdl_mask() == 0);
        CHECK(pc_pad_sdl_touch_script_load("bogus") == -1);
        CHECK(pc_pad_sdl_touch_script_load("") == 0);

        /* issue #32: rotary layout through the same SDL finger events + script injection, ORed with gamepad */
        pc_touch_config_init(&tcfg);
        tcfg.layout = PC_TOUCH_LAYOUT_ROTARY;
        tcfg.rotary_threshold = 20;
        tcfg.rotary_deadzone = 0;
        pc_pad_sdl_set_touch_config(&tcfg);
        pc_pad_sdl_touch_set_viewport(844, 390, 59, 0, 59, 21);
        CHECK(pc_pad_sdl_touch_state(&tcfg, &tlayout, &tsnap));
        CHECK(tlayout.region[PC_TOUCH_TARGET_ROTARY].present && !tlayout.region[PC_TOUCH_TARGET_DPAD].present);
        r = tlayout.region[PC_TOUCH_TARGET_ROTARY];
        memset(&e, 0, sizeof(e));
        e.type = SDL_EVENT_FINGER_DOWN; e.tfinger.touchID = 2; e.tfinger.fingerID = 41;
        e.tfinger.x = r.cx + r.rx * 0.70f; e.tfinger.y = r.cy;
        pc_pad_sdl_handle_event(&e);
        CHECK(pc_pad_sdl_mask() == PC_PAD_RIGHT);
        (void)pc_pad_sdl_touch_take_press_edge();
        e.type = SDL_EVENT_FINGER_MOTION;
        e.tfinger.x = r.cx + cosf(0.44f) * 0.70f * r.rx; e.tfinger.y = r.cy + sinf(0.44f) * 0.70f * r.ry;
        pc_pad_sdl_handle_event(&e);
        CHECK((pc_pad_sdl_mask() & (PC_PAD_RIGHT | PC_PAD_DOWN | PC_PAD_R1)) == (PC_PAD_RIGHT | PC_PAD_DOWN | PC_PAD_R1));
        CHECK(pc_pad_sdl_touch_take_press_edge() != 0);   /* camera direction engage haptic */
        CHECK(!pc_pad_sdl_touch_take_press_edge());
        r = tlayout.region[PC_TOUCH_TARGET_CROSS];
        memset(&e, 0, sizeof(e));
        e.type = SDL_EVENT_FINGER_DOWN; e.tfinger.touchID = 2; e.tfinger.fingerID = 42;
        e.tfinger.x = r.cx; e.tfinger.y = r.cy;
        pc_pad_sdl_handle_event(&e);
        CHECK((pc_pad_sdl_mask() & (PC_PAD_RIGHT | PC_PAD_DOWN | PC_PAD_R1 | PC_PAD_CROSS)) ==
              (PC_PAD_RIGHT | PC_PAD_DOWN | PC_PAD_R1 | PC_PAD_CROSS));
        CHECK(SDL_SetJoystickVirtualButton(pa, SDL_GAMEPAD_BUTTON_WEST, true));
        SDL_UpdateJoysticks();
        CHECK((pc_pad_sdl_mask() & PC_PAD_SQUARE) != 0);
        CHECK(SDL_SetJoystickVirtualButton(pa, SDL_GAMEPAD_BUTTON_WEST, false));
        SDL_UpdateJoysticks();
        /* focus loss clears the rotary latch, direction and face finger */
        memset(&e, 0, sizeof(e)); e.type = SDL_EVENT_WINDOW_FOCUS_LOST;
        pc_pad_sdl_handle_event(&e);
        CHECK(pc_pad_sdl_mask() == 0);
        /* rotary script injection: down + twist at frame 0 engages R1, pulse tick toggles later */
        tcfg.rotary_camera = PC_TOUCH_CAMERA_PULSE;
        tcfg.rotary_pulse_period = 4;
        tcfg.rotary_pulse_duty = 50;
        pc_pad_sdl_set_touch_config(&tcfg);
        pc_pad_sdl_touch_set_viewport(844, 390, 59, 0, 59, 21);
        pc_touch_layout_compute(&tcfg, 844.0f, 390.0f, 59.0f, 0.0f, 59.0f, 21.0f, &tlayout);
        r = tlayout.region[PC_TOUCH_TARGET_ROTARY];
        snprintf(script, sizeof(script), "0:down:43:%.5f:%.5f;0:move:43:%.5f:%.5f;1:up:43",
                 (double)(r.cx + r.rx * 0.7f), (double)r.cy,
                 (double)(r.cx + cosf(0.44f) * 0.7f * r.rx), (double)(r.cy + sinf(0.44f) * 0.7f * r.ry));
        CHECK(pc_pad_sdl_touch_script_load(script) == 0);
        pc_pad_sdl_touch_script_tick();
        CHECK((pc_pad_sdl_mask() & PC_PAD_R1) != 0);
        CHECK(pc_pad_sdl_touch_take_press_edge());
        pc_pad_sdl_touch_tick();
        CHECK((pc_pad_sdl_mask() & PC_PAD_R1) != 0);   /* phase 1 of 2 on */
        CHECK(!pc_pad_sdl_touch_take_press_edge());    /* pulse does not re-trigger haptics */
        pc_pad_sdl_touch_tick();
        CHECK((pc_pad_sdl_mask() & PC_PAD_R1) == 0);   /* phase 2 off */
        pc_pad_sdl_touch_script_tick();                /* frame 1: up releases everything */
        CHECK(pc_pad_sdl_mask() == 0);
        CHECK(pc_pad_sdl_touch_script_load("") == 0);
        pc_pad_sdl_set_touch_config(NULL);
    }

    /* native motion controls (issue #33): mapper mask ORed with touch/gamepad, haptic edges, release_all */
    {
        PcMotionConfig mcfg;
        PcMotionSample ms;
        PcMotionSnapshot msnap;
        PcTouchConfig tcfg;
        PcTouchLayout tlayout;
        PcTouchSnapshot tsnap;
        PcTouchRegion tr;
        SDL_Event e;

        memset(&ms, 0, sizeof(ms));
        ms.orientation = PC_MOTION_ORIENTATION_LANDSCAPE_LEFT;
        ms.valid = 1;
        ms.gravity_x = 1.0f; ms.gravity_y = 0.0f; ms.gravity_z = 0.0f;
        pc_motion_config_init(&mcfg);
        mcfg.enabled = 1;
        mcfg.mode = PC_MOTION_MODE_MOVE;
        mcfg.smoothing_ms = 0;
        mcfg.tilt_deadzone = 5;
        mcfg.tilt_hysteresis = 2;
        pc_pad_sdl_set_motion_config(&mcfg);
        CHECK(pc_pad_sdl_motion_enabled());
        CHECK(pc_pad_sdl_motion_update(&ms, 1.0f / 60.0f) == 0);
        CHECK(pc_pad_sdl_mask() == 0);
        ms.gravity_x = cosf(12.0f * 3.14159265f / 180.0f);
        ms.gravity_y = sinf(12.0f * 3.14159265f / 180.0f);
        CHECK(pc_pad_sdl_motion_update(&ms, 1.0f / 60.0f) == PC_PAD_RIGHT);
        CHECK(pc_pad_sdl_mask() == PC_PAD_RIGHT);
        CHECK(pc_pad_sdl_motion_take_haptic_edge());
        CHECK(!pc_pad_sdl_motion_take_haptic_edge());
        CHECK(pc_pad_sdl_motion_state(&mcfg, &msnap) && (msnap.mask & PC_PAD_RIGHT));
        /* touch finger Cross is ORed with motion right */
        pc_touch_config_init(&tcfg);
        pc_pad_sdl_set_touch_config(&tcfg);
        pc_pad_sdl_touch_set_viewport(844, 390, 59, 0, 59, 21);
        CHECK(pc_pad_sdl_touch_state(&tcfg, &tlayout, &tsnap));
        tr = tlayout.region[PC_TOUCH_TARGET_CROSS];
        memset(&e, 0, sizeof(e));
        e.type = SDL_EVENT_FINGER_DOWN; e.tfinger.touchID = 3; e.tfinger.fingerID = 51;
        e.tfinger.x = tr.cx; e.tfinger.y = tr.cy;
        pc_pad_sdl_handle_event(&e);
        CHECK(pc_pad_sdl_mask() == (PC_PAD_RIGHT | PC_PAD_CROSS));
        /* gamepad Square is ORed too */
        CHECK(SDL_SetJoystickVirtualButton(pa, SDL_GAMEPAD_BUTTON_WEST, true));
        SDL_UpdateJoysticks();
        CHECK(pc_pad_sdl_mask() == (PC_PAD_RIGHT | PC_PAD_CROSS | PC_PAD_SQUARE));
        CHECK(SDL_SetJoystickVirtualButton(pa, SDL_GAMEPAD_BUTTON_WEST, false));
        SDL_UpdateJoysticks();
        pc_pad_sdl_release_all();
        CHECK(pc_pad_sdl_mask() == 0);
        /* physical lift -> Cross (jump) gesture through the same pad mask */
        mcfg.mode = PC_MOTION_MODE_OFF;
        mcfg.lift_threshold = 35;
        mcfg.lift_confirm_frames = 2;
        mcfg.gesture_hold_ms = 90;
        pc_pad_sdl_set_motion_config(&mcfg);
        memset(&ms, 0, sizeof(ms));
        ms.orientation = PC_MOTION_ORIENTATION_LANDSCAPE_LEFT; ms.valid = 1;
        ms.gravity_x = 1.0f;
        pc_pad_sdl_motion_recenter();
        pc_pad_sdl_motion_update(&ms, 1.0f / 60.0f);
        ms.accel_x = -0.5f;
        CHECK(pc_pad_sdl_motion_update(&ms, 1.0f / 60.0f) == 0);
        CHECK(pc_pad_sdl_motion_update(&ms, 1.0f / 60.0f) == PC_PAD_CROSS);
        CHECK(pc_pad_sdl_mask() == PC_PAD_CROSS);
        CHECK(pc_pad_sdl_motion_take_haptic_edge());
        pc_pad_sdl_motion_release_all();
        CHECK(pc_pad_sdl_mask() == 0);
        pc_pad_sdl_set_motion_config(NULL);
        CHECK(!pc_pad_sdl_motion_enabled());
    }

    detach_pad(pa, ida);
    CHECK(pc_pad_sdl_gamepad_count() == 0);
    CHECK(pc_pad_sdl_mask() == 0);
    pc_pad_sdl_quit();
    SDL_Quit();

    if (n_failed) { printf("pc-sdl-pad-probe: FAIL (%d of %d)\n", n_failed, n_checks); return 1; }
    printf("pc-sdl-pad-probe: PASS (%d checks; Darwin dummy video, virtual gamepad)\n", n_checks);
    return 0;
}
'''

SDL_SOURCES = ["src/pc/sdl/video.c", "src/pc/sdl/pad_sdl.c", "src/pc/runtime/touch_pad.c", "src/pc/runtime/motion_pad.c", "src/pc/runtime/pc_log.c", "src/pc/sdl/app_identity.c",
               "src/pc/gpu/presenter.c", "src/pc/gpu/temporal.c", "src/pc/gpu/cap_policy.c",
               "src/pc/gpu/gpu_front.c", "src/pc/gpu/flicker.c", "src/pc/gpu/gpu_soft.c",
               "src/pc/gpu/gpu_classic.c", "src/pc/gpu/metal/metal_presenter.mm"]


def test_darwin_video_object_has_no_x11_fork_probe_or_egl_hint(tmp_path):
    if CLANG is None or NM is None:
        pytest.skip("clang and nm are needed")
    obj = tmp_path / "video.o"
    cmd = [CLANG, *DARWIN_FLAGS, *sdl_cflags(), "-c", str(ROOT / "src/pc/sdl/video.c"), "-o", str(obj)]
    r = run(cmd)
    assert r.returncode == 0, r.stderr
    undefined = run([NM, "-u", str(obj)])
    assert undefined.returncode == 0, undefined.stderr
    names = {line.split()[-1] for line in undefined.stdout.splitlines() if line.strip()}
    assert "_fork" not in names and "_waitpid" not in names, names
    assert b"SDL_VIDEO_FORCE_EGL" not in obj.read_bytes()     # the Linux X11/EGL retry hint is compiled out on macOS


def test_video_dummy_window_pacing_filter_fullscreen_and_pad_events(tmp_path):
    prog = compile_probe(tmp_path, "video_probe", VIDEO_RUNTIME_PROBE, SDL_SOURCES)
    p = run([str(prog)], env={**os.environ, "SDL_VIDEO_DRIVER": "dummy", "SDL_RENDER_DRIVER": "software"})
    assert p.returncode == 0, p.stdout + p.stderr
    assert "pc-sdl-video-probe: PASS" in p.stdout


@pytest.mark.parametrize("failures", range(4))
def test_darwin_video_startup_retries_without_egl_hint(tmp_path, failures):
    prog = compile_probe(
        tmp_path, "fallback_probe", VIDEO_FALLBACK_PROBE, SDL_SOURCES,
        defines=["-DSDL_CreateWindowAndRenderer=probe_CreateWindowAndRenderer",
                 "-DSDL_SetHintWithPriority=probe_SetHintWithPriority",
                 "-DSDL_SetTextureScaleMode=probe_SetTextureScaleMode"])
    p = run([str(prog), "fallback", str(failures)])
    assert p.returncode == 0, p.stdout + p.stderr
    assert "pc-sdl-fallback-probe: PASS" in p.stdout
    if failures == 0:
        assert "startup=default" in p.stderr
    elif failures == 1:
        assert "startup=retry" in p.stderr
    elif failures == 2:
        assert "startup=software" in p.stderr
    else:
        assert "injected backend failure" in (p.stdout + p.stderr)
    assert "startup=EGL" not in p.stderr and "software/EGL" not in p.stderr


def test_darwin_video_filter_and_renderer_modes(tmp_path):
    prog = compile_probe(
        tmp_path, "filter_probe", VIDEO_FALLBACK_PROBE, SDL_SOURCES,
        defines=["-DSDL_CreateWindowAndRenderer=probe_CreateWindowAndRenderer",
                 "-DSDL_SetHintWithPriority=probe_SetHintWithPriority",
                 "-DSDL_SetTextureScaleMode=probe_SetTextureScaleMode"])
    p = run([str(prog), "filter"], env={**os.environ, "SDL_VIDEO_DRIVER": "dummy"})
    assert p.returncode == 0, p.stdout + p.stderr
    assert "pc-sdl-fallback-probe: PASS" in p.stdout


def test_darwin_pacing_with_synthetic_clock(tmp_path):
    """Run the existing tests/pc_pacing.c fixture on Darwin by renaming the SDL clock/present calls in video.c at compile
    time (Apple ld has no GNU --wrap); the fixture's __real_SDL_RenderPresent forwards to SDL_RenderPresent."""
    if CLANG is None:
        pytest.skip("no clang/cc")
    forwarder = tmp_path / "pacing-forwarder.c"
    forwarder.write_text(r'''
#undef SDL_RenderPresent
#include <SDL3/SDL.h>
bool __real_SDL_RenderPresent(SDL_Renderer *renderer) { return SDL_RenderPresent(renderer); }
''')
    stub = tmp_path / "pacing-stub.c"
    stub.write_text(r'''
#include "pad.h"
PcPadSource pc_pad_set_source(PcPadSource source) { (void)source; return NULL; }
unsigned char g_arena[4];
unsigned char g_arena_end[4];
void ps1_fatal(const char *fmt, ...) { (void)fmt; __builtin_trap(); }
''')
    exe = tmp_path / "pacing"
    defines = ["-DSDL_GetTicksNS=__wrap_SDL_GetTicksNS", "-DSDL_DelayNS=__wrap_SDL_DelayNS",
               "-DSDL_RenderPresent=__wrap_SDL_RenderPresent"]
    sources = [str(ROOT / "tests/pc_pacing.c"), str(ROOT / "src/pc/sdl/video.c"), str(ROOT / "src/pc/sdl/pad_sdl.c"),
               str(ROOT / "src/pc/runtime/touch_pad.c"), str(ROOT / "src/pc/runtime/motion_pad.c"), str(ROOT / "src/pc/runtime/pc_log.c"),
               str(ROOT / "src/pc/sdl/app_identity.c"), str(ROOT / "src/pc/gpu/presenter.c"),
               str(ROOT / "src/pc/gpu/temporal.c"), str(ROOT / "src/pc/gpu/cap_policy.c"),
               str(ROOT / "src/pc/gpu/gpu_front.c"), str(ROOT / "src/pc/gpu/flicker.c"),
               str(ROOT / "src/pc/gpu/gpu_soft.c"), str(ROOT / "src/pc/gpu/gpu_classic.c"),
               str(ROOT / "src/pc/gpu/metal/metal_presenter.mm"), str(forwarder), str(stub)]
    base_flags = [f for f in DARWIN_FLAGS if not f.startswith("-std=")]
    objects = []
    for i, path in enumerate(sources):
        objcxx = path.endswith((".mm", ".m"))
        flags = [CLANG, *base_flags, "-std=gnu++17" if objcxx else "-std=gnu17",
                 *([] if objcxx else defines), *sdl_cflags()]
        obj = tmp_path / f"pacing-{i}.o"
        r = run([*flags, "-c", path, "-o", str(obj)])
        assert r.returncode == 0, r.stderr
        objects.append(str(obj))
    cmd = [CLANG, *base_flags, *objects, *sdl_libs(), *METAL_LIBS, "-lm", "-o", str(exe)]
    r = run(cmd)
    assert r.returncode == 0, r.stderr
    for args in ((), ("--renderer-stall",)):
        p = run([str(exe), *args])
        assert p.returncode == 0, p.stdout + p.stderr
        assert "pc-pacing: PASS" in p.stdout


def test_darwin_audio_dummy_device_latency_gain_mute_and_fallback(tmp_path):
    prog = compile_probe(
        tmp_path, "audio_probe", AUDIO_PROBE, ["src/pc/sdl/audio.c"],
        defines=["-DSDL_OpenAudioDeviceStream=probe_OpenAudioDeviceStream",
                 "-DSDL_SetAudioStreamGain=probe_SetAudioStreamGain"])
    p = run([str(prog)])
    assert p.returncode == 0, p.stdout + p.stderr
    assert "pc-sdl-audio-probe: PASS" in p.stdout


def test_darwin_pad_sdl_keyboard_and_virtual_gamepad_on_dummy(tmp_path):
    prog = compile_probe(tmp_path, "pad_probe", PAD_PROBE, ["src/pc/sdl/pad_sdl.c", "src/pc/runtime/touch_pad.c", "src/pc/runtime/motion_pad.c"])
    p = run([str(prog)])
    assert p.returncode == 0, p.stdout + p.stderr
    assert "pc-sdl-pad-probe: PASS" in p.stdout


def test_darwin_cocoa_renderers_fullscreen_and_events(tmp_path):
    prog = compile_probe(tmp_path, "cocoa_probe", COCOA_PROBE, SDL_SOURCES)
    env = {**os.environ, "SDL_VIDEO_MAC_FULLSCREEN_SPACES": "0"}
    env.pop("SDL_VIDEO_DRIVER", None)
    env.pop("SDL_VIDEODRIVER", None)
    env.pop("SDL_RENDER_DRIVER", None)
    p = run([str(prog)], env=env)
    if p.returncode == 77 or "pc-sdl-cocoa-probe: SKIP" in p.stdout:
        pytest.skip("no macOS window server available for Cocoa video")
    assert p.returncode == 0, p.stdout + p.stderr
    assert "pc-sdl-cocoa-probe: PASS" in p.stdout
    assert "driver=cocoa" in p.stdout
    print([line for line in p.stdout.splitlines() if line.startswith("default_renderer=")])


@pytest.mark.skipif(not (ROOT / "build/pc/pc_padinput").is_file(), reason="build/pc/pc_padinput not built")
def test_built_pc_padinput_runs_on_darwin_dummy_video():
    p = run([str(ROOT / "build/pc/pc_padinput")], env={**os.environ, "SDL_VIDEO_DRIVER": "dummy",
                                                        "SDL_RENDER_DRIVER": "software"})
    assert p.returncode == 0, p.stdout + p.stderr
    assert "pc-padinput: PASS" in p.stdout


@pytest.mark.skipif(not ((ROOT / "build/pc/pc_xaplay").is_file() and (ROOT / "build/pc/pc_xatest").is_file()),
                    reason="build/pc/pc_xaplay and pc_xatest not built")
def test_built_pc_xaplay_runs_on_darwin_dummy_audio():
    p = run([str(ROOT / "build/pc/pc_xatest")])
    assert p.returncode == 0, p.stdout + p.stderr
    args = (ROOT / "build/pc/xatest-work/play.args").read_text().split()
    env = {k: v for k, v in os.environ.items() if k not in ("SDL_AUDIO_DRIVER", "SDL_AUDIODRIVER")}
    p = run([str(ROOT / "build/pc/pc_xaplay"), "--dummy", *args], env=env)
    assert p.returncode == 0, p.stdout + p.stderr
    assert "pc-xaplay: PASS" in p.stdout
