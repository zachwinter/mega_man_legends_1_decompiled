#ifndef PC_USER_CONFIG_H
#define PC_USER_CONFIG_H

#include "user_paths.h"
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PC_USER_BUTTONS 16
#define PC_USER_BINDING_MAX 64
#define PC_USER_RENDERER_MAX 32
#define PC_USER_PRESENTER_MAX 16
#define PC_USER_GPU_RENDERER_MAX 16
#define PC_USER_UPSCALER_MAX 24
#define PC_USER_UPSCALE_QUALITY_MAX 24
#define PC_USER_FLICKER_MAX 16
#define PC_USER_TOUCH_LAYOUT_MAX 16
#define PC_USER_RECENT_MAX 8

typedef enum {
    PC_USER_FILTER_NEAREST,
    PC_USER_FILTER_LINEAR
} PcUserFilter;

typedef enum {
    PC_USER_FIT_4_3,
    PC_USER_FIT_INTEGER,
    PC_USER_FIT_STRETCH
} PcUserFit;

typedef struct {
    char disc[PC_USER_PATH_MAX];
    int scale, fullscreen, audio_latency; /* ms; 0 keeps the audio backend's default */
    char keyboard[PC_USER_BUTTONS][PC_USER_BINDING_MAX];
    char gamepad[PC_USER_BUTTONS][PC_USER_BINDING_MAX];
    int monitor;
    PcUserFilter filter;
    PcUserFit fit;
    char renderer[PC_USER_RENDERER_MAX];
    char presenter[PC_USER_PRESENTER_MAX];   /* provisional: auto (default/SDL path), sdl, metal (issue #18) */
    char gpu_renderer[PC_USER_GPU_RENDERER_MAX]; /* provisional R1: soft (default) or metal (issue #20) */
    int gpu_scale;                           /* R1 VRAM scale 1..8, 0 = default (clamped by device) */
    char upscaler[PC_USER_UPSCALER_MAX];     /* provisional: off (default), fsr1, metalfx-spatial (issue #19), metalfx-temporal (issue #23) */
    char upscale_quality[PC_USER_UPSCALE_QUALITY_MAX]; /* native, quality (default), balanced, performance, ultra-performance */
    char fix_flicker[PC_USER_FLICKER_MAX];   /* provisional P5: off (default), on (F1+F2), f1, f2 */
    int touch_enabled;                        /* iOS on-screen controls (issue #29), default 1 */
    int touch_opacity;                        /* percent 15..100, default 55 */
    int touch_scale;                          /* percent 50..150, default 100 */
    char touch_layout[PC_USER_TOUCH_LAYOUT_MAX]; /* dpad (default), analog or rotary */
    int touch_deadzone;                       /* percent 0..50, default 20 */
    int touch_lefty;                          /* 0 (default) or 1: swap movement and face sides */
    int touch_camera_drag;                    /* 0 (default) or 1: horizontal drag on empty area turns camera */
    int touch_haptic;                         /* 0 or 1 (default): light haptic on touch button press */
    int touch_rotary_gain;                    /* rotary sensitivity percent 25..400, default 100 */
    int touch_rotary_threshold;               /* rotary engage threshold degrees 5..180, default 30 */
    int touch_rotary_hysteresis;              /* rotary release/reverse hysteresis degrees 0..90, default 8 */
    int touch_rotary_deadzone;                /* rotary per-update jitter deadband degrees 0..45, default 1 */
    int touch_rotary_activation;              /* rotary activation radius percent 0..100, default 35 */
    int touch_rotary_invert;                  /* 0 (default): clockwise -> R1; 1: clockwise -> L1 */
    char touch_rotary_camera[PC_USER_TOUCH_LAYOUT_MAX]; /* off, hold (default) or pulse */
    int touch_rotary_pulse_period;            /* pulse period in frames 2..120, default 8 */
    int touch_rotary_pulse_duty;              /* pulse on-time percent 5..100, default 50 */
    /* Native CoreMotion controls (issue #33), [motion]; defaults all off (enabled=0, mode=off). */
    int motion_enabled;                       /* 0 (default) or 1 */
    char motion_mode[PC_USER_TOUCH_LAYOUT_MAX]; /* off (default), camera, move or both (gestures work in off too) */
    char motion_camera_source[PC_USER_TOUCH_LAYOUT_MAX]; /* roll (default), twist or pitch_rate */
    int motion_tilt_sensitivity;              /* percent 25..400, default 100 */
    int motion_tilt_full_scale;               /* degrees 10..80 for full tilt, default 30 */
    int motion_tilt_deadzone;                 /* degrees 0..45, default 8 */
    int motion_tilt_hysteresis;               /* degrees 0..30, default 3 */
    int motion_invert_x;                      /* 0/1 horizontal invert */
    int motion_invert_y;                      /* 0/1 vertical invert */
    int motion_smoothing_ms;                  /* low-pass time constant 0..500 ms, default 60 */
    int motion_rotation_full_scale;           /* deg/s 20..720, default 120 */
    int motion_camera_sensitivity;            /* percent 25..400, default 100 */
    int motion_camera_threshold;              /* percent 5..100, default 35 */
    int motion_camera_hysteresis;             /* percent 0..50, default 10 */
    int motion_camera_pulse;                  /* 0/1 pulse L1/R1 instead of hold, default 0 */
    int motion_camera_pulse_period;           /* frames 2..120, default 8 */
    int motion_camera_pulse_duty;             /* percent 5..100, default 50 */
    int motion_recenter_on_start;             /* 0/1 neutral pose captured on start, default 1 */
    int motion_debug;                         /* 0/1 log raw/calibrated samples, default 0 */
    int motion_debug_interval;                /* frames 1..600, default 30 */
    int motion_gesture_hold_ms;               /* ms 20..500, default 90 */
    char motion_lift_button[PC_USER_TOUCH_LAYOUT_MAX]; /* none or PS1 button, default cross (jump) */
    int motion_lift_threshold;                /* hundredths of g 10..150, default 35 */
    int motion_lift_confirm_frames;           /* frames 1..10, default 2 */
    int motion_lift_cooldown_ms;              /* ms 50..2000, default 350 */
    char motion_shake_button[PC_USER_TOUCH_LAYOUT_MAX]; /* default none */
    int motion_shake_threshold;               /* hundredths of g 10..150, default 60 */
    int motion_shake_window_ms;               /* ms 30..1000, default 180 */
    int motion_shake_cooldown_ms;             /* ms 50..2000, default 400 */
    char motion_twist_button[PC_USER_TOUCH_LAYOUT_MAX]; /* default none */
    int motion_twist_threshold;               /* degrees 15..360, default 90 */
    int motion_twist_cooldown_ms;             /* ms 50..2000, default 400 */
    char motion_flick_button[PC_USER_TOUCH_LAYOUT_MAX]; /* default none */
    int motion_flick_threshold;               /* deg/s 30..720, default 180 */
    int motion_flick_cooldown_ms;             /* ms 50..2000, default 300 */
    int volume, mute;
    char card1[PC_USER_PATH_MAX];
    int card2;
    char card2_path[PC_USER_PATH_MAX];
    int skip;
    char recent[PC_USER_RECENT_MAX][PC_USER_PATH_MAX];
} PcUserConfig;

/* Names in wire bit order, shared by the INI keys and SDL binding adapter. */
const char *pc_user_button_name(int index);
void pc_user_config_init(PcUserConfig *config);
/* Bad entries warn once and use their default. No disc access or SDL initialization. Returns -1 on an I/O error. */
int pc_user_config_parse(FILE *file, const char *path, PcUserConfig *config);
/* Loads existing settings. With a non-NULL created, create a missing template and set *created to 1, or 0 on load.
 * With NULL, a missing file uses defaults without creating anything. */
int pc_user_config_load(const char *path, PcUserConfig *config, int *created, char *err, size_t size);
/* Save changed values atomically and preserve the rest of the file. Returns -1 with a message on failure. */
int pc_user_config_save(const char *path, const PcUserConfig *config, char *err, size_t size);
/* Reusable single-option API for the settings UI/tests (issue #34): sections/keys are the config.ini names.
 * get returns the canonical INI text (0, or -1 for an unknown key/invalid stored value). set validates through the
 * same parser/validator as config.ini and leaves config unchanged on an unknown key or invalid value (0, or -1).
 * reset writes the default from pc_user_config_init for that key. */
int pc_user_config_get_option(const PcUserConfig *config, const char *section, const char *key, char *out, size_t size);
int pc_user_config_set_option(PcUserConfig *config, const char *section, const char *key, const char *value);
int pc_user_config_reset_option(PcUserConfig *config, const char *section, const char *key);
/* Add an absolute path on success; an empty or unresolvable path leaves the list alone. */
void pc_user_config_add_recent(PcUserConfig *config, const char *disc);
/* Check a disc read-only against the US executable fingerprint. No SDL or game state. */
int pc_user_disc_check(const char *path, char *err, size_t size);
/* True for "auto" and this SDL build's render drivers; callable before SDL initialization. */
int pc_user_renderer_available(const char *name);

#ifdef __cplusplus
}
#endif

#endif
