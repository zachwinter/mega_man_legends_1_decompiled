"""Generic settings registry (issue #34): defaults, descriptors, validation parity with user_config.c, touch/motion
set_option parity, save/load round-trip, reset behavior and live/restart apply dispatch. Pure C, no game data."""
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
CC = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")

SETTINGS_PROBE = r'''
#include "settings_registry.h"
#include "user_config.h"
#include "user_paths.h"
#include "touch_pad.h"
#include "motion_pad.h"
#include "pad.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; fprintf(stderr, "settings_probe: FAILED: %s (line %d)\n", #c, __LINE__); } } while (0)

int pc_user_renderer_available(const char *name) {
    return strcmp(name, "auto") == 0 || strcmp(name, "software") == 0;
}

static const char *const touch_keys[] = {
    "enabled", "opacity", "scale", "layout", "deadzone", "lefty", "camera_drag", "haptic",
    "rotary_gain", "rotary_threshold", "rotary_hysteresis", "rotary_deadzone", "rotary_activation",
    "rotary_invert", "rotary_camera", "rotary_pulse_period", "rotary_pulse_duty"
};
static const char *const motion_keys[] = {
    "enabled", "mode", "camera_source", "tilt_sensitivity", "tilt_full_scale", "tilt_deadzone",
    "tilt_hysteresis", "invert_x", "invert_y", "smoothing_ms", "rotation_full_scale",
    "camera_sensitivity", "camera_threshold", "camera_hysteresis", "camera_pulse",
    "camera_pulse_period", "camera_pulse_duty", "recenter_on_start", "debug", "debug_interval",
    "gesture_hold_ms", "lift_button", "lift_threshold", "lift_confirm_frames", "lift_cooldown_ms",
    "shake_button", "shake_threshold", "shake_window_ms", "shake_cooldown_ms", "twist_button",
    "twist_threshold", "twist_cooldown_ms", "flick_button", "flick_threshold", "flick_cooldown_ms"
};

static void test_sections_and_coverage(void) {
    int i, j;
    const char *sections[PC_SETTING_SECTION_COUNT] = {"touch", "motion", "display", "audio", "system"};

    CHECK(pc_settings_section_count() == PC_SETTING_SECTION_COUNT);
    for (i = 0; i < PC_SETTING_SECTION_COUNT; i++) {
        const PcSettingSectionDescriptor *s = pc_settings_section(i);
        CHECK(s != NULL && s->section == i && strcmp(s->id, sections[i]) == 0);
        CHECK(s != NULL && s->title != NULL && s->title[0] != 0 && s->subtitle != NULL);
    }
    CHECK(pc_settings_section(-1) == NULL && pc_settings_section(PC_SETTING_SECTION_COUNT) == NULL);
    CHECK(pc_settings_count() > 60);
    CHECK(pc_settings_at(-1) == NULL && pc_settings_at(pc_settings_count()) == NULL);
    for (i = 0; i < pc_settings_count(); i++) {
        const PcSettingDescriptor *d = pc_settings_at(i);
        CHECK(d != NULL && d->label != NULL && d->help != NULL && d->group != NULL && d->unit != NULL);
        CHECK(d->section >= 0 && d->section < PC_SETTING_SECTION_COUNT);
        CHECK(d->apply == PC_SETTING_APPLY_LIVE || d->apply == PC_SETTING_APPLY_RESTART);
        if (d->kind == PC_SETTING_KIND_ENUM) CHECK(d->choices != NULL && d->choice_count >= 2);
        if (d->kind == PC_SETTING_KIND_INT) CHECK(d->min <= d->max && d->step >= 1 || (d->min == 0 && d->max == 0));
        if (d->kind == PC_SETTING_KIND_ACTION) CHECK(d->action != PC_SETTING_ACTION_NONE && d->ini_section[0] == 0);
        else CHECK(d->ini_section[0] != 0 && d->key[0] != 0 && d->default_value != NULL);
        for (j = 0; j < i; j++) {
            const PcSettingDescriptor *o = pc_settings_at(j);
            if (d->kind != PC_SETTING_KIND_ACTION && o->kind != PC_SETTING_KIND_ACTION) {
                CHECK(!(strcmp(d->ini_section, o->ini_section) == 0 && strcmp(d->key, o->key) == 0));
            }
        }
    }
    for (i = 0; i < (int)(sizeof(touch_keys) / sizeof(touch_keys[0])); i++) {
        int idx = pc_settings_find("touch", touch_keys[i]);
        CHECK(idx >= 0 && pc_settings_at(idx)->section == PC_SETTING_SECTION_TOUCH);
        if (idx >= 0) CHECK(pc_settings_at(idx)->kind != PC_SETTING_KIND_ACTION);
    }
    for (i = 0; i < (int)(sizeof(motion_keys) / sizeof(motion_keys[0])); i++) {
        int idx = pc_settings_find("motion", motion_keys[i]);
        CHECK(idx >= 0 && pc_settings_at(idx)->section == PC_SETTING_SECTION_MOTION);
    }
    /* Motion has 35 fields in user_config (34 listed above plus enabled counted once) + recenter action. */
    CHECK(strcmp(motion_keys[0], "enabled") == 0 && strcmp(motion_keys[34], "flick_cooldown_ms") == 0);
    for (i = 0; i < (int)(sizeof(touch_keys) / sizeof(touch_keys[0])); i++) {
        /* every touch key appears exactly once */
        int count = 0;
        for (j = 0; j < pc_settings_count(); j++) {
            const PcSettingDescriptor *d = pc_settings_at(j);
            if (d->section == PC_SETTING_SECTION_TOUCH && d->ini_section[0] &&
                strcmp(d->key, touch_keys[i]) == 0) count++;
        }
        CHECK(count == 1);
    }
    CHECK(pc_settings_find("touch", "no_such_key") < 0);
    CHECK(pc_settings_find("nope", "enabled") < 0);
    CHECK(pc_settings_find_action(PC_SETTING_ACTION_RECENTER_MOTION) != NULL);
    CHECK(pc_settings_find_action(PC_SETTING_ACTION_REPLACE_DISC) != NULL);
    {
        const char *display_keys[] = {"filter", "fit", "renderer", "presenter", "gpu_renderer", "gpu_scale",
                                      "upscaler", "upscale_quality", "fix_flicker"};
        for (i = 0; i < (int)(sizeof(display_keys) / sizeof(display_keys[0])); i++) {
            CHECK(pc_settings_find("display", display_keys[i]) >= 0);
            CHECK(pc_settings_is_restart(pc_settings_find("display", display_keys[i])));
        }
        CHECK(pc_settings_find("audio", "volume") >= 0 && pc_settings_is_live(pc_settings_find("audio", "volume")));
        CHECK(pc_settings_find("audio", "mute") >= 0 && pc_settings_is_live(pc_settings_find("audio", "mute")));
        CHECK(pc_settings_find("audio", "volume") >= 0 && !pc_settings_is_restart(pc_settings_find("audio", "volume")));
        CHECK(pc_settings_find("game", "audio_latency") >= 0 &&
              pc_settings_is_restart(pc_settings_find("game", "audio_latency")));
    }
}

static void test_defaults_reset_and_validation(void) {
    PcUserConfig config, defaults;
    char value[128], err[256];
    int i;

    pc_user_config_init(&defaults);
    pc_user_config_init(&config);
    for (i = 0; i < pc_settings_count(); i++) {
        const PcSettingDescriptor *d = pc_settings_at(i);
        if (d->kind == PC_SETTING_KIND_ACTION) continue;
        CHECK(pc_settings_get(&config, i, value, sizeof(value)) == 0);
        CHECK(strcmp(value, d->default_value) == 0);
        CHECK(pc_settings_valid(&config, err, sizeof(err)) == 0);
    }
    CHECK(pc_settings_valid(NULL, err, sizeof(err)) == -1 && err[0] != 0);

    /* set a valid non-default on every value descriptor and check reset restores the default */
    for (i = 0; i < pc_settings_count(); i++) {
        const PcSettingDescriptor *d = pc_settings_at(i);
        char alt[64] = "", got[128];
        if (d->kind == PC_SETTING_KIND_ACTION) continue;
        if (d->kind == PC_SETTING_KIND_BOOL) {
            strcpy(alt, strcmp(d->default_value, "1") == 0 || strcmp(d->default_value, "true") == 0 ? "0" : "1");
        } else if (d->kind == PC_SETTING_KIND_ENUM) {
            int pick = -1;
            int j;
            for (j = 0; j < d->choice_count; j++) if (strcmp(d->choices[j], d->default_value) != 0) { pick = j; break; }
            CHECK(pick >= 0);
            if (pick >= 0) strcpy(alt, d->choices[pick]);
        } else if (d->kind == PC_SETTING_KIND_INT) {
            snprintf(alt, sizeof(alt), "%d", d->min != 0 ? d->min : (d->max != 0 ? d->max : 1));
            if (strcmp(alt, d->default_value) == 0) snprintf(alt, sizeof(alt), "%d", d->min);
        } else {
            continue;
        }
        CHECK(pc_settings_set(&config, i, alt) == 0);
        CHECK(pc_settings_get(&config, i, got, sizeof(got)) == 0);
        if (d->kind == PC_SETTING_KIND_BOOL) {
            CHECK(strcmp(got, "1") == 0 || strcmp(got, "true") == 0 || strcmp(got, "0") == 0 || strcmp(got, "false") == 0);
        } else {
            CHECK(strcmp(got, alt) == 0);
        }
        CHECK(pc_settings_reset(&config, i) == 0);
        CHECK(pc_settings_get(&config, i, got, sizeof(got)) == 0);
        CHECK(strcmp(got, d->default_value) == 0);
    }

    /* invalid values leave the config unchanged */
    for (i = 0; i < pc_settings_count(); i++) {
        const PcSettingDescriptor *d = pc_settings_at(i);
        char before[128], after[128];
        if (d->kind == PC_SETTING_KIND_ACTION) continue;
        pc_settings_get(&config, i, before, sizeof(before));
        if (d->kind == PC_SETTING_KIND_BOOL) CHECK(pc_settings_set(&config, i, "2") == -1);
        else if (d->kind == PC_SETTING_KIND_ENUM) CHECK(pc_settings_set(&config, i, "bogus") == -1);
        else if (d->kind == PC_SETTING_KIND_INT) {
            char bad[64];
            if (d->max > 0 && d->max < 1000000000) {
                snprintf(bad, sizeof(bad), "%d", d->max + 1);
                CHECK(pc_settings_set(&config, i, bad) == -1);
            }
            if (d->min > 0) {
                snprintf(bad, sizeof(bad), "%d", d->min - 1);
                CHECK(pc_settings_set(&config, i, bad) == -1);
            }
            CHECK(pc_settings_set(&config, i, "12junk") == -1);
            CHECK(pc_settings_set(&config, i, "-5") == -1 || d->min < 0);
        }
        pc_settings_get(&config, i, after, sizeof(after));
        CHECK(strcmp(before, after) == 0);
    }
    CHECK(pc_settings_set(&config, pc_settings_find("touch", "opacity"), NULL) == -1);
    CHECK(pc_settings_set(&config, pc_settings_action_index(PC_SETTING_ACTION_RECENTER_MOTION), "1") == -1);
    CHECK(pc_settings_get(&config, pc_settings_action_index(PC_SETTING_ACTION_RECENTER_MOTION), value, sizeof(value)) == -1);

    /* reset_all resets registry options but preserves disc/cards/bindings/recents */
    pc_user_config_init(&config);
    config.disc[0] = 'D'; config.card1[0] = 'C'; strcpy(config.keyboard[0], "K"); strcpy(config.recent[0], "R");
    pc_settings_set(&config, pc_settings_find("touch", "opacity"), "80");
    pc_settings_set(&config, pc_settings_find("motion", "enabled"), "1");
    pc_settings_set(&config, pc_settings_find("audio", "volume"), "30");
    pc_settings_reset_all(&config);
    CHECK(config.touch_opacity == 55 && config.motion_enabled == 0 && config.volume == 100);
    CHECK(config.disc[0] == 'D' && config.card1[0] == 'C' && config.keyboard[0][0] == 'K' && config.recent[0][0] == 'R');
    pc_settings_set(&config, pc_settings_find("touch", "opacity"), "80");
    CHECK(pc_settings_reset_section(&config, PC_SETTING_SECTION_TOUCH) == 0 && config.touch_opacity == 55);

    /* validation catches a raw struct value outside the parser range */
    pc_user_config_init(&config);
    config.touch_opacity = 0;
    CHECK(pc_settings_valid(&config, err, sizeof(err)) == -1 && strstr(err, "touch.opacity") != NULL);
    pc_user_config_init(&config);
    strcpy(config.motion_mode, "spin");
    CHECK(pc_settings_valid(&config, err, sizeof(err)) == -1 && strstr(err, "motion.mode") != NULL);
}

static void test_touch_motion_parity_and_save_load(void) {
    PcUserConfig config;
    PcTouchConfig tc;
    PcMotionConfig mc;
    int i;
    char err[256];

    for (i = 0; i < pc_settings_count(); i++) {
        const PcSettingDescriptor *d = pc_settings_at(i);
        PcUserConfig one, two;
        PcTouchConfig tc_one, tc_two;
        PcMotionConfig mc_one, mc_two;
        char val[128];
        int got;

        if (d->section != PC_SETTING_SECTION_TOUCH && d->section != PC_SETTING_SECTION_MOTION) continue;
        if (d->kind == PC_SETTING_KIND_ACTION) continue;
        pc_user_config_init(&one);
        pc_user_config_init(&two);
        if (pc_settings_get(&one, i, val, sizeof(val)) != 0) { CHECK(0); continue; }
        CHECK(pc_settings_set(&one, i, val) == 0);
        if (d->section == PC_SETTING_SECTION_TOUCH) {
            tc_one = pc_settings_touch_config(&two);
            got = pc_touch_config_set_option(&tc_one, d->key, val);
            CHECK(got == 1);
        } else {
            mc_one = pc_settings_motion_config(&two);
            got = pc_motion_config_set_option(&mc_one, d->key, val);
            CHECK(got == 1);
        }
        CHECK(pc_settings_set(&one, i, "not-a-value") == -1);
        if (d->section == PC_SETTING_SECTION_TOUCH) {
            tc_two = pc_settings_touch_config(&one);
            CHECK(pc_touch_config_set_option(&tc_two, d->key, "not-a-value") == 0);
        } else {
            mc_two = pc_settings_motion_config(&one);
            CHECK(pc_motion_config_set_option(&mc_two, d->key, "not-a-value") == 0);
        }
    }

    /* save/load round-trip of every changed value through config.ini */
    pc_user_config_init(&config);
    CHECK(pc_settings_set(&config, pc_settings_find("touch", "layout"), "rotary") == 0);
    CHECK(pc_settings_set(&config, pc_settings_find("touch", "opacity"), "80") == 0);
    CHECK(pc_settings_set(&config, pc_settings_find("touch", "rotary_camera"), "pulse") == 0);
    CHECK(pc_settings_set(&config, pc_settings_find("motion", "enabled"), "1") == 0);
    CHECK(pc_settings_set(&config, pc_settings_find("motion", "mode"), "both") == 0);
    CHECK(pc_settings_set(&config, pc_settings_find("motion", "lift_button"), "triangle") == 0);
    CHECK(pc_settings_set(&config, pc_settings_find("display", "upscaler"), "fsr1") == 0);
    CHECK(pc_settings_set(&config, pc_settings_find("display", "fix_flicker"), "on") == 0);
    CHECK(pc_settings_set(&config, pc_settings_find("display", "gpu_scale"), "3") == 0);
    CHECK(pc_settings_set(&config, pc_settings_find("game", "fullscreen"), "true") == 0);
    CHECK(pc_settings_set(&config, pc_settings_find("audio", "volume"), "37") == 0);
    CHECK(pc_settings_set(&config, pc_settings_find("audio", "mute"), "1") == 0);
    {
        char path[256], text[128];
        FILE *f;
        PcUserConfig loaded;
        snprintf(path, sizeof(path), "%s/config.ini", getenv("MML_TEST_TMP"));
        CHECK(pc_settings_save(path, &config, err, sizeof(err)) == 0);
        CHECK(pc_settings_load(path, &loaded, err, sizeof(err)) == 0);
        for (i = 0; i < pc_settings_count(); i++) {
            const PcSettingDescriptor *d = pc_settings_at(i);
            char a[128], b[128];
            if (d->kind == PC_SETTING_KIND_ACTION) continue;
            CHECK(pc_settings_get(&config, i, a, sizeof(a)) == 0);
            CHECK(pc_settings_get(&loaded, i, b, sizeof(b)) == 0);
            CHECK(strcmp(a, b) == 0);
        }
        f = fopen(path, "rb");
        CHECK(f != NULL);
        if (f != NULL) {
            CHECK(fread(text, 1, sizeof(text) - 1, f) > 0);
            fclose(f);
        }
        CHECK(pc_settings_load(path, &loaded, err, sizeof(err)) == 0);
        /* missing path uses defaults without creating a file */
        snprintf(path, sizeof(path), "%s/missing/config.ini", getenv("MML_TEST_TMP"));
        CHECK(pc_settings_load(path, &loaded, err, sizeof(err)) == 0 && loaded.touch_opacity == 55);
    }

    /* conversions match the pure-C default configs */
    pc_user_config_init(&config);
    tc = pc_settings_touch_config(&config);
    pc_touch_config_init(&tc);
    {
        PcTouchConfig expected;
        pc_touch_config_init(&expected);
        tc = pc_settings_touch_config(&config);
        CHECK(memcmp(&tc, &expected, sizeof(tc)) == 0);
    }
    pc_motion_config_init(&mc);
    {
        PcMotionConfig expected;
        pc_motion_config_init(&expected);
        mc = pc_settings_motion_config(&config);
        CHECK(memcmp(&mc, &expected, sizeof(mc)) == 0);
    }
}

static int touches, motions, audios, last_volume, last_mute;
static PcTouchConfig last_tc;
static PcMotionConfig last_mc;
static int fail_apply;
static int apply_touch(void *user, const PcTouchConfig *config) { (void)user; touches++; last_tc = *config; return fail_apply ? -1 : 0; }
static int apply_motion(void *user, const PcMotionConfig *config) { (void)user; motions++; last_mc = *config; return fail_apply ? -1 : 0; }
static int apply_audio(void *user, int volume, int mute) { (void)user; audios++; last_volume = volume; last_mute = mute; return fail_apply ? -1 : 0; }

static void test_apply_dispatch(void) {
    PcUserConfig config;
    PcSettingsApplyOps ops = {NULL, apply_touch, apply_motion, apply_audio};
    PcSettingsApplyResult res;
    int i;

    pc_user_config_init(&config);
    pc_settings_set(&config, pc_settings_find("touch", "opacity"), "70");
    pc_settings_set(&config, pc_settings_find("motion", "enabled"), "1");
    pc_settings_set(&config, pc_settings_find("motion", "lift_button"), "square");
    pc_settings_set(&config, pc_settings_find("audio", "volume"), "42");
    pc_settings_set(&config, pc_settings_find("audio", "mute"), "1");

    touches = motions = audios = 0;
    CHECK(pc_settings_apply(&config, pc_settings_find("touch", "opacity"), &ops, &res) == 0);
    CHECK(res.applied == 1 && res.restart_required == 0 && res.section == PC_SETTING_SECTION_TOUCH && touches == 1);
    CHECK(last_tc.opacity == 70);
    CHECK(pc_settings_apply(&config, pc_settings_find("motion", "enabled"), &ops, &res) == 0);
    CHECK(res.applied == 1 && motions == 1 && last_mc.enabled == 1 && last_mc.lift_button == PC_PAD_SQUARE);
    CHECK(pc_settings_apply(&config, pc_settings_find("audio", "volume"), &ops, &res) == 0);
    CHECK(res.applied == 1 && audios == 1 && last_volume == 42 && last_mute == 1);

    for (i = 0; i < pc_settings_count(); i++) {
        const PcSettingDescriptor *d = pc_settings_at(i);
        if (d->kind == PC_SETTING_KIND_ACTION || d->apply != PC_SETTING_APPLY_RESTART) continue;
        touches = motions = audios = 0;
        CHECK(pc_settings_apply(&config, i, &ops, &res) == 0);
        CHECK(res.restart_required == 1 && res.applied == 0 && touches == 0 && motions == 0 && audios == 0);
    }
    CHECK(pc_settings_apply(&config, pc_settings_action_index(PC_SETTING_ACTION_RECENTER_MOTION), &ops, &res) == 0);
    CHECK(res.applied == 0 && res.restart_required == 0);
    CHECK(pc_settings_apply(&config, pc_settings_action_index(PC_SETTING_ACTION_REPLACE_DISC), &ops, &res) == 0);
    CHECK(res.restart_required == 0);

    touches = motions = audios = 0;
    CHECK(pc_settings_apply_all(&config, &ops, &res) == 0);
    CHECK(res.applied == 1 && touches == 1 && motions == 1 && audios == 1 && last_volume == 42);
    fail_apply = 1;
    CHECK(pc_settings_apply(&config, pc_settings_find("touch", "opacity"), &ops, &res) == -1);
    CHECK(res.applied == 0);
    fail_apply = 0;
    CHECK(pc_settings_apply(&config, pc_settings_find("touch", "opacity"), NULL, &res) == 0 && res.applied == 0);
    CHECK(pc_settings_apply(&config, -1, NULL, &res) == 0);
    CHECK(pc_settings_apply(&config, 99999, &ops, &res) == -1);
}

int main(void) {
    test_sections_and_coverage();
    test_defaults_reset_and_validation();
    test_touch_motion_parity_and_save_load();
    test_apply_dispatch();
    if (failed) { printf("settings_probe: FAIL (%d of %d)\n", failed, checks); return 1; }
    printf("settings_probe: PASS (%d checks)\n", checks);
    return 0;
}
'''


def test_settings_registry_defaults_validation_parity_and_apply(tmp_path):
    if CC is None:
        pytest.skip("no C compiler")
    src = tmp_path / "settings_probe.c"
    src.write_text(SETTINGS_PROBE)
    exe = tmp_path / "settings_probe"
    r = subprocess.run([CC, "-std=gnu17", "-DVERSION_PC", "-DNON_MATCHING", "-funsigned-char",
                        "-Wall", "-Wextra", "-Werror", "-Iinclude", f"-I{ROOT / 'src/pc/runtime'}",
                        f"-I{ROOT / 'src/pc/game'}", str(src),
                        str(ROOT / "src/pc/game/settings_registry.c"), str(ROOT / "src/pc/game/user_config.c"),
                        str(ROOT / "src/pc/game/user_paths.c"), str(ROOT / "src/pc/runtime/touch_pad.c"),
                        str(ROOT / "src/pc/runtime/motion_pad.c"), "-o", str(exe)],
                       capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, r.stderr
    env = {"MML_TEST_TMP": str(tmp_path), "HOME": str(tmp_path / "home")}
    p = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30, env=env)
    assert p.returncode == 0, p.stdout + p.stderr
    assert "settings_probe: PASS" in p.stdout
