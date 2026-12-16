/* Native motion controls (motion_pad.h, issue #33). Pure C: no SDL, CoreMotion or game headers beyond the PS1 pad
 * bit names. */
#include "motion_pad.h"

#include "pad.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PC_MOTION_PI 3.14159265358979323846f
#define PC_MOTION_DEG2RAD (PC_MOTION_PI / 180.0f)
#define PC_MOTION_RAD2DEG (180.0f / PC_MOTION_PI)

static float absf(float v) {
    return v < 0.0f ? -v : v;
}

static int config_button_valid(int bit) {
    if (bit == 0) {
        return 1;
    }
    /* A single PS1 button bit (the 16 pad bits cover every button, so reject combinations). */
    return (bit & (bit - 1)) == 0 &&
           (bit & ~(int)(PC_PAD_SELECT | PC_PAD_L3 | PC_PAD_R3 | PC_PAD_START | PC_PAD_UP |
                         PC_PAD_RIGHT | PC_PAD_DOWN | PC_PAD_LEFT | PC_PAD_L2 | PC_PAD_R2 |
                         PC_PAD_L1 | PC_PAD_R1 | PC_PAD_TRIANGLE | PC_PAD_CIRCLE |
                         PC_PAD_CROSS | PC_PAD_SQUARE)) == 0;
}

void pc_motion_config_init(PcMotionConfig *config) {
    if (config == NULL) {
        return;
    }
    memset(config, 0, sizeof(*config));
    config->enabled = 0;
    config->mode = PC_MOTION_MODE_OFF;
    config->camera_source = PC_MOTION_CAMERA_ROLL;
    config->tilt_sensitivity = 100;
    config->tilt_full_scale = 30;
    config->tilt_deadzone = 8;
    config->tilt_hysteresis = 3;
    config->invert_x = 0;
    config->invert_y = 0;
    config->smoothing_ms = 60;
    config->rotation_full_scale = 120;
    config->camera_sensitivity = 100;
    config->camera_threshold = 35;
    config->camera_hysteresis = 10;
    config->camera_pulse = 0;
    config->camera_pulse_period = 8;
    config->camera_pulse_duty = 50;
    config->recenter_on_start = 1;
    config->debug = 0;
    config->debug_interval = 30;
    config->gesture_hold_ms = 90;
    config->lift_button = PC_PAD_CROSS;
    config->lift_threshold = 35;
    config->lift_confirm_frames = 2;
    config->lift_cooldown_ms = 350;
    config->shake_button = 0;
    config->shake_threshold = 60;
    config->shake_window_ms = 180;
    config->shake_cooldown_ms = 400;
    config->twist_button = 0;
    config->twist_threshold = 90;
    config->twist_cooldown_ms = 400;
    config->flick_button = 0;
    config->flick_threshold = 180;
    config->flick_cooldown_ms = 300;
}

static void clamp_int(int *v, int lo, int hi) {
    if (*v < lo) *v = lo;
    if (*v > hi) *v = hi;
}

void pc_motion_config_clamp(PcMotionConfig *config) {
    if (config == NULL) {
        return;
    }
    config->enabled = config->enabled != 0;
    if (config->mode != PC_MOTION_MODE_OFF && config->mode != PC_MOTION_MODE_CAMERA &&
        config->mode != PC_MOTION_MODE_MOVE && config->mode != PC_MOTION_MODE_BOTH) {
        config->mode = PC_MOTION_MODE_OFF;
    }
    if (config->camera_source != PC_MOTION_CAMERA_ROLL && config->camera_source != PC_MOTION_CAMERA_TWIST &&
        config->camera_source != PC_MOTION_CAMERA_PITCH_RATE) {
        config->camera_source = PC_MOTION_CAMERA_ROLL;
    }
    clamp_int(&config->tilt_sensitivity, PC_MOTION_MIN_SENSITIVITY, PC_MOTION_MAX_SENSITIVITY);
    clamp_int(&config->tilt_full_scale, PC_MOTION_MIN_TILT_FULL_SCALE, PC_MOTION_MAX_TILT_FULL_SCALE);
    clamp_int(&config->tilt_deadzone, 0, PC_MOTION_MAX_TILT_DEADZONE);
    clamp_int(&config->tilt_hysteresis, 0, PC_MOTION_MAX_TILT_HYSTERESIS);
    config->invert_x = config->invert_x != 0;
    config->invert_y = config->invert_y != 0;
    clamp_int(&config->smoothing_ms, 0, PC_MOTION_MAX_SMOOTHING_MS);
    clamp_int(&config->rotation_full_scale, PC_MOTION_MIN_ROTATION_FULL_SCALE, PC_MOTION_MAX_ROTATION_FULL_SCALE);
    clamp_int(&config->camera_sensitivity, PC_MOTION_MIN_SENSITIVITY, PC_MOTION_MAX_SENSITIVITY);
    clamp_int(&config->camera_threshold, PC_MOTION_MIN_CAMERA_THRESHOLD, PC_MOTION_MAX_CAMERA_THRESHOLD);
    clamp_int(&config->camera_hysteresis, 0, PC_MOTION_MAX_CAMERA_HYSTERESIS);
    config->camera_pulse = config->camera_pulse != 0;
    clamp_int(&config->camera_pulse_period, PC_MOTION_MIN_PULSE_PERIOD, PC_MOTION_MAX_PULSE_PERIOD);
    clamp_int(&config->camera_pulse_duty, PC_MOTION_MIN_PULSE_DUTY, PC_MOTION_MAX_PULSE_DUTY);
    config->recenter_on_start = config->recenter_on_start != 0;
    config->debug = config->debug != 0;
    clamp_int(&config->debug_interval, 1, PC_MOTION_MAX_DEBUG_INTERVAL);
    clamp_int(&config->gesture_hold_ms, PC_MOTION_MIN_GESTURE_HOLD, PC_MOTION_MAX_GESTURE_HOLD);
    if (!config_button_valid(config->lift_button)) config->lift_button = 0;
    if (!config_button_valid(config->shake_button)) config->shake_button = 0;
    if (!config_button_valid(config->twist_button)) config->twist_button = 0;
    if (!config_button_valid(config->flick_button)) config->flick_button = 0;
    clamp_int(&config->lift_threshold, PC_MOTION_MIN_LIFT_THRESHOLD, PC_MOTION_MAX_GESTURE_THRESHOLD);
    clamp_int(&config->lift_confirm_frames, 1, PC_MOTION_MAX_LIFT_CONFIRM);
    clamp_int(&config->lift_cooldown_ms, PC_MOTION_MIN_GESTURE_COOLDOWN, PC_MOTION_MAX_GESTURE_COOLDOWN);
    clamp_int(&config->shake_threshold, PC_MOTION_MIN_LIFT_THRESHOLD, PC_MOTION_MAX_GESTURE_THRESHOLD);
    clamp_int(&config->shake_window_ms, PC_MOTION_MIN_SHAKE_WINDOW, PC_MOTION_MAX_SHAKE_WINDOW);
    clamp_int(&config->shake_cooldown_ms, PC_MOTION_MIN_GESTURE_COOLDOWN, PC_MOTION_MAX_GESTURE_COOLDOWN);
    clamp_int(&config->twist_threshold, PC_MOTION_MIN_TWIST_THRESHOLD, PC_MOTION_MAX_TWIST_THRESHOLD);
    clamp_int(&config->twist_cooldown_ms, PC_MOTION_MIN_GESTURE_COOLDOWN, PC_MOTION_MAX_GESTURE_COOLDOWN);
    clamp_int(&config->flick_threshold, PC_MOTION_MIN_FLICK_THRESHOLD, PC_MOTION_MAX_FLICK_THRESHOLD);
    clamp_int(&config->flick_cooldown_ms, PC_MOTION_MIN_GESTURE_COOLDOWN, PC_MOTION_MAX_GESTURE_COOLDOWN);
}

const char *pc_motion_mode_name(int mode) {
    switch (mode) {
    case PC_MOTION_MODE_CAMERA: return "camera";
    case PC_MOTION_MODE_MOVE: return "move";
    case PC_MOTION_MODE_BOTH: return "both";
    default: return "off";
    }
}

int pc_motion_mode_parse(const char *text) {
    if (text != NULL && strcmp(text, "camera") == 0) return PC_MOTION_MODE_CAMERA;
    if (text != NULL && strcmp(text, "move") == 0) return PC_MOTION_MODE_MOVE;
    if (text != NULL && strcmp(text, "both") == 0) return PC_MOTION_MODE_BOTH;
    return PC_MOTION_MODE_OFF;
}

const char *pc_motion_camera_source_name(int source) {
    switch (source) {
    case PC_MOTION_CAMERA_TWIST: return "twist";
    case PC_MOTION_CAMERA_PITCH_RATE: return "pitch_rate";
    default: return "roll";
    }
}

int pc_motion_camera_source_parse(const char *text) {
    if (text != NULL && strcmp(text, "twist") == 0) return PC_MOTION_CAMERA_TWIST;
    if (text != NULL && strcmp(text, "pitch_rate") == 0) return PC_MOTION_CAMERA_PITCH_RATE;
    return PC_MOTION_CAMERA_ROLL;
}

static const struct {
    const char *name;
    int bit;
} motion_buttons[] = {
    {"none", 0},
    {"select", PC_PAD_SELECT},
    {"l3", PC_PAD_L3},
    {"r3", PC_PAD_R3},
    {"start", PC_PAD_START},
    {"up", PC_PAD_UP},
    {"right", PC_PAD_RIGHT},
    {"down", PC_PAD_DOWN},
    {"left", PC_PAD_LEFT},
    {"l2", PC_PAD_L2},
    {"r2", PC_PAD_R2},
    {"l1", PC_PAD_L1},
    {"r1", PC_PAD_R1},
    {"triangle", PC_PAD_TRIANGLE},
    {"circle", PC_PAD_CIRCLE},
    {"cross", PC_PAD_CROSS},
    {"square", PC_PAD_SQUARE},
};

const char *pc_motion_button_name(int bit) {
    size_t i;

    for (i = 0; i < sizeof(motion_buttons) / sizeof(motion_buttons[0]); i++) {
        if (motion_buttons[i].bit == bit) {
            return motion_buttons[i].name;
        }
    }
    return "none";
}

int pc_motion_button_parse(const char *text) {
    size_t i;

    if (text == NULL) {
        return 0;
    }
    for (i = 0; i < sizeof(motion_buttons) / sizeof(motion_buttons[0]); i++) {
        if (strcmp(text, motion_buttons[i].name) == 0) {
            return motion_buttons[i].bit;
        }
    }
    return -1;
}

static int option_int(const char *value, int low, int high, int *out) {
    char *end;
    long n;

    if (value == NULL || *value == 0 || *value == '-' || *value == '+') {
        return 0;
    }
    n = strtol(value, &end, 10);
    if (*end != 0 || n < low || n > high) {
        return 0;
    }
    *out = (int)n;
    return 1;
}

#define OPT_INT(key_, member_, lo_, hi_) \
    if (strcmp(key, (key_)) == 0) { \
        if (option_int(value, (lo_), (hi_), &n)) { config->member_ = n; return 1; } \
        return 0; \
    }

#define OPT_BOOL(key_, member_) \
    if (strcmp(key, (key_)) == 0) { \
        if (option_int(value, 0, 1, &n)) { config->member_ = n; return 1; } \
        return 0; \
    }

int pc_motion_config_set_option(PcMotionConfig *config, const char *key, const char *value) {
    int n;

    if (config == NULL || key == NULL || value == NULL) {
        return 0;
    }
    OPT_BOOL("enabled", enabled);
    if (strcmp(key, "mode") == 0) {
        if (strcmp(value, "off") == 0) { config->mode = PC_MOTION_MODE_OFF; return 1; }
        if (strcmp(value, "camera") == 0) { config->mode = PC_MOTION_MODE_CAMERA; return 1; }
        if (strcmp(value, "move") == 0) { config->mode = PC_MOTION_MODE_MOVE; return 1; }
        if (strcmp(value, "both") == 0) { config->mode = PC_MOTION_MODE_BOTH; return 1; }
        return 0;
    }
    if (strcmp(key, "camera_source") == 0) {
        if (strcmp(value, "roll") == 0) { config->camera_source = PC_MOTION_CAMERA_ROLL; return 1; }
        if (strcmp(value, "twist") == 0) { config->camera_source = PC_MOTION_CAMERA_TWIST; return 1; }
        if (strcmp(value, "pitch_rate") == 0) { config->camera_source = PC_MOTION_CAMERA_PITCH_RATE; return 1; }
        return 0;
    }
    OPT_INT("tilt_sensitivity", tilt_sensitivity, PC_MOTION_MIN_SENSITIVITY, PC_MOTION_MAX_SENSITIVITY);
    OPT_INT("tilt_full_scale", tilt_full_scale, PC_MOTION_MIN_TILT_FULL_SCALE, PC_MOTION_MAX_TILT_FULL_SCALE);
    OPT_INT("tilt_deadzone", tilt_deadzone, 0, PC_MOTION_MAX_TILT_DEADZONE);
    OPT_INT("tilt_hysteresis", tilt_hysteresis, 0, PC_MOTION_MAX_TILT_HYSTERESIS);
    OPT_BOOL("invert_x", invert_x);
    OPT_BOOL("invert_y", invert_y);
    OPT_INT("smoothing_ms", smoothing_ms, 0, PC_MOTION_MAX_SMOOTHING_MS);
    OPT_INT("rotation_full_scale", rotation_full_scale, PC_MOTION_MIN_ROTATION_FULL_SCALE, PC_MOTION_MAX_ROTATION_FULL_SCALE);
    OPT_INT("camera_sensitivity", camera_sensitivity, PC_MOTION_MIN_SENSITIVITY, PC_MOTION_MAX_SENSITIVITY);
    OPT_INT("camera_threshold", camera_threshold, PC_MOTION_MIN_CAMERA_THRESHOLD, PC_MOTION_MAX_CAMERA_THRESHOLD);
    OPT_INT("camera_hysteresis", camera_hysteresis, 0, PC_MOTION_MAX_CAMERA_HYSTERESIS);
    OPT_BOOL("camera_pulse", camera_pulse);
    OPT_INT("camera_pulse_period", camera_pulse_period, PC_MOTION_MIN_PULSE_PERIOD, PC_MOTION_MAX_PULSE_PERIOD);
    OPT_INT("camera_pulse_duty", camera_pulse_duty, PC_MOTION_MIN_PULSE_DUTY, PC_MOTION_MAX_PULSE_DUTY);
    OPT_BOOL("recenter_on_start", recenter_on_start);
    OPT_BOOL("debug", debug);
    OPT_INT("debug_interval", debug_interval, 1, PC_MOTION_MAX_DEBUG_INTERVAL);
    OPT_INT("gesture_hold_ms", gesture_hold_ms, PC_MOTION_MIN_GESTURE_HOLD, PC_MOTION_MAX_GESTURE_HOLD);
    if (strcmp(key, "lift_button") == 0) {
        n = pc_motion_button_parse(value);
        if (n >= 0) { config->lift_button = n; return 1; }
        return 0;
    }
    OPT_INT("lift_threshold", lift_threshold, PC_MOTION_MIN_LIFT_THRESHOLD, PC_MOTION_MAX_GESTURE_THRESHOLD);
    OPT_INT("lift_confirm_frames", lift_confirm_frames, 1, PC_MOTION_MAX_LIFT_CONFIRM);
    OPT_INT("lift_cooldown_ms", lift_cooldown_ms, PC_MOTION_MIN_GESTURE_COOLDOWN, PC_MOTION_MAX_GESTURE_COOLDOWN);
    if (strcmp(key, "shake_button") == 0) {
        n = pc_motion_button_parse(value);
        if (n >= 0) { config->shake_button = n; return 1; }
        return 0;
    }
    OPT_INT("shake_threshold", shake_threshold, PC_MOTION_MIN_LIFT_THRESHOLD, PC_MOTION_MAX_GESTURE_THRESHOLD);
    OPT_INT("shake_window_ms", shake_window_ms, PC_MOTION_MIN_SHAKE_WINDOW, PC_MOTION_MAX_SHAKE_WINDOW);
    OPT_INT("shake_cooldown_ms", shake_cooldown_ms, PC_MOTION_MIN_GESTURE_COOLDOWN, PC_MOTION_MAX_GESTURE_COOLDOWN);
    if (strcmp(key, "twist_button") == 0) {
        n = pc_motion_button_parse(value);
        if (n >= 0) { config->twist_button = n; return 1; }
        return 0;
    }
    OPT_INT("twist_threshold", twist_threshold, PC_MOTION_MIN_TWIST_THRESHOLD, PC_MOTION_MAX_TWIST_THRESHOLD);
    OPT_INT("twist_cooldown_ms", twist_cooldown_ms, PC_MOTION_MIN_GESTURE_COOLDOWN, PC_MOTION_MAX_GESTURE_COOLDOWN);
    if (strcmp(key, "flick_button") == 0) {
        n = pc_motion_button_parse(value);
        if (n >= 0) { config->flick_button = n; return 1; }
        return 0;
    }
    OPT_INT("flick_threshold", flick_threshold, PC_MOTION_MIN_FLICK_THRESHOLD, PC_MOTION_MAX_FLICK_THRESHOLD);
    OPT_INT("flick_cooldown_ms", flick_cooldown_ms, PC_MOTION_MIN_GESTURE_COOLDOWN, PC_MOTION_MAX_GESTURE_COOLDOWN);
    return 0;
}

/* Screen frame axes in device coordinates. In landscape-left (home indicator left) the device top (+y) points
 * screen-right and device +x points screen-down; landscape-right mirrors it. Portrait keeps device x/y. */
void pc_motion_screen_axes(int orientation, float out_right[3], float out_up[3], float out_out[3]) {
    if (orientation == PC_MOTION_ORIENTATION_LANDSCAPE_LEFT) {
        if (out_right) { out_right[0] = 0.0f; out_right[1] = 1.0f; out_right[2] = 0.0f; }
        if (out_up) { out_up[0] = -1.0f; out_up[1] = 0.0f; out_up[2] = 0.0f; }
        if (out_out) { out_out[0] = 0.0f; out_out[1] = 0.0f; out_out[2] = 1.0f; }
    } else if (orientation == PC_MOTION_ORIENTATION_LANDSCAPE_RIGHT) {
        if (out_right) { out_right[0] = 0.0f; out_right[1] = -1.0f; out_right[2] = 0.0f; }
        if (out_up) { out_up[0] = 1.0f; out_up[1] = 0.0f; out_up[2] = 0.0f; }
        if (out_out) { out_out[0] = 0.0f; out_out[1] = 0.0f; out_out[2] = 1.0f; }
    } else if (orientation == PC_MOTION_ORIENTATION_PORTRAIT_UPSIDE_DOWN) {
        if (out_right) { out_right[0] = -1.0f; out_right[1] = 0.0f; out_right[2] = 0.0f; }
        if (out_up) { out_up[0] = 0.0f; out_up[1] = -1.0f; out_up[2] = 0.0f; }
        if (out_out) { out_out[0] = 0.0f; out_out[1] = 0.0f; out_out[2] = 1.0f; }
    } else {
        if (out_right) { out_right[0] = 1.0f; out_right[1] = 0.0f; out_right[2] = 0.0f; }
        if (out_up) { out_up[0] = 0.0f; out_up[1] = 1.0f; out_up[2] = 0.0f; }
        if (out_out) { out_out[0] = 0.0f; out_out[1] = 0.0f; out_out[2] = 1.0f; }
    }
}

static void transform_sample(int orientation, const PcMotionSample *s, float g[3], float a[3], float w[3]) {
    float rx[3], ry[3], rz[3];
    float gv[3] = {s->gravity_x, s->gravity_y, s->gravity_z};
    float av[3] = {s->accel_x, s->accel_y, s->accel_z};
    float wv[3] = {s->rotation_x, s->rotation_y, s->rotation_z};
    int i;

    pc_motion_screen_axes(orientation, rx, ry, rz);
    for (i = 0; i < 3; i++) {
        const float *axis = i == 0 ? rx : i == 1 ? ry : rz;

        g[i] = gv[0] * axis[0] + gv[1] * axis[1] + gv[2] * axis[2];
        a[i] = av[0] * axis[0] + av[1] * axis[1] + av[2] * axis[2];
        w[i] = wv[0] * axis[0] + wv[1] * axis[1] + wv[2] * axis[2];
    }
}

static void tilt_from_gravity(float gx, float gy, float gz, float *roll, float *pitch) {
    float n = sqrtf(gx * gx + gy * gy + gz * gz);

    if (n < 0.05f) {
        *roll = 0.0f;
        *pitch = 0.0f;
        return;
    }
    gx /= n;
    gy /= n;
    gz /= n;
    /* Roll in the screen plane: gravity along screen-right relative to vertical. Pitch: top tilted back (screen
     * facing up) positive. Both are stable around the normal upright pose and recentered from the baseline. */
    *roll = atan2f(gx, hypotf(gy, gz)) * PC_MOTION_RAD2DEG;
    *pitch = atan2f(-gz, -gy) * PC_MOTION_RAD2DEG;
}

static void reset_detectors(PcMotionPad *pad, int keep_cooldowns) {
    pad->move_active = 0;
    pad->move_bits = 0;
    pad->camera_dir = 0;
    pad->camera_pulse_phase = 0;
    pad->lift_confirm = 0;
    pad->lift_need_release = 0;
    pad->lift_hold_ms = 0.0f;
    pad->shake_sign = 0;
    pad->shake_axis = -1;
    pad->shake_since_ms = 0.0f;
    pad->shake_hold_ms = 0.0f;
    pad->twist_accum = 0.0f;
    pad->twist_hold_ms = 0.0f;
    pad->flick_hold_ms = 0.0f;
    pad->gesture_bits = 0;
    if (!keep_cooldowns) {
        pad->lift_cooldown_ms = 0.0f;
        pad->shake_cooldown_ms = 0.0f;
        pad->twist_cooldown_ms = 0.0f;
        pad->flick_cooldown_ms = 0.0f;
    }
}

void pc_motion_pad_init(PcMotionPad *pad, const PcMotionConfig *config) {
    if (pad == NULL) {
        return;
    }
    memset(pad, 0, sizeof(*pad));
    if (config != NULL) {
        pad->config = *config;
    } else {
        pc_motion_config_init(&pad->config);
    }
    pc_motion_config_clamp(&pad->config);
    pad->shake_axis = -1;
    pad->recenter_pending = pad->config.recenter_on_start;
}

void pc_motion_pad_set_config(PcMotionPad *pad, const PcMotionConfig *config) {
    PcMotionConfig next;
    int was_enabled;

    if (pad == NULL) {
        return;
    }
    if (config != NULL) {
        next = *config;
    } else {
        pc_motion_config_init(&next);
    }
    pc_motion_config_clamp(&next);
    was_enabled = pad->config.enabled;
    pad->config = next;
    if (!next.enabled || (!was_enabled && next.enabled)) {
        pc_motion_pad_release_all(pad);
        if (next.enabled && next.recenter_on_start) {
            pad->recenter_pending = 1;
        }
    }
    if (!next.enabled) {
        pad->calibrated = 0;
        pad->have_filter = 0;
    }
}

void pc_motion_pad_recenter(PcMotionPad *pad) {
    if (pad == NULL) {
        return;
    }
    if (pad->calibrated && pad->have_filter) {
        tilt_from_gravity(pad->gx, pad->gy, pad->gz, &pad->base_roll, &pad->base_pitch);
        reset_detectors(pad, 1);
        pad->move_bits = 0;
        pad->logical_mask = 0;
        pad->mask = 0;
        pad->recenter_pending = 0;
    } else {
        pad->recenter_pending = 1;
    }
}

void pc_motion_pad_release_all(PcMotionPad *pad) {
    if (pad == NULL) {
        return;
    }
    reset_detectors(pad, 1);
    pad->mask = 0;
    pad->logical_mask = 0;
    pad->haptic_mask = 0;
    pad->haptic_edges = 0;
    pad->have_filter = 0;
    pad->valid = 0;
}

static uint16_t direction_bits(float dx, float dy) {
    float ax = absf(dx), ay = absf(dy);
    const float ratio = 0.41421356f;
    uint16_t bits = 0;

    if (ax > ay * ratio) {
        bits |= dx < 0.0f ? PC_PAD_LEFT : PC_PAD_RIGHT;
    }
    if (ay > ax * ratio) {
        bits |= dy < 0.0f ? PC_PAD_DOWN : PC_PAD_UP;
    }
    return bits;
}

static void trigger_gesture(PcMotionPad *pad, int button, float cooldown_ms, float *hold_ms, float *cooldown_left) {
    if (button == 0) {
        return;
    }
    pad->gesture_bits |= (uint16_t)button;
    *hold_ms = (float)pad->config.gesture_hold_ms;
    *cooldown_left = cooldown_ms;
}

uint16_t pc_motion_pad_update(PcMotionPad *pad, const PcMotionSample *sample, float dt) {
    PcMotionConfig *cfg;
    float g[3], a[3], w[3];
    float dt_ms;
    uint16_t old_logical, logical = 0, out = 0;
    int move_on, camera_on;

    if (pad == NULL) {
        return 0;
    }
    cfg = &pad->config;
    pc_motion_config_clamp(cfg);
    if (dt <= 0.0f) {
        dt = 1.0f / 60.0f;
    }
    dt_ms = dt * 1000.0f;
    pad->frame++;
    if (!cfg->enabled) {
        pad->mask = 0;
        pad->logical_mask = 0;
        pad->haptic_mask = 0;
        pad->haptic_edges = 0;
        return 0;
    }
    /* Expire gesture holds/cooldowns every frame, even when the sensor has no sample yet. */
    if (pad->lift_hold_ms > 0.0f) { pad->lift_hold_ms -= dt_ms; if (pad->lift_hold_ms < 0.0f) pad->lift_hold_ms = 0.0f; }
    if (pad->lift_cooldown_ms > 0.0f) { pad->lift_cooldown_ms -= dt_ms; if (pad->lift_cooldown_ms < 0.0f) pad->lift_cooldown_ms = 0.0f; }
    if (pad->shake_hold_ms > 0.0f) { pad->shake_hold_ms -= dt_ms; if (pad->shake_hold_ms < 0.0f) pad->shake_hold_ms = 0.0f; }
    if (pad->shake_cooldown_ms > 0.0f) { pad->shake_cooldown_ms -= dt_ms; if (pad->shake_cooldown_ms < 0.0f) pad->shake_cooldown_ms = 0.0f; }
    if (pad->twist_hold_ms > 0.0f) { pad->twist_hold_ms -= dt_ms; if (pad->twist_hold_ms < 0.0f) pad->twist_hold_ms = 0.0f; }
    if (pad->twist_cooldown_ms > 0.0f) { pad->twist_cooldown_ms -= dt_ms; if (pad->twist_cooldown_ms < 0.0f) pad->twist_cooldown_ms = 0.0f; }
    if (pad->flick_hold_ms > 0.0f) { pad->flick_hold_ms -= dt_ms; if (pad->flick_hold_ms < 0.0f) pad->flick_hold_ms = 0.0f; }
    if (pad->flick_cooldown_ms > 0.0f) { pad->flick_cooldown_ms -= dt_ms; if (pad->flick_cooldown_ms < 0.0f) pad->flick_cooldown_ms = 0.0f; }

    if (sample == NULL || !sample->valid) {
        /* No fresh sensor sample: hold timers still decay, but no motion output stays stuck. */
        pad->move_active = 0;
        pad->move_bits = 0;
        pad->camera_dir = 0;
        pad->camera_pulse_phase = 0;
        pad->gesture_bits = 0;
        pad->lift_confirm = 0;
        pad->shake_sign = 0;
        pad->shake_axis = -1;
        pad->twist_accum = 0.0f;
        pad->logical_mask = 0;
        pad->mask = 0;
        pad->haptic_mask = 0;
        pad->haptic_edges = 0;
        pad->valid = 0;
        return 0;
    }

    transform_sample(sample->orientation, sample, g, a, w);
    pad->gravity_dx = sample->gravity_x;
    pad->gravity_dy = sample->gravity_y;
    pad->gravity_dz = sample->gravity_z;
    pad->raw_ax = a[0];
    pad->raw_ay = a[1];
    pad->raw_az = a[2];
    pad->raw_rx = w[0];
    pad->raw_ry = w[1];
    pad->raw_rz = w[2];
    pad->raw_gx = g[0];
    pad->raw_gy = g[1];
    pad->raw_gz = g[2];

    if (!pad->have_filter) {
        pad->gx = g[0];
        pad->gy = g[1];
        pad->gz = g[2];
        pad->wx = w[0];
        pad->wy = w[1];
        pad->wz = w[2];
        pad->have_filter = 1;
    } else {
        float alpha = 1.0f;
        if (cfg->smoothing_ms > 0) {
            alpha = 1.0f - expf(-dt / ((float)cfg->smoothing_ms / 1000.0f));
        }
        pad->gx += (g[0] - pad->gx) * alpha;
        pad->gy += (g[1] - pad->gy) * alpha;
        pad->gz += (g[2] - pad->gz) * alpha;
        pad->wx += (w[0] - pad->wx) * alpha;
        pad->wy += (w[1] - pad->wy) * alpha;
        pad->wz += (w[2] - pad->wz) * alpha;
    }

    {
        float roll, pitch;

        tilt_from_gravity(pad->gx, pad->gy, pad->gz, &roll, &pitch);
        if (pad->recenter_pending || (!pad->calibrated && cfg->recenter_on_start)) {
            pad->base_roll = roll;
            pad->base_pitch = pitch;
            pad->calibrated = 1;
            pad->recenter_pending = 0;
            pad->move_active = 0;
            pad->move_bits = 0;
            pad->camera_dir = 0;
            pad->camera_pulse_phase = 0;
        }
        pad->tilt_x_deg = roll - pad->base_roll;
        pad->tilt_y_deg = pitch - pad->base_pitch;
    }
    /* World-up component of user acceleration: -gravity direction in screen space. */
    {
        float gn = sqrtf(pad->gx * pad->gx + pad->gy * pad->gy + pad->gz * pad->gz);
        float ux, uy, uz;

        if (gn > 0.05f) {
            ux = -pad->gx / gn;
            uy = -pad->gy / gn;
            uz = -pad->gz / gn;
        } else {
            ux = 0.0f; uy = 1.0f; uz = 0.0f;
        }
        pad->lift_g = a[0] * ux + a[1] * uy + a[2] * uz;
    }

    move_on = cfg->mode == PC_MOTION_MODE_MOVE || cfg->mode == PC_MOTION_MODE_BOTH;
    camera_on = cfg->mode == PC_MOTION_MODE_CAMERA || cfg->mode == PC_MOTION_MODE_BOTH;

    /* ---- tilt/roll movement arrows (move/both) ---- */
    if (move_on) {
        float dx = pad->tilt_x_deg * ((float)cfg->tilt_sensitivity / 100.0f);
        float dy = pad->tilt_y_deg * ((float)cfg->tilt_sensitivity / 100.0f);
        float mag, dz = (float)cfg->tilt_deadzone, hyst = (float)cfg->tilt_hysteresis;

        if (cfg->invert_x) dx = -dx;
        if (cfg->invert_y) dy = -dy;
        mag = hypotf(dx, dy);
        if (!pad->move_active) {
            if (mag >= dz + hyst && mag > 0.001f) {
                pad->move_active = 1;
                pad->move_bits = direction_bits(dx, dy);
            } else {
                pad->move_bits = 0;
            }
        } else if (mag <= dz) {
            pad->move_active = 0;
            pad->move_bits = 0;
        } else {
            pad->move_bits = direction_bits(dx, dy);
        }
        logical |= pad->move_bits;
    } else {
        pad->move_active = 0;
        pad->move_bits = 0;
    }

    /* ---- camera L1/R1 (camera/both) ---- */
    if (camera_on) {
        float value;
        float thr = (float)cfg->camera_threshold / 100.0f;
        float rel = thr - (float)cfg->camera_hysteresis / 100.0f;
        float sens = (float)cfg->camera_sensitivity / 100.0f;
        int old_dir = pad->camera_dir;

        if (rel < 0.0f) rel = 0.0f;
        switch (cfg->camera_source) {
        case PC_MOTION_CAMERA_TWIST:
            value = -(pad->wz * PC_MOTION_RAD2DEG) * sens / (float)cfg->rotation_full_scale;
            break;
        case PC_MOTION_CAMERA_PITCH_RATE:
            value = (pad->wy * PC_MOTION_RAD2DEG) * sens / (float)cfg->rotation_full_scale;
            break;
        default:
            value = pad->tilt_x_deg * sens / (float)cfg->tilt_full_scale;
            break;
        }
        if (cfg->invert_x) value = -value;
        if (pad->camera_dir > 0) {
            if (value <= -thr) pad->camera_dir = -1;
            else if (value <= rel) pad->camera_dir = 0;
        } else if (pad->camera_dir < 0) {
            if (value >= thr) pad->camera_dir = 1;
            else if (value >= -rel) pad->camera_dir = 0;
        } else {
            if (value >= thr) pad->camera_dir = 1;
            else if (value <= -thr) pad->camera_dir = -1;
        }
        if (pad->camera_dir != old_dir) {
            pad->camera_pulse_phase = 0;
        }
        if (pad->camera_dir != 0) {
            uint16_t cbit = pad->camera_dir > 0 ? PC_PAD_R1 : PC_PAD_L1;

            pad->camera_pulse_phase++;
            if (pad->camera_pulse_phase >= cfg->camera_pulse_period) {
                pad->camera_pulse_phase = 0;
            }
            logical |= cbit;
        } else {
            pad->camera_pulse_phase = 0;
        }
    } else {
        pad->camera_dir = 0;
        pad->camera_pulse_phase = 0;
    }

    /* ---- lift (vertical) -> jump/action button ---- */
    if (cfg->lift_button != 0) {
        float thr = (float)cfg->lift_threshold / 100.0f;

        if (pad->lift_g < thr * 0.5f) {
            pad->lift_need_release = 0;
        }
        if (pad->lift_g >= thr && !pad->lift_need_release) {
            pad->lift_confirm++;
            if (pad->lift_confirm >= cfg->lift_confirm_frames && pad->lift_cooldown_ms <= 0.0f) {
                trigger_gesture(pad, cfg->lift_button, (float)cfg->lift_cooldown_ms, &pad->lift_hold_ms,
                                &pad->lift_cooldown_ms);
                pad->lift_need_release = 1;
                pad->lift_confirm = 0;
            }
        } else if (pad->lift_g < thr) {
            pad->lift_confirm = 0;
        }
    } else {
        pad->lift_confirm = 0;
    }

    /* ---- shake: opposing acceleration peaks within the window ---- */
    if (cfg->shake_button != 0) {
        float thr = (float)cfg->shake_threshold / 100.0f;
        float mag = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);

        if (mag >= thr) {
            int axis = 0, sign;
            float best = absf(a[0]);
            if (absf(a[1]) > best) { best = absf(a[1]); axis = 1; }
            if (absf(a[2]) > best) { axis = 2; }
            sign = a[axis] >= 0.0f ? 1 : -1;
            if (pad->shake_sign != 0 && axis == pad->shake_axis && sign == -pad->shake_sign &&
                pad->shake_since_ms <= (float)cfg->shake_window_ms && pad->shake_cooldown_ms <= 0.0f) {
                trigger_gesture(pad, cfg->shake_button, (float)cfg->shake_cooldown_ms, &pad->shake_hold_ms,
                                &pad->shake_cooldown_ms);
                pad->shake_sign = 0;
                pad->shake_axis = -1;
                pad->shake_since_ms = 0.0f;
            } else {
                pad->shake_sign = sign;
                pad->shake_axis = axis;
                pad->shake_since_ms = 0.0f;
            }
        } else {
            pad->shake_since_ms += dt_ms;
            if (pad->shake_sign != 0 && pad->shake_since_ms > (float)cfg->shake_window_ms) {
                pad->shake_sign = 0;
                pad->shake_axis = -1;
            }
        }
    }

    /* ---- twist around the screen normal ---- */
    if (cfg->twist_button != 0) {
        float wdeg = pad->wz * PC_MOTION_RAD2DEG;

        if (absf(wdeg) > 8.0f) {
            pad->twist_accum += pad->wz * dt;
        } else {
            pad->twist_accum = 0.0f;   /* stopping the twist discards an incomplete gesture */
        }
        if (absf(pad->twist_accum) * PC_MOTION_RAD2DEG >= (float)cfg->twist_threshold &&
            pad->twist_cooldown_ms <= 0.0f) {
            trigger_gesture(pad, cfg->twist_button, (float)cfg->twist_cooldown_ms, &pad->twist_hold_ms,
                            &pad->twist_cooldown_ms);
            pad->twist_accum = 0.0f;
        }
    } else {
        pad->twist_accum = 0.0f;
    }

    /* ---- tilt flick: fast rotation around the screen x/y axes ---- */
    if (cfg->flick_button != 0) {
        float rate = hypotf(w[0], w[1]) * PC_MOTION_RAD2DEG;

        if (rate >= (float)cfg->flick_threshold && pad->flick_cooldown_ms <= 0.0f) {
            trigger_gesture(pad, cfg->flick_button, (float)cfg->flick_cooldown_ms, &pad->flick_hold_ms,
                            &pad->flick_cooldown_ms);
        }
    }

    pad->gesture_bits = 0;
    if (pad->lift_hold_ms > 0.0f) pad->gesture_bits |= (uint16_t)cfg->lift_button;
    if (pad->shake_hold_ms > 0.0f) pad->gesture_bits |= (uint16_t)cfg->shake_button;
    if (pad->twist_hold_ms > 0.0f) pad->gesture_bits |= (uint16_t)cfg->twist_button;
    if (pad->flick_hold_ms > 0.0f) pad->gesture_bits |= (uint16_t)cfg->flick_button;
    logical |= pad->gesture_bits;

    /* Output mask: arrows + gesture bits are always held; camera may pulse. */
    out = (uint16_t)(pad->move_bits | pad->gesture_bits);
    if (camera_on && pad->camera_dir != 0) {
        uint16_t cbit = pad->camera_dir > 0 ? PC_PAD_R1 : PC_PAD_L1;
        if (!cfg->camera_pulse) {
            out |= cbit;
        } else {
            int on_frames = cfg->camera_pulse_period * cfg->camera_pulse_duty / 100;
            if (on_frames < 1) on_frames = 1;
            if (on_frames > cfg->camera_pulse_period) on_frames = cfg->camera_pulse_period;
            if (pad->camera_pulse_phase < on_frames) out |= cbit;
        }
    }
    old_logical = pad->logical_mask;
    pad->logical_mask = logical;
    pad->haptic_edges |= (uint16_t)(logical & ~old_logical);
    pad->mask = out;
    pad->haptic_mask = logical;
    pad->valid = 1;
    return pad->mask;
}

uint16_t pc_motion_pad_mask(const PcMotionPad *pad) {
    return pad != NULL ? pad->mask : 0;
}

uint16_t pc_motion_pad_take_haptic_edges(PcMotionPad *pad) {
    uint16_t edges;

    if (pad == NULL) {
        return 0;
    }
    edges = pad->haptic_edges;
    pad->haptic_edges = 0;
    return edges;
}

void pc_motion_pad_snapshot(const PcMotionPad *pad, PcMotionSnapshot *out) {
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (pad == NULL) {
        return;
    }
    out->mask = pad->mask;
    out->logical_mask = pad->logical_mask;
    out->calibrated = pad->calibrated;
    out->move_active = pad->move_active;
    out->camera_dir = pad->camera_dir;
    out->tilt_x_deg = pad->tilt_x_deg;
    out->tilt_y_deg = pad->tilt_y_deg;
    out->lift_g = pad->lift_g;
    out->gravity_x = pad->raw_gx;
    out->gravity_y = pad->raw_gy;
    out->gravity_z = pad->raw_gz;
    out->accel_x = pad->raw_ax;
    out->accel_y = pad->raw_ay;
    out->accel_z = pad->raw_az;
    out->rotation_x = pad->raw_rx;
    out->rotation_y = pad->raw_ry;
    out->rotation_z = pad->raw_rz;
    out->frame = pad->frame;
}
