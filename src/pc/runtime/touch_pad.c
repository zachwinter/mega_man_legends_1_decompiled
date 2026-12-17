/* Touch controls layout and mapping (touch_pad.h, issue #29). Pure C: no SDL, platform or game headers beyond the
 * PS1 pad bit names. */
#include "touch_pad.h"

#include "pad.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

static float absf(float v) {
    return v < 0.0f ? -v : v;
}

void pc_touch_config_init(PcTouchConfig *config) {
    if (config == NULL) {
        return;
    }
    memset(config, 0, sizeof(*config));
    config->enabled = 1;
    config->layout = PC_TOUCH_LAYOUT_DPAD;
    config->lefty = 0;
    config->camera_drag = 0;
    config->haptic = 1;
    config->opacity = 55;
    config->scale = 100;
    config->deadzone = 20;
    config->rotary_gain = 100;
    config->rotary_threshold = 30;
    config->rotary_hysteresis = 8;
    config->rotary_deadzone = 1;
    config->rotary_activation = 35;
    config->rotary_invert = 0;
    config->rotary_camera = PC_TOUCH_CAMERA_HOLD;
    config->rotary_pulse_period = 8;
    config->rotary_pulse_duty = 50;
}

void pc_touch_config_clamp(PcTouchConfig *config) {
    if (config == NULL) {
        return;
    }
    config->enabled = config->enabled != 0;
    config->lefty = config->lefty != 0;
    config->camera_drag = config->camera_drag != 0;
    config->haptic = config->haptic != 0;
    if (config->layout != PC_TOUCH_LAYOUT_DPAD && config->layout != PC_TOUCH_LAYOUT_ANALOG &&
        config->layout != PC_TOUCH_LAYOUT_ROTARY) {
        config->layout = PC_TOUCH_LAYOUT_DPAD;
    }
    if (config->opacity < PC_TOUCH_MIN_OPACITY) config->opacity = PC_TOUCH_MIN_OPACITY;
    if (config->opacity > PC_TOUCH_MAX_OPACITY) config->opacity = PC_TOUCH_MAX_OPACITY;
    if (config->scale < PC_TOUCH_MIN_SCALE) config->scale = PC_TOUCH_MIN_SCALE;
    if (config->scale > PC_TOUCH_MAX_SCALE) config->scale = PC_TOUCH_MAX_SCALE;
    if (config->deadzone < 0) config->deadzone = 0;
    if (config->deadzone > PC_TOUCH_MAX_DEADZONE) config->deadzone = PC_TOUCH_MAX_DEADZONE;
    config->rotary_invert = config->rotary_invert != 0;
    if (config->rotary_gain < PC_TOUCH_MIN_ROTARY_GAIN) config->rotary_gain = PC_TOUCH_MIN_ROTARY_GAIN;
    if (config->rotary_gain > PC_TOUCH_MAX_ROTARY_GAIN) config->rotary_gain = PC_TOUCH_MAX_ROTARY_GAIN;
    if (config->rotary_threshold < PC_TOUCH_MIN_ROTARY_THRESHOLD) config->rotary_threshold = PC_TOUCH_MIN_ROTARY_THRESHOLD;
    if (config->rotary_threshold > PC_TOUCH_MAX_ROTARY_THRESHOLD) config->rotary_threshold = PC_TOUCH_MAX_ROTARY_THRESHOLD;
    if (config->rotary_hysteresis < 0) config->rotary_hysteresis = 0;
    if (config->rotary_hysteresis > PC_TOUCH_MAX_ROTARY_HYSTERESIS) config->rotary_hysteresis = PC_TOUCH_MAX_ROTARY_HYSTERESIS;
    if (config->rotary_deadzone < 0) config->rotary_deadzone = 0;
    if (config->rotary_deadzone > PC_TOUCH_MAX_ROTARY_DEADZONE) config->rotary_deadzone = PC_TOUCH_MAX_ROTARY_DEADZONE;
    if (config->rotary_activation < 0) config->rotary_activation = 0;
    if (config->rotary_activation > PC_TOUCH_MAX_ROTARY_ACTIVATION) config->rotary_activation = PC_TOUCH_MAX_ROTARY_ACTIVATION;
    if (config->rotary_camera != PC_TOUCH_CAMERA_OFF && config->rotary_camera != PC_TOUCH_CAMERA_HOLD &&
        config->rotary_camera != PC_TOUCH_CAMERA_PULSE) {
        config->rotary_camera = PC_TOUCH_CAMERA_HOLD;
    }
    if (config->rotary_pulse_period < PC_TOUCH_MIN_ROTARY_PULSE_PERIOD) config->rotary_pulse_period = PC_TOUCH_MIN_ROTARY_PULSE_PERIOD;
    if (config->rotary_pulse_period > PC_TOUCH_MAX_ROTARY_PULSE_PERIOD) config->rotary_pulse_period = PC_TOUCH_MAX_ROTARY_PULSE_PERIOD;
    if (config->rotary_pulse_duty < PC_TOUCH_MIN_ROTARY_PULSE_DUTY) config->rotary_pulse_duty = PC_TOUCH_MIN_ROTARY_PULSE_DUTY;
    if (config->rotary_pulse_duty > PC_TOUCH_MAX_ROTARY_PULSE_DUTY) config->rotary_pulse_duty = PC_TOUCH_MAX_ROTARY_PULSE_DUTY;
}

const char *pc_touch_layout_name(int layout) {
    if (layout == PC_TOUCH_LAYOUT_ANALOG) return "analog";
    if (layout == PC_TOUCH_LAYOUT_ROTARY) return "rotary";
    return "dpad";
}

int pc_touch_layout_parse(const char *text) {
    if (text != NULL && strcmp(text, "analog") == 0) {
        return PC_TOUCH_LAYOUT_ANALOG;
    }
    if (text != NULL && strcmp(text, "rotary") == 0) {
        return PC_TOUCH_LAYOUT_ROTARY;
    }
    return PC_TOUCH_LAYOUT_DPAD;
}

const char *pc_touch_camera_mode_name(int mode) {
    if (mode == PC_TOUCH_CAMERA_OFF) return "off";
    if (mode == PC_TOUCH_CAMERA_PULSE) return "pulse";
    return "hold";
}

int pc_touch_camera_mode_parse(const char *text) {
    if (text != NULL && strcmp(text, "off") == 0) {
        return PC_TOUCH_CAMERA_OFF;
    }
    if (text != NULL && strcmp(text, "pulse") == 0) {
        return PC_TOUCH_CAMERA_PULSE;
    }
    return PC_TOUCH_CAMERA_HOLD;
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

int pc_touch_config_set_option(PcTouchConfig *config, const char *key, const char *value) {
    int n;

    if (config == NULL || key == NULL || value == NULL) {
        return 0;
    }
    if (strcmp(key, "enabled") == 0) {
        if (option_int(value, 0, 1, &n)) { config->enabled = n; pc_touch_config_clamp(config); return 1; }
    } else if (strcmp(key, "opacity") == 0) {
        if (option_int(value, PC_TOUCH_MIN_OPACITY, PC_TOUCH_MAX_OPACITY, &n)) { config->opacity = n; return 1; }
    } else if (strcmp(key, "scale") == 0) {
        if (option_int(value, PC_TOUCH_MIN_SCALE, PC_TOUCH_MAX_SCALE, &n)) { config->scale = n; return 1; }
    } else if (strcmp(key, "layout") == 0) {
        if (strcmp(value, "dpad") == 0) { config->layout = PC_TOUCH_LAYOUT_DPAD; return 1; }
        if (strcmp(value, "analog") == 0) { config->layout = PC_TOUCH_LAYOUT_ANALOG; return 1; }
        if (strcmp(value, "rotary") == 0) { config->layout = PC_TOUCH_LAYOUT_ROTARY; return 1; }
    } else if (strcmp(key, "deadzone") == 0) {
        if (option_int(value, 0, PC_TOUCH_MAX_DEADZONE, &n)) { config->deadzone = n; return 1; }
    } else if (strcmp(key, "lefty") == 0) {
        if (option_int(value, 0, 1, &n)) { config->lefty = n; return 1; }
    } else if (strcmp(key, "camera_drag") == 0) {
        if (option_int(value, 0, 1, &n)) { config->camera_drag = n; return 1; }
    } else if (strcmp(key, "haptic") == 0) {
        if (option_int(value, 0, 1, &n)) { config->haptic = n; return 1; }
    } else if (strcmp(key, "rotary_gain") == 0) {
        if (option_int(value, PC_TOUCH_MIN_ROTARY_GAIN, PC_TOUCH_MAX_ROTARY_GAIN, &n)) { config->rotary_gain = n; return 1; }
    } else if (strcmp(key, "rotary_threshold") == 0) {
        if (option_int(value, PC_TOUCH_MIN_ROTARY_THRESHOLD, PC_TOUCH_MAX_ROTARY_THRESHOLD, &n)) { config->rotary_threshold = n; return 1; }
    } else if (strcmp(key, "rotary_hysteresis") == 0) {
        if (option_int(value, 0, PC_TOUCH_MAX_ROTARY_HYSTERESIS, &n)) { config->rotary_hysteresis = n; return 1; }
    } else if (strcmp(key, "rotary_deadzone") == 0) {
        if (option_int(value, 0, PC_TOUCH_MAX_ROTARY_DEADZONE, &n)) { config->rotary_deadzone = n; return 1; }
    } else if (strcmp(key, "rotary_activation") == 0) {
        if (option_int(value, 0, PC_TOUCH_MAX_ROTARY_ACTIVATION, &n)) { config->rotary_activation = n; return 1; }
    } else if (strcmp(key, "rotary_invert") == 0) {
        if (option_int(value, 0, 1, &n)) { config->rotary_invert = n; return 1; }
    } else if (strcmp(key, "rotary_camera") == 0) {
        if (strcmp(value, "off") == 0) { config->rotary_camera = PC_TOUCH_CAMERA_OFF; return 1; }
        if (strcmp(value, "hold") == 0) { config->rotary_camera = PC_TOUCH_CAMERA_HOLD; return 1; }
        if (strcmp(value, "pulse") == 0) { config->rotary_camera = PC_TOUCH_CAMERA_PULSE; return 1; }
    } else if (strcmp(key, "rotary_pulse_period") == 0) {
        if (option_int(value, PC_TOUCH_MIN_ROTARY_PULSE_PERIOD, PC_TOUCH_MAX_ROTARY_PULSE_PERIOD, &n)) { config->rotary_pulse_period = n; return 1; }
    } else if (strcmp(key, "rotary_pulse_duty") == 0) {
        if (option_int(value, PC_TOUCH_MIN_ROTARY_PULSE_DUTY, PC_TOUCH_MAX_ROTARY_PULSE_DUTY, &n)) { config->rotary_pulse_duty = n; return 1; }
    }
    return 0;
}

static void set_region(PcTouchLayout *out, int target, float cx_px, float cy_px, float radius_px) {
    PcTouchRegion *r = &out->region[target];

    r->present = 1;
    r->cx = cx_px / out->view_w;
    r->cy = cy_px / out->view_h;
    r->rx = radius_px / out->view_w;
    r->ry = radius_px / out->view_h;
}

static void clamp_insets(float *a, float *b, float span) {
    if (*a < 0.0f) *a = 0.0f;
    if (*b < 0.0f) *b = 0.0f;
    if (span <= 0.0f) {
        *a = *b = 0.0f;
        return;
    }
    if (*a + *b > span * 0.9f) {
        float scale = (span * 0.9f) / (*a + *b);

        *a *= scale;
        *b *= scale;
    }
}

void pc_touch_layout_compute(const PcTouchConfig *config, float width, float height,
                             float safe_left, float safe_top, float safe_right, float safe_bottom,
                             PcTouchLayout *out) {
    PcTouchConfig cfg;
    float x0, x1, y0, y1, usable_w, usable_h, u, margin, r, face_r, spacing, extent;
    float sh_r, sh_gap, start_r, start_off;
    int movement_left;

    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (config != NULL) {
        cfg = *config;
    } else {
        pc_touch_config_init(&cfg);
    }
    pc_touch_config_clamp(&cfg);
    out->config = cfg;
    out->view_w = width > 0.0f ? width : 0.0f;
    out->view_h = height > 0.0f ? height : 0.0f;
    if (out->view_w <= 0.0f || out->view_h <= 0.0f) {
        return;
    }
    clamp_insets(&safe_left, &safe_right, out->view_w);
    clamp_insets(&safe_top, &safe_bottom, out->view_h);
    x0 = safe_left;
    x1 = out->view_w - safe_right;
    y0 = safe_top;
    y1 = out->view_h - safe_bottom;
    out->safe_x0 = x0 / out->view_w;
    out->safe_y0 = y0 / out->view_h;
    out->safe_x1 = x1 / out->view_w;
    out->safe_y1 = y1 / out->view_h;
    usable_w = x1 - x0;
    usable_h = y1 - y0;
    if (usable_w <= 0.0f || usable_h <= 0.0f) {
        return;
    }
    u = usable_w < usable_h ? usable_w : usable_h;
    margin = 0.02f * u;
    r = 0.145f * u * ((float)cfg.scale / 100.0f);
    if (r > usable_w * 0.24f) r = usable_w * 0.24f;
    /* Keep the top shoulder row and the face-button diamond from overlapping vertically at the largest scale:
     * 2*sh_r + 2*face_extent + 2*margin <= usable_h, with sh_r = 0.56r and face_extent = 1.768r. */
    {
        float max_r = (usable_h - 2.0f * margin) / 4.656f;

        if (max_r > 0.0f && r > max_r) r = max_r;
    }
    if (r < 1.0f) r = usable_w < usable_h ? usable_w * 0.1f : usable_h * 0.1f;
    face_r = r * 0.68f;
    spacing = face_r * 1.6f;
    extent = spacing + face_r;
    sh_r = r * 0.56f;
    sh_gap = sh_r * 0.25f;
    start_r = r * 0.42f;
    start_off = start_r * 1.4f;
    out->drag_threshold = 0.05f * u;

    movement_left = !cfg.lefty;
    /* The movement control (d-pad, analog or rotary) sits at the active side's bottom corner. All target regions
     * share the geometry; only the selected target is present. */
    {
        int move_target = cfg.layout == PC_TOUCH_LAYOUT_ANALOG ? PC_TOUCH_TARGET_ANALOG :
                          cfg.layout == PC_TOUCH_LAYOUT_ROTARY ? PC_TOUCH_TARGET_ROTARY : PC_TOUCH_TARGET_DPAD;
        float mx = movement_left ? x0 + margin + r : x1 - margin - r;
        float my = y1 - margin - r;

        set_region(out, move_target, mx, my, r);
    }
    /* Face buttons: diamond with Triangle top, Square left, Circle right, Cross bottom. */
    {
        float fx = movement_left ? x1 - margin - extent : x0 + margin + extent;
        float fy = y1 - margin - extent;

        set_region(out, PC_TOUCH_TARGET_TRIANGLE, fx, fy - spacing, face_r);
        set_region(out, PC_TOUCH_TARGET_SQUARE, fx - spacing, fy, face_r);
        set_region(out, PC_TOUCH_TARGET_CIRCLE, fx + spacing, fy, face_r);
        set_region(out, PC_TOUCH_TARGET_CROSS, fx, fy + spacing, face_r);
    }
    /* Shoulders: L1/L2 on the physical left top, R1/R2 on the physical right top (nearest the corner first). */
    {
        float sy = y0 + margin + sh_r;
        float lx1 = x0 + margin + sh_r;
        float lx2 = lx1 + 2.0f * sh_r + sh_gap;
        float rx1 = x1 - margin - sh_r;
        float rx2 = rx1 - 2.0f * sh_r - sh_gap;

        set_region(out, PC_TOUCH_TARGET_L1, lx1, sy, sh_r);
        set_region(out, PC_TOUCH_TARGET_L2, lx2, sy, sh_r);
        set_region(out, PC_TOUCH_TARGET_R1, rx1, sy, sh_r);
        set_region(out, PC_TOUCH_TARGET_R2, rx2, sy, sh_r);
    }
    /* Start/Select at the top center. */
    {
        float cx = (x0 + x1) * 0.5f;
        float sy = y0 + margin + start_r;

        set_region(out, PC_TOUCH_TARGET_SELECT, cx - start_off, sy, start_r);
        set_region(out, PC_TOUCH_TARGET_START, cx + start_off, sy, start_r);
    }
}

int pc_touch_point_in_region(const PcTouchLayout *layout, int target, float x, float y, float tolerance) {
    const PcTouchRegion *r;
    float dx, dy, t;

    if (layout == NULL || target < 0 || target >= PC_TOUCH_TARGET_COUNT) {
        return 0;
    }
    r = &layout->region[target];
    if (!r->present || r->rx <= 0.0f || r->ry <= 0.0f) {
        return 0;
    }
    t = tolerance > 0.0f ? tolerance : 1.0f;
    dx = (x - r->cx) / (r->rx * t);
    dy = (y - r->cy) / (r->ry * t);
    return dx * dx + dy * dy <= 1.0f;
}

int pc_touch_hit_test(const PcTouchLayout *layout, float x, float y) {
    int target, best = PC_TOUCH_TARGET_NONE;
    float best_d2 = 1.0f;

    if (layout == NULL || !layout->config.enabled) {
        return PC_TOUCH_TARGET_NONE;
    }
    for (target = 0; target < PC_TOUCH_TARGET_COUNT; target++) {
        const PcTouchRegion *r = &layout->region[target];
        float dx, dy, d2;

        if (!r->present || r->rx <= 0.0f || r->ry <= 0.0f) {
            continue;
        }
        dx = (x - r->cx) / r->rx;
        dy = (y - r->cy) / r->ry;
        d2 = dx * dx + dy * dy;
        if (d2 <= 1.0f && d2 <= best_d2) {
            best_d2 = d2;
            best = target;
        }
    }
    return best;
}

static void clear_finger(PcTouchFinger *f) {
    memset(f, 0, sizeof(*f));
    f->target = PC_TOUCH_TARGET_NONE;
}

void pc_touch_pad_init(PcTouchPad *pad, const PcTouchConfig *config) {
    int i;

    if (pad == NULL) {
        return;
    }
    memset(pad, 0, sizeof(*pad));
    if (config != NULL) {
        pad->config = *config;
    } else {
        pc_touch_config_init(&pad->config);
    }
    pc_touch_config_clamp(&pad->config);
    for (i = 0; i < PC_TOUCH_MAX_FINGERS; i++) {
        clear_finger(&pad->fingers[i]);
    }
}

void pc_touch_pad_set_layout(PcTouchPad *pad, const PcTouchLayout *layout) {
    if (pad == NULL || layout == NULL) {
        return;
    }
    if (pad->layout_valid) {
        pc_touch_pad_release_all(pad);
    }
    pad->layout = *layout;
    pc_touch_config_clamp(&pad->layout.config);
    pad->config = pad->layout.config;
    pad->layout_valid = 1;
}

static uint16_t target_bit(int target) {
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

static uint16_t direction_bits(const PcTouchLayout *layout, int target, float x, float y, float deadzone,
                               float *stick_x, float *stick_y) {
    const PcTouchRegion *r = &layout->region[target];
    float dx = (x - r->cx) / r->rx;
    float dy = (y - r->cy) / r->ry;
    float dist2 = dx * dx + dy * dy;
    float dz = deadzone;
    uint16_t bits = 0;

    if (stick_x != NULL) *stick_x = clampf(dx, -1.0f, 1.0f);
    if (stick_y != NULL) *stick_y = clampf(dy, -1.0f, 1.0f);
    if (dz < 0.0f) dz = 0.0f;
    if (dz > 1.0f) dz = 1.0f;
    if (dist2 <= dz * dz) {
        return 0;
    }
    /* 8-way sectors: a direction needs the other axis under tan(22.5 deg) ~= 0.414 of it, so the diagonal sectors are
     * 45 degrees wide and the cardinal sectors 45 degrees wide. */
    {
        float ax = absf(dx), ay = absf(dy);
        const float ratio = 0.41421356f;
        int horizontal = ax > ay * ratio;
        int vertical = ay > ax * ratio;

        if (horizontal) {
            if (dx < 0.0f) bits |= PC_PAD_LEFT;
            else bits |= PC_PAD_RIGHT;
        }
        if (vertical) {
            if (dy < 0.0f) bits |= PC_PAD_UP;
            else bits |= PC_PAD_DOWN;
        }
    }
    return bits;
}

static int rotary_camera_bit(const PcTouchPad *pad, const PcTouchFinger *f) {
    int dir = f->rotary_dir;

    if (dir == 0 || pad->config.rotary_camera == PC_TOUCH_CAMERA_OFF) {
        return 0;
    }
    if (pad->config.rotary_invert) {
        dir = -dir;
    }
    return dir > 0 ? PC_PAD_R1 : PC_PAD_L1;
}

static int rotary_pulse_on(const PcTouchPad *pad, const PcTouchFinger *f) {
    int period = pad->config.rotary_pulse_period;
    int on_frames;

    if (period < PC_TOUCH_MIN_ROTARY_PULSE_PERIOD) period = PC_TOUCH_MIN_ROTARY_PULSE_PERIOD;
    on_frames = period * pad->config.rotary_pulse_duty / 100;
    if (on_frames < 1) on_frames = 1;
    if (on_frames > period) on_frames = period;
    return f->rotary_pulse_phase < on_frames;
}

static uint16_t finger_bits(const PcTouchPad *pad, const PcTouchFinger *f, uint16_t *logical,
                            float *stick_x, float *stick_y) {
    const PcTouchLayout *layout = &pad->layout;
    uint16_t bits = 0;

    if (logical != NULL) *logical = 0;
    if (stick_x != NULL) *stick_x = 0.0f;
    if (stick_y != NULL) *stick_y = 0.0f;
    if (!layout->config.enabled) {
        return 0;
    }
    switch (f->target) {
    case PC_TOUCH_TARGET_DPAD:
    case PC_TOUCH_TARGET_ANALOG:
        bits = direction_bits(layout, f->target, f->x, f->y, (float)pad->config.deadzone / 100.0f, stick_x, stick_y);
        break;
    case PC_TOUCH_TARGET_ROTARY: {
        int cbit = rotary_camera_bit(pad, f);

        bits = direction_bits(layout, f->target, f->x, f->y, (float)pad->config.deadzone / 100.0f, stick_x, stick_y);
        if (logical != NULL) *logical = (uint16_t)(bits | (uint16_t)cbit);
        if (cbit != 0 &&
            (pad->config.rotary_camera == PC_TOUCH_CAMERA_HOLD || rotary_pulse_on(pad, f))) {
            bits |= (uint16_t)cbit;
        }
        return bits;
    }
    case PC_TOUCH_TARGET_CAMERA: {
        float dx_pts = (f->x - f->start_x) * layout->view_w;

        if (dx_pts < -layout->drag_threshold) bits = PC_PAD_L1;
        else if (dx_pts > layout->drag_threshold) bits = PC_PAD_R1;
        break;
    }
    default:
        if (pc_touch_point_in_region(layout, f->target, f->x, f->y, 1.35f)) {
            bits = target_bit(f->target);
        }
        break;
    }
    if (logical != NULL) *logical = bits;
    return bits;
}

static void recompute(PcTouchPad *pad) {
    uint16_t old = pad->mask, mask = 0;
    uint16_t old_haptic = pad->haptic_mask, haptic = 0;
    int i;

    if (pad->layout.config.enabled) {
        for (i = 0; i < PC_TOUCH_MAX_FINGERS; i++) {
            PcTouchFinger *f = &pad->fingers[i];

            if (f->active) {
                uint16_t logical = 0;

                f->bits = finger_bits(pad, f, &logical, NULL, NULL);
                f->logical_bits = logical;
                mask |= f->bits;
                haptic |= logical;
            } else {
                f->bits = 0;
                f->logical_bits = 0;
            }
        }
    } else {
        for (i = 0; i < PC_TOUCH_MAX_FINGERS; i++) {
            pad->fingers[i].bits = 0;
            pad->fingers[i].logical_bits = 0;
        }
    }
    pad->press_edges |= (uint16_t)(mask & ~old);
    pad->release_edges |= (uint16_t)(old & ~mask);
    pad->haptic_edges |= (uint16_t)(haptic & ~old_haptic);
    pad->mask = mask;
    pad->haptic_mask = haptic;
}

static PcTouchFinger *find_finger(PcTouchPad *pad, uint64_t id) {
    int i;

    for (i = 0; i < PC_TOUCH_MAX_FINGERS; i++) {
        if (pad->fingers[i].active && pad->fingers[i].id == id) {
            return &pad->fingers[i];
        }
    }
    return NULL;
}

static int point_in_safe_area(const PcTouchLayout *layout, float x, float y) {
    return x >= layout->safe_x0 && x <= layout->safe_x1 && y >= layout->safe_y0 && y <= layout->safe_y1;
}

#define PC_TOUCH_PI 3.14159265358979323846f

static float wrap_pi(float a) {
    const float two_pi = 2.0f * PC_TOUCH_PI;

    if (a > PC_TOUCH_PI) a -= two_pi;
    if (a <= -PC_TOUCH_PI) a += two_pi;
    return a;
}

static void rotary_reset_motion(PcTouchFinger *f, int have_angle, float angle) {
    f->rotary_have_angle = have_angle;
    f->rotary_prev_angle = angle;
    f->rotary_accum = 0.0f;
    f->rotary_reverse = 0.0f;
    f->rotary_dir = 0;
    f->rotary_pulse_phase = 0;
}

static void rotary_seed(const PcTouchPad *pad, PcTouchFinger *f, float x, float y) {
    const PcTouchRegion *r = &pad->layout.region[PC_TOUCH_TARGET_ROTARY];
    float dx, dy, radius, act;

    f->rotary_accum = 0.0f;
    f->rotary_reverse = 0.0f;
    f->rotary_turn = 0.0f;
    f->rotary_dir = 0;
    f->rotary_pulse_phase = 0;
    f->rotary_have_angle = 0;
    f->rotary_prev_angle = 0.0f;
    if (r->rx <= 0.0f || r->ry <= 0.0f) {
        return;
    }
    dx = (x - r->cx) / r->rx;
    dy = (y - r->cy) / r->ry;
    radius = sqrtf(dx * dx + dy * dy);
    act = (float)pad->config.rotary_activation / 100.0f;
    if (radius > 0.001f && radius >= act) {
        f->rotary_have_angle = 1;
        f->rotary_prev_angle = atan2f(dy, dx);
    }
}

static void rotary_motion(PcTouchPad *pad, PcTouchFinger *f, float x, float y) {
    const PcTouchRegion *r = &pad->layout.region[PC_TOUCH_TARGET_ROTARY];
    const PcTouchConfig *cfg = &pad->config;
    float dx, dy, radius, angle, act, delta, scaled;
    const float deg_to_rad = PC_TOUCH_PI / 180.0f;

    if (f->target != PC_TOUCH_TARGET_ROTARY || r->rx <= 0.0f || r->ry <= 0.0f) {
        return;
    }
    dx = (x - r->cx) / r->rx;
    dy = (y - r->cy) / r->ry;
    radius = sqrtf(dx * dx + dy * dy);
    act = (float)cfg->rotary_activation / 100.0f;
    if (radius <= 0.001f || radius < act) {
        /* Near the centre: never accumulate twist or leave a camera direction latched. */
        rotary_reset_motion(f, 0, 0.0f);
        return;
    }
    angle = atan2f(dy, dx);
    if (!f->rotary_have_angle) {
        f->rotary_have_angle = 1;
        f->rotary_prev_angle = angle;
        return;
    }
    delta = wrap_pi(angle - f->rotary_prev_angle);
    f->rotary_prev_angle = angle;
    f->rotary_turn += delta;
    if (cfg->rotary_camera == PC_TOUCH_CAMERA_OFF) {
        f->rotary_dir = 0;
        f->rotary_accum = 0.0f;
        f->rotary_reverse = 0.0f;
        return;
    }
    scaled = delta * ((float)cfg->rotary_gain / 100.0f);
    if (fabsf(scaled) < (float)cfg->rotary_deadzone * deg_to_rad) {
        return;
    }
    if (f->rotary_dir == 0) {
        float threshold_rad = (float)cfg->rotary_threshold * deg_to_rad;

        f->rotary_accum += scaled;
        if (f->rotary_accum >= threshold_rad) {
            f->rotary_dir = 1;
            f->rotary_accum = 0.0f;
            f->rotary_reverse = 0.0f;
            f->rotary_pulse_phase = 0;
        } else if (f->rotary_accum <= -threshold_rad) {
            f->rotary_dir = -1;
            f->rotary_accum = 0.0f;
            f->rotary_reverse = 0.0f;
            f->rotary_pulse_phase = 0;
        }
    } else {
        float along = scaled * (float)f->rotary_dir;

        if (along >= 0.0f) {
            f->rotary_reverse -= along;
            if (f->rotary_reverse < 0.0f) f->rotary_reverse = 0.0f;
        } else {
            f->rotary_reverse += -along;
            if (f->rotary_reverse >= (float)cfg->rotary_hysteresis * deg_to_rad) {
                f->rotary_dir = 0;
                f->rotary_accum = 0.0f;
                f->rotary_reverse = 0.0f;
                f->rotary_pulse_phase = 0;
            }
        }
    }
}

void pc_touch_pad_finger_down(PcTouchPad *pad, uint64_t id, float x, float y) {
    PcTouchFinger *existing, *slot = NULL;
    int target, i;

    if (pad == NULL || !pad->layout_valid || !pad->config.enabled || !pad->layout.config.enabled) {
        return;
    }
    if (x != x || y != y) { /* NaN */
        return;
    }
    existing = find_finger(pad, id);
    if (existing != NULL) {
        clear_finger(existing);
        recompute(pad);
    }
    target = pc_touch_hit_test(&pad->layout, x, y);
    if (target == PC_TOUCH_TARGET_NONE) {
        if (pad->config.camera_drag && point_in_safe_area(&pad->layout, x, y)) {
            target = PC_TOUCH_TARGET_CAMERA;
        } else {
            return;
        }
    }
    for (i = 0; i < PC_TOUCH_MAX_FINGERS; i++) {
        if (!pad->fingers[i].active) {
            slot = &pad->fingers[i];
            break;
        }
    }
    if (slot == NULL) {
        return;
    }
    clear_finger(slot);
    slot->active = 1;
    slot->id = id;
    slot->target = target;
    slot->x = slot->start_x = x;
    slot->y = slot->start_y = y;
    if (target == PC_TOUCH_TARGET_ROTARY) {
        rotary_seed(pad, slot, x, y);
    }
    recompute(pad);
}

void pc_touch_pad_finger_motion(PcTouchPad *pad, uint64_t id, float x, float y) {
    PcTouchFinger *f;

    if (pad == NULL || !pad->layout_valid || x != x || y != y) {
        return;
    }
    f = find_finger(pad, id);
    if (f == NULL) {
        return;
    }
    if (pad->layout.config.enabled && f->target == PC_TOUCH_TARGET_ROTARY) {
        rotary_motion(pad, f, x, y);
    }
    f->x = x;
    f->y = y;
    recompute(pad);
}

void pc_touch_pad_finger_up(PcTouchPad *pad, uint64_t id) {
    PcTouchFinger *f;

    if (pad == NULL) {
        return;
    }
    f = find_finger(pad, id);
    if (f == NULL) {
        return;
    }
    clear_finger(f);
    recompute(pad);
}

void pc_touch_pad_finger_cancel(PcTouchPad *pad, uint64_t id) {
    pc_touch_pad_finger_up(pad, id);
}

void pc_touch_pad_release_all(PcTouchPad *pad) {
    int i;

    if (pad == NULL) {
        return;
    }
    for (i = 0; i < PC_TOUCH_MAX_FINGERS; i++) {
        clear_finger(&pad->fingers[i]);
    }
    recompute(pad);
}

uint16_t pc_touch_pad_mask(const PcTouchPad *pad) {
    return pad != NULL ? pad->mask : 0;
}

uint16_t pc_touch_pad_take_press_edges(PcTouchPad *pad) {
    uint16_t edges;

    if (pad == NULL) {
        return 0;
    }
    edges = pad->press_edges;
    pad->press_edges = 0;
    pad->release_edges = 0;
    return edges;
}

uint16_t pc_touch_pad_take_haptic_edges(PcTouchPad *pad) {
    uint16_t edges;

    if (pad == NULL) {
        return 0;
    }
    edges = pad->haptic_edges;
    pad->haptic_edges = 0;
    return edges;
}

void pc_touch_pad_tick(PcTouchPad *pad) {
    int i, changed = 0;

    if (pad == NULL) {
        return;
    }
    pad->frame++;
    if (!pad->layout_valid || !pad->layout.config.enabled ||
        pad->config.rotary_camera != PC_TOUCH_CAMERA_PULSE) {
        return;
    }
    for (i = 0; i < PC_TOUCH_MAX_FINGERS; i++) {
        PcTouchFinger *f = &pad->fingers[i];

        if (!f->active || f->target != PC_TOUCH_TARGET_ROTARY || f->rotary_dir == 0) {
            continue;
        }
        f->rotary_pulse_phase++;
        if (f->rotary_pulse_phase >= pad->config.rotary_pulse_period) {
            f->rotary_pulse_phase = 0;
        }
        changed = 1;
    }
    if (changed) {
        recompute(pad);
    }
}

int pc_touch_pad_finger_count(const PcTouchPad *pad) {
    int i, n = 0;

    if (pad == NULL) {
        return 0;
    }
    for (i = 0; i < PC_TOUCH_MAX_FINGERS; i++) {
        n += pad->fingers[i].active != 0;
    }
    return n;
}

void pc_touch_pad_snapshot(const PcTouchPad *pad, PcTouchSnapshot *out) {
    int i, best = -1, rotary = -1;

    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (pad == NULL) {
        return;
    }
    out->mask = pad->mask;
    for (i = 0; i < PC_TOUCH_MAX_FINGERS; i++) {
        const PcTouchFinger *f = &pad->fingers[i];

        if (!f->active) {
            continue;
        }
        out->finger_count++;
        if (f->target >= 0 && f->target < PC_TOUCH_TARGET_COUNT) {
            out->active_targets |= PC_TOUCH_TARGET_BIT(f->target);
        }
        if ((f->target == PC_TOUCH_TARGET_DPAD || f->target == PC_TOUCH_TARGET_ANALOG) &&
            (best < 0 || f->target == PC_TOUCH_TARGET_ANALOG)) {
            best = i;
        }
        if (f->target == PC_TOUCH_TARGET_ROTARY) {
            if (rotary < 0) {
                rotary = i;
            }
            best = i;
        }
    }
    if (best >= 0 && pad->layout_valid) {
        const PcTouchFinger *f = &pad->fingers[best];
        const PcTouchRegion *r = &pad->layout.region[f->target];
        float dx = 0.0f, dy = 0.0f, radius = 0.0f;

        if (r->rx > 0.0f && r->ry > 0.0f) {
            dx = (f->x - r->cx) / r->rx;
            dy = (f->y - r->cy) / r->ry;
            radius = sqrtf(dx * dx + dy * dy);
            out->stick_x = clampf(dx, -1.0f, 1.0f);
            out->stick_y = clampf(dy, -1.0f, 1.0f);
        }
        if (rotary >= 0) {
            const PcTouchFinger *rf = &pad->fingers[rotary];

            out->rotary_radius = radius;
            out->rotary_angle = radius > 0.001f ? atan2f(dy, dx) : 0.0f;
            out->rotary_turn = rf->rotary_turn;
            out->rotary_dir = rf->rotary_dir != 0 && pad->config.rotary_camera != PC_TOUCH_CAMERA_OFF
                                  ? (pad->config.rotary_invert ? -rf->rotary_dir : rf->rotary_dir)
                                  : 0;
        }
    }
}
