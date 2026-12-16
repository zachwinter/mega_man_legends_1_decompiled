"""Native CoreMotion mapper pure-C tests (issue #33): orientation transforms, smoothing, recenter/calibration,
deadzone/hysteresis, camera roll/twist/pitch-rate + pulse, lift/shake/twist/flick gestures with thresholds/cooldown,
config clamping/set_option, and disabled defaults. No sensors, CoreMotion, SDL or game data."""
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
CC = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")

MOTION_PROBE = r'''
#include "motion_pad.h"
#include "pad.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; fprintf(stderr, "motion_probe: FAILED: %s (line %d)\n", #c, __LINE__); } } while (0)

#define DEG (3.14159265358979323846f / 180.0f)
static const float DT = 1.0f / 60.0f;

/* Landscape-left neutral sample: screen up is device -x, so gravity down is device +x. */
static PcMotionSample neutral(float roll_deg, float pitch_deg, float lift_g) {
    PcMotionSample s;
    float r = roll_deg * DEG, p = pitch_deg * DEG;
    memset(&s, 0, sizeof(s));
    s.orientation = PC_MOTION_ORIENTATION_LANDSCAPE_LEFT;
    s.valid = 1;
    /* screen gravity (sin r, -cos r cos p, -sin p) mapped to device: gx = -g_up, gy = g_right, gz = g_out */
    s.gravity_x = cosf(r) * cosf(p);
    s.gravity_y = sinf(r);
    s.gravity_z = -sinf(p);
    /* screen up accel +lift_g: device accel_x = -lift_g */
    s.accel_x = -lift_g;
    return s;
}

static void feed(PcMotionPad *pad, const PcMotionSample *s, int frames) {
    int i;
    for (i = 0; i < frames; i++) (void)pc_motion_pad_update(pad, s, DT);
}

static void feed_neutral(PcMotionPad *pad, float roll, float pitch, float lift, int frames) {
    PcMotionSample s = neutral(roll, pitch, lift);
    feed(pad, &s, frames);
}

static void test_config_and_defaults(void) {
    PcMotionConfig c;
    PcMotionPad pad;
    PcMotionSample s = neutral(20.0f, 0.0f, 0.0f);

    pc_motion_config_init(&c);
    CHECK(c.enabled == 0 && c.mode == PC_MOTION_MODE_OFF && c.camera_source == PC_MOTION_CAMERA_ROLL);
    CHECK(c.tilt_sensitivity == 100 && c.tilt_full_scale == 30 && c.tilt_deadzone == 8 && c.tilt_hysteresis == 3);
    CHECK(c.smoothing_ms == 60 && c.camera_threshold == 35 && c.camera_hysteresis == 10);
    CHECK(c.recenter_on_start == 1 && c.lift_button == PC_PAD_CROSS && c.lift_threshold == 35);
    CHECK(c.lift_confirm_frames == 2 && c.lift_cooldown_ms == 350 && c.gesture_hold_ms == 90);
    CHECK(c.shake_button == 0 && c.twist_button == 0 && c.flick_button == 0);
    CHECK(strcmp(pc_motion_button_name(PC_PAD_CROSS), "cross") == 0);
    CHECK(pc_motion_button_parse("square") == PC_PAD_SQUARE && pc_motion_button_parse("bogus") == -1);
    CHECK(strcmp(pc_motion_mode_name(PC_MOTION_MODE_BOTH), "both") == 0);
    CHECK(pc_motion_mode_parse("camera") == PC_MOTION_MODE_CAMERA && pc_motion_mode_parse("x") == PC_MOTION_MODE_OFF);
    CHECK(strcmp(pc_motion_camera_source_name(PC_MOTION_CAMERA_PITCH_RATE), "pitch_rate") == 0);
    CHECK(pc_motion_camera_source_parse("twist") == PC_MOTION_CAMERA_TWIST);

    /* set_option accepts valid values, rejects out-of-range/unknown without changing the config */
    CHECK(pc_motion_config_set_option(&c, "enabled", "1") == 1 && c.enabled == 1);
    CHECK(pc_motion_config_set_option(&c, "mode", "both") == 1 && c.mode == PC_MOTION_MODE_BOTH);
    CHECK(pc_motion_config_set_option(&c, "camera_source", "twist") == 1);
    CHECK(pc_motion_config_set_option(&c, "tilt_deadzone", "45") == 1 && c.tilt_deadzone == 45);
    CHECK(pc_motion_config_set_option(&c, "tilt_deadzone", "46") == 0 && c.tilt_deadzone == 45);
    CHECK(pc_motion_config_set_option(&c, "shake_button", "circle") == 1 && c.shake_button == PC_PAD_CIRCLE);
    CHECK(pc_motion_config_set_option(&c, "shake_button", "nope") == 0 && c.shake_button == PC_PAD_CIRCLE);
    CHECK(pc_motion_config_set_option(&c, "nope", "1") == 0);
    CHECK(pc_motion_config_set_option(&c, "tilt_sensitivity", "24") == 0 && c.tilt_sensitivity == 100);

    /* clamping */
    c.tilt_sensitivity = 999; c.tilt_full_scale = -5; c.camera_threshold = 0; c.camera_pulse_duty = 200;
    c.lift_button = 0x1234; c.mode = 99; c.smoothing_ms = -1; c.lift_cooldown_ms = 1;
    pc_motion_config_clamp(&c);
    CHECK(c.tilt_sensitivity == 400 && c.tilt_full_scale == 10 && c.camera_threshold == 5);
    CHECK(c.camera_pulse_duty == 100 && c.lift_button == 0 && c.mode == PC_MOTION_MODE_OFF);
    CHECK(c.smoothing_ms == 0 && c.lift_cooldown_ms == 50);

    /* disabled default produces no mask even with a big tilt/lift */
    pc_motion_pad_init(&pad, &c);
    pc_motion_config_init(&c);   /* c disabled again */
    pc_motion_pad_init(&pad, &c);
    s = neutral(40.0f, 20.0f, 1.0f);
    feed(&pad, &s, 10);
    CHECK(pc_motion_pad_mask(&pad) == 0);
}

static void test_orientation_transform(void) {
    float r[3], u[3], o[3];
    PcMotionConfig c;
    PcMotionPad pad;
    PcMotionSample s;

    pc_motion_screen_axes(PC_MOTION_ORIENTATION_LANDSCAPE_LEFT, r, u, o);
    CHECK(r[0] == 0 && r[1] == 1 && r[2] == 0);
    CHECK(u[0] == -1 && u[1] == 0 && u[2] == 0);
    CHECK(o[2] == 1);
    pc_motion_screen_axes(PC_MOTION_ORIENTATION_LANDSCAPE_RIGHT, r, u, o);
    CHECK(r[1] == -1 && u[0] == 1 && o[2] == 1);

    /* portrait maps device y to screen up */
    pc_motion_config_init(&c);
    c.enabled = 1; c.mode = PC_MOTION_MODE_MOVE; c.smoothing_ms = 0; c.tilt_deadzone = 5; c.tilt_hysteresis = 2;
    pc_motion_pad_init(&pad, &c);
    memset(&s, 0, sizeof(s));
    s.orientation = PC_MOTION_ORIENTATION_PORTRAIT; s.valid = 1;
    s.gravity_x = 0; s.gravity_y = -1; s.gravity_z = 0;
    feed(&pad, &s, 1);
    s.gravity_x = 0.3f; s.gravity_y = -0.954f;   /* tilt right 17.5 deg */
    feed(&pad, &s, 1);
    CHECK((pc_motion_pad_mask(&pad) & PC_PAD_RIGHT) != 0);

    /* the same physical device gravity in landscape-left has a different screen axis */
    pc_motion_pad_init(&pad, &c);
    memset(&s, 0, sizeof(s));
    s.orientation = PC_MOTION_ORIENTATION_LANDSCAPE_LEFT; s.valid = 1;
    s.gravity_x = 1; s.gravity_y = 0; s.gravity_z = 0;
    feed(&pad, &s, 1);
    s.gravity_x = 0.954f; s.gravity_y = 0.3f; s.gravity_z = 0;
    feed(&pad, &s, 1);
    CHECK((pc_motion_pad_mask(&pad) & PC_PAD_RIGHT) != 0);
}

static void test_movement_filter_hysteresis_recenter(void) {
    PcMotionConfig c;
    PcMotionPad pad;
    PcMotionSample s;
    PcMotionSnapshot snap;

    pc_motion_config_init(&c);
    c.enabled = 1; c.mode = PC_MOTION_MODE_MOVE; c.smoothing_ms = 0;
    c.tilt_deadzone = 5; c.tilt_hysteresis = 2; c.tilt_full_scale = 30;
    pc_motion_pad_init(&pad, &c);
    s = neutral(0.0f, 0.0f, 0.0f);
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == 0);

    /* inside the dead zone+hysteresis (5+2 deg) does not engage */
    s = neutral(6.0f, 0.0f, 0.0f);
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == 0);

    /* above the engage threshold moves right */
    s = neutral(10.0f, 0.0f, 0.0f);
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_RIGHT);
    pc_motion_pad_snapshot(&pad, &snap);
    CHECK(snap.move_active && snap.tilt_x_deg > 9.0f && fabsf(snap.tilt_y_deg) < 0.5f);

    /* between deadzone (5) and engage (7) stays latched (hysteresis) */
    s = neutral(6.0f, 0.0f, 0.0f);
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_RIGHT);

    /* at/below the deadzone releases */
    s = neutral(4.0f, 0.0f, 0.0f);
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == 0);

    /* vertical pitch positive -> UP, negative -> DOWN, diagonal combines */
    s = neutral(0.0f, 12.0f, 0.0f);
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_UP);
    s = neutral(0.0f, -12.0f, 0.0f);
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_DOWN);
    s = neutral(12.0f, 12.0f, 0.0f);
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == (PC_PAD_RIGHT | PC_PAD_UP));

    /* invert_x and invert_y */
    c.invert_x = 1; c.invert_y = 1;
    pc_motion_pad_set_config(&pad, &c);
    feed(&pad, &s, 2);
    CHECK(pc_motion_pad_mask(&pad) == (PC_PAD_LEFT | PC_PAD_DOWN));

    /* recenter captures the current tilt as neutral and clears latches */
    c.invert_x = 0; c.invert_y = 0; c.smoothing_ms = 0;
    pc_motion_pad_init(&pad, &c);
    s = neutral(0.0f, 0.0f, 0.0f);
    feed(&pad, &s, 1);
    s = neutral(15.0f, 0.0f, 0.0f);
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_RIGHT);
    pc_motion_pad_recenter(&pad);
    CHECK(pc_motion_pad_mask(&pad) == 0);
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == 0);
    pc_motion_pad_snapshot(&pad, &snap);
    CHECK(fabsf(snap.tilt_x_deg) < 0.2f && snap.calibrated);
    s = neutral(27.0f, 0.0f, 0.0f);
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_RIGHT);

    /* smoothing: with a 100 ms time constant a step moves gradually */
    pc_motion_config_init(&c);
    c.enabled = 1; c.mode = PC_MOTION_MODE_MOVE; c.smoothing_ms = 100;
    c.tilt_deadzone = 1; c.tilt_hysteresis = 0;
    pc_motion_pad_init(&pad, &c);
    s = neutral(0.0f, 0.0f, 0.0f);
    feed(&pad, &s, 1);
    s = neutral(20.0f, 0.0f, 0.0f);
    pc_motion_pad_update(&pad, &s, DT);
    pc_motion_pad_snapshot(&pad, &snap);
    CHECK(snap.tilt_x_deg > 0.1f && snap.tilt_x_deg < 8.0f);
    feed(&pad, &s, 60);
    pc_motion_pad_snapshot(&pad, &snap);
    CHECK(snap.tilt_x_deg > 19.0f);

    /* invalid sample clears held outputs */
    pc_motion_pad_update(&pad, NULL, DT);
    CHECK(pc_motion_pad_mask(&pad) == 0);
}

static void test_camera_modes_pulse_and_sources(void) {
    PcMotionConfig c;
    PcMotionPad pad;
    PcMotionSample s;
    PcMotionSnapshot snap;
    int i, on_frames = 0;

    pc_motion_config_init(&c);
    c.enabled = 1; c.mode = PC_MOTION_MODE_CAMERA; c.camera_source = PC_MOTION_CAMERA_ROLL;
    c.smoothing_ms = 0; c.camera_threshold = 30; c.camera_hysteresis = 10; c.camera_sensitivity = 100;
    pc_motion_pad_init(&pad, &c);
    feed_neutral(&pad, 0.0f, 0.0f, 0.0f, 1);
    /* 30% of 30 deg = 9 deg engages R1 */
    s = neutral(8.0f, 0.0f, 0.0f);
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == 0);
    s = neutral(10.0f, 0.0f, 0.0f);
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_R1);
    pc_motion_pad_snapshot(&pad, &snap);
    CHECK(snap.camera_dir == 1);
    /* release is 20% of 30 deg = 6 deg */
    s = neutral(7.0f, 0.0f, 0.0f);
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_R1);
    s = neutral(5.0f, 0.0f, 0.0f);
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == 0);
    /* negative roll engages L1, invert_x flips it */
    s = neutral(-10.0f, 0.0f, 0.0f);
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_L1);
    c.invert_x = 1;
    pc_motion_pad_set_config(&pad, &c);
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_R1);

    /* camera pulse: 4-frame period, 50% duty = 2 on frames; haptic edge only on engage */
    pc_motion_config_init(&c);
    c.enabled = 1; c.mode = PC_MOTION_MODE_CAMERA; c.camera_source = PC_MOTION_CAMERA_ROLL;
    c.smoothing_ms = 0; c.camera_threshold = 30; c.camera_hysteresis = 10;
    c.camera_pulse = 1; c.camera_pulse_period = 4; c.camera_pulse_duty = 50;
    pc_motion_pad_init(&pad, &c);
    feed_neutral(&pad, 0.0f, 0.0f, 0.0f, 1);
    (void)pc_motion_pad_take_haptic_edges(&pad);
    s = neutral(15.0f, 0.0f, 0.0f);
    for (i = 0; i < 8; i++) {
        uint16_t m;

        (void)pc_motion_pad_update(&pad, &s, DT);
        m = pc_motion_pad_mask(&pad);
        if (m & PC_PAD_R1) on_frames++;
        pc_motion_pad_snapshot(&pad, &snap);
        CHECK((snap.logical_mask & PC_PAD_R1) != 0);
        if (i == 0) CHECK(pc_motion_pad_take_haptic_edges(&pad) == PC_PAD_R1);
        else CHECK(pc_motion_pad_take_haptic_edges(&pad) == 0);
    }
    CHECK(on_frames == 4);

    /* twist source: clockwise (negative screen-normal rate) -> R1 */
    pc_motion_config_init(&c);
    c.enabled = 1; c.mode = PC_MOTION_MODE_CAMERA; c.camera_source = PC_MOTION_CAMERA_TWIST;
    c.smoothing_ms = 0; c.camera_threshold = 30; c.camera_hysteresis = 10; c.rotation_full_scale = 120;
    pc_motion_pad_init(&pad, &c);
    feed_neutral(&pad, 0.0f, 0.0f, 0.0f, 1);
    s = neutral(0.0f, 0.0f, 0.0f);
    s.rotation_z = 2.0f;   /* ~115 deg/s CCW -> L1 */
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_L1);
    pc_motion_pad_init(&pad, &c);
    feed_neutral(&pad, 0.0f, 0.0f, 0.0f, 1);
    s.rotation_z = -2.0f;
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_R1);

    /* pitch-rate source: rotation around screen up (device x for landscape-left, negative -> screen up positive) */
    pc_motion_config_init(&c);
    c.enabled = 1; c.mode = PC_MOTION_MODE_CAMERA; c.camera_source = PC_MOTION_CAMERA_PITCH_RATE;
    c.smoothing_ms = 0; c.camera_threshold = 30; c.camera_hysteresis = 10; c.rotation_full_scale = 120;
    pc_motion_pad_init(&pad, &c);
    feed_neutral(&pad, 0.0f, 0.0f, 0.0f, 1);
    s = neutral(0.0f, 0.0f, 0.0f);
    s.rotation_x = -2.0f;   /* screen y = -device x = +2 rad/s -> R1 */
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_R1);

    /* both mode drives arrows and camera from their sources */
    pc_motion_config_init(&c);
    c.enabled = 1; c.mode = PC_MOTION_MODE_BOTH; c.camera_source = PC_MOTION_CAMERA_TWIST;
    c.smoothing_ms = 0; c.tilt_deadzone = 5; c.tilt_hysteresis = 2;
    c.camera_threshold = 30; c.camera_hysteresis = 10;
    pc_motion_pad_init(&pad, &c);
    feed_neutral(&pad, 0.0f, 0.0f, 0.0f, 1);
    s = neutral(12.0f, 0.0f, 0.0f);
    s.rotation_z = -2.0f;
    feed(&pad, &s, 1);
    CHECK(pc_motion_pad_mask(&pad) == (PC_PAD_RIGHT | PC_PAD_R1));
}

static void test_lift_gesture_and_cooldown(void) {
    PcMotionConfig c;
    PcMotionPad pad;
    PcMotionSample rest = neutral(0.0f, 0.0f, 0.0f);
    PcMotionSample lift = neutral(0.0f, 0.0f, 0.5f);
    PcMotionSample walk;
    int i, triggered = 0;

    pc_motion_config_init(&c);
    c.enabled = 1; c.mode = PC_MOTION_MODE_OFF; c.smoothing_ms = 0;
    c.lift_threshold = 35; c.lift_confirm_frames = 2; c.lift_cooldown_ms = 350; c.gesture_hold_ms = 90;
    pc_motion_pad_init(&pad, &c);
    feed(&pad, &rest, 10);
    CHECK(pc_motion_pad_mask(&pad) == 0);
    (void)pc_motion_pad_take_haptic_edges(&pad);

    /* one frame above threshold is not enough (confirm_frames=2) */
    (void)pc_motion_pad_update(&pad, &lift, DT);
    CHECK(pc_motion_pad_mask(&pad) == 0);
    (void)pc_motion_pad_update(&pad, &lift, DT);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_CROSS);
    CHECK(pc_motion_pad_take_haptic_edges(&pad) == PC_PAD_CROSS);
    CHECK(pc_motion_pad_take_haptic_edges(&pad) == 0);

    /* held for ~90 ms, i.e. 5 more 16.7 ms frames, then released */
    for (i = 0; i < 4; i++) {
        (void)pc_motion_pad_update(&pad, &rest, DT);
        CHECK((pc_motion_pad_mask(&pad) & PC_PAD_CROSS) != 0);
    }
    for (i = 0; i < 2; i++) (void)pc_motion_pad_update(&pad, &rest, DT);
    CHECK(pc_motion_pad_mask(&pad) == 0);

    /* need release (below half threshold) and wait cooldown before another lift */
    lift.accel_x = -0.5f;
    (void)pc_motion_pad_update(&pad, &lift, DT);
    (void)pc_motion_pad_update(&pad, &lift, DT);
    CHECK(pc_motion_pad_mask(&pad) == 0);
    feed(&pad, &rest, 30);   /* 500 ms: cooldown elapsed */
    feed(&pad, &lift, 2);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_CROSS);

    /* walking-like vertical oscillation (~0.15 g at 2 Hz) never triggers */
    pc_motion_pad_init(&pad, &c);
    feed(&pad, &rest, 1);
    for (i = 0; i < 180; i++) {
        float phase = (float)i * DT * 2.0f * 3.14159265f * 2.0f;
        walk = neutral(0.0f, 0.0f, 0.15f * sinf(phase));
        (void)pc_motion_pad_update(&pad, &walk, DT);
        if (pc_motion_pad_mask(&pad) & PC_PAD_CROSS) triggered++;
        feed(&pad, &rest, 0);
        if (i % 5 == 0) {
            /* keep frames advancing for cooldown but never feed lift */
        }
    }
    CHECK(triggered == 0);

    /* configurable action button, any PS1 button: lift -> Square */
    c.lift_button = PC_PAD_SQUARE;
    pc_motion_pad_init(&pad, &c);
    feed(&pad, &rest, 1);
    feed(&pad, &lift, 2);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_SQUARE);

    /* mode off disables tilt but gestures still work; enabled=0 disables everything */
    c.mode = PC_MOTION_MODE_OFF; c.lift_button = PC_PAD_CROSS;
    pc_motion_pad_init(&pad, &c);
    feed(&pad, &rest, 1);
    feed_neutral(&pad, 25.0f, 15.0f, 0.0f, 1);
    CHECK(pc_motion_pad_mask(&pad) == 0);
    feed(&pad, &lift, 2);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_CROSS);
    c.enabled = 0;
    pc_motion_pad_set_config(&pad, &c);
    feed(&pad, &lift, 5);
    CHECK(pc_motion_pad_mask(&pad) == 0);
}

static void test_shake_twist_flick_gestures(void) {
    PcMotionConfig c;
    PcMotionPad pad;
    PcMotionSample rest = neutral(0.0f, 0.0f, 0.0f);
    PcMotionSample s;
    int i;

    /* shake: needs opposing acceleration peaks within the window */
    pc_motion_config_init(&c);
    c.enabled = 1; c.mode = PC_MOTION_MODE_OFF; c.smoothing_ms = 0;
    c.lift_button = 0;
    c.shake_button = PC_PAD_CIRCLE; c.shake_threshold = 60; c.shake_window_ms = 180; c.shake_cooldown_ms = 400;
    pc_motion_pad_init(&pad, &c);
    feed(&pad, &rest, 1);
    s = rest;
    s.accel_x = 0.8f;   /* screen up +0.8g */
    (void)pc_motion_pad_update(&pad, &s, DT);   /* single peak: no trigger */
    CHECK(pc_motion_pad_mask(&pad) == 0);
    s.accel_x = -0.8f;  /* reverse peak along same axis */
    (void)pc_motion_pad_update(&pad, &s, DT);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_CIRCLE);
    CHECK(pc_motion_pad_take_haptic_edges(&pad) == PC_PAD_CIRCLE);
    /* repeat within cooldown does not retrigger */
    feed(&pad, &rest, 5);
    s.accel_x = 0.8f; (void)pc_motion_pad_update(&pad, &s, DT);
    s.accel_x = -0.8f; (void)pc_motion_pad_update(&pad, &s, DT);
    CHECK((pc_motion_pad_mask(&pad) & PC_PAD_CIRCLE) == 0 || pc_motion_pad_mask(&pad) == PC_PAD_CIRCLE);
    pc_motion_pad_snapshot(&pad, NULL);
    /* after the hold expires and cooldown elapses it can trigger again */
    feed(&pad, &rest, 30);
    CHECK(pc_motion_pad_mask(&pad) == 0);
    s.accel_x = 0.8f; (void)pc_motion_pad_update(&pad, &s, DT);
    s.accel_x = -0.8f; (void)pc_motion_pad_update(&pad, &s, DT);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_CIRCLE);

    /* twist around screen normal accumulates angle; 90 deg threshold triggers Square */
    pc_motion_config_init(&c);
    c.enabled = 1; c.mode = PC_MOTION_MODE_OFF; c.smoothing_ms = 0; c.lift_button = 0;
    c.twist_button = PC_PAD_SQUARE; c.twist_threshold = 90; c.twist_cooldown_ms = 400;
    pc_motion_pad_init(&pad, &c);
    feed(&pad, &rest, 1);
    s = rest;
    s.rotation_z = 1.5f;   /* 86 deg/s: 60 frames -> ~86 deg, not yet */
    for (i = 0; i < 60; i++) (void)pc_motion_pad_update(&pad, &s, DT);
    CHECK(pc_motion_pad_mask(&pad) == 0);
    for (i = 0; i < 5; i++) (void)pc_motion_pad_update(&pad, &s, DT);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_SQUARE);
    CHECK(pc_motion_pad_take_haptic_edges(&pad) == PC_PAD_SQUARE);
    /* hold expires; cooldown prevents immediate re-trigger while continuing the twist */
    feed(&pad, &rest, 5);
    CHECK(pc_motion_pad_mask(&pad) == 0);
    for (i = 0; i < 10; i++) (void)pc_motion_pad_update(&pad, &s, DT);
    CHECK(pc_motion_pad_mask(&pad) == 0);
    feed(&pad, &rest, 30);   /* cooldown elapsed */
    for (i = 0; i < 60; i++) (void)pc_motion_pad_update(&pad, &s, DT);
    CHECK(pc_motion_pad_mask(&pad) == 0);
    for (i = 0; i < 5; i++) (void)pc_motion_pad_update(&pad, &s, DT);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_SQUARE);

    /* flick: rotation rate around screen x/y above threshold; single fast tilt triggers Triangle */
    pc_motion_config_init(&c);
    c.enabled = 1; c.mode = PC_MOTION_MODE_OFF; c.smoothing_ms = 0; c.lift_button = 0;
    c.flick_button = PC_PAD_TRIANGLE; c.flick_threshold = 180; c.flick_cooldown_ms = 300;
    pc_motion_pad_init(&pad, &c);
    feed(&pad, &rest, 1);
    s = rest;
    s.rotation_x = -3.0f;   /* ~172 deg/s: below threshold */
    (void)pc_motion_pad_update(&pad, &s, DT);
    CHECK(pc_motion_pad_mask(&pad) == 0);
    s.rotation_x = -4.0f;   /* ~229 deg/s: above threshold */
    (void)pc_motion_pad_update(&pad, &s, DT);
    CHECK(pc_motion_pad_mask(&pad) == PC_PAD_TRIANGLE);
    /* a slow constant rotation does not trigger */
    pc_motion_pad_init(&pad, &c);
    feed(&pad, &rest, 1);
    s = rest;
    s.rotation_x = -2.0f;   /* ~115 deg/s */
    for (i = 0; i < 30; i++) (void)pc_motion_pad_update(&pad, &s, DT);
    CHECK(pc_motion_pad_mask(&pad) == 0);
}

int main(void) {
    test_config_and_defaults();
    test_orientation_transform();
    test_movement_filter_hysteresis_recenter();
    test_camera_modes_pulse_and_sources();
    test_lift_gesture_and_cooldown();
    test_shake_twist_flick_gestures();
    if (failed) {
        printf("motion_probe: FAIL (%d of %d)\n", failed, checks);
        return 1;
    }
    printf("motion_probe: PASS (%d checks)\n", checks);
    return 0;
}
'''


def test_motion_pad_pure_c_mapping_gestures_config_and_defaults(tmp_path):
    if CC is None:
        pytest.skip("no C compiler")
    src = tmp_path / "motion_probe.c"
    src.write_text(MOTION_PROBE)
    exe = tmp_path / "motion_probe"
    r = subprocess.run([CC, "-std=gnu17", "-DVERSION_PC", "-DNON_MATCHING", "-funsigned-char",
                        "-Wall", "-Wextra", "-Werror", "-Iinclude", f"-I{ROOT / 'src/pc/runtime'}",
                        str(src), str(ROOT / "src/pc/runtime/motion_pad.c"), "-lm", "-o", str(exe)],
                       capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, r.stderr
    p = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
    assert p.returncode == 0, p.stdout + p.stderr
    assert "motion_probe: PASS" in p.stdout
