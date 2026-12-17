#ifndef PC_RUNTIME_MOTION_PAD_H
#define PC_RUNTIME_MOTION_PAD_H

/* Native motion controls (issue #33): pure C, no CoreMotion, SDL or game headers. A calibrated device-motion sample
 * (gravity, user acceleration and rotation rate in the device frame plus the interface orientation) is transformed
 * into landscape/screen coordinates, smoothed, neutral-pose calibrated and mapped to PS1 pad bits:
 *   - tilt (gravity roll/pitch relative to the recentered neutral pose) -> 8-way arrows in move/both modes;
 *   - camera L1/R1 from tilt roll, twist around the screen normal, or rotation rate around screen up (camera/both);
 *   - gestures (physically lifting the phone, shaking, twisting, tilt-flicking) -> configurable PS1 buttons with
 *     thresholds, confirmation, hold and cooldown, default lift -> Cross (jump).
 * Outputs are additive (the SDL layer ORs the motion mask with keyboard, gamepad and touch) and default OFF so
 * existing behavior is unchanged unless [motion] enabled=1. All tunables are validated through the reusable
 * PcMotionConfig API (set_option/name/parse) for the settings UI (#34). */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PC_MOTION_MIN_SENSITIVITY 25
#define PC_MOTION_MAX_SENSITIVITY 400
#define PC_MOTION_MIN_TILT_FULL_SCALE 10
#define PC_MOTION_MAX_TILT_FULL_SCALE 80
#define PC_MOTION_MAX_TILT_DEADZONE 45
#define PC_MOTION_MAX_TILT_HYSTERESIS 30
#define PC_MOTION_MAX_SMOOTHING_MS 500
#define PC_MOTION_MIN_ROTATION_FULL_SCALE 20
#define PC_MOTION_MAX_ROTATION_FULL_SCALE 720
#define PC_MOTION_MIN_CAMERA_THRESHOLD 5
#define PC_MOTION_MAX_CAMERA_THRESHOLD 100
#define PC_MOTION_MAX_CAMERA_HYSTERESIS 50
#define PC_MOTION_MIN_PULSE_PERIOD 2
#define PC_MOTION_MAX_PULSE_PERIOD 120
#define PC_MOTION_MIN_PULSE_DUTY 5
#define PC_MOTION_MAX_PULSE_DUTY 100
#define PC_MOTION_MAX_DEBUG_INTERVAL 600
#define PC_MOTION_MIN_LIFT_THRESHOLD 10
#define PC_MOTION_MAX_GESTURE_THRESHOLD 150
#define PC_MOTION_MAX_LIFT_CONFIRM 10
#define PC_MOTION_MIN_GESTURE_COOLDOWN 50
#define PC_MOTION_MAX_GESTURE_COOLDOWN 2000
#define PC_MOTION_MIN_SHAKE_WINDOW 30
#define PC_MOTION_MAX_SHAKE_WINDOW 1000
#define PC_MOTION_MIN_TWIST_THRESHOLD 15
#define PC_MOTION_MAX_TWIST_THRESHOLD 360
#define PC_MOTION_MIN_FLICK_THRESHOLD 30
#define PC_MOTION_MAX_FLICK_THRESHOLD 720
#define PC_MOTION_MIN_GESTURE_HOLD 20
#define PC_MOTION_MAX_GESTURE_HOLD 500
#define PC_MOTION_NAME_MAX 16

typedef enum {
    PC_MOTION_MODE_OFF = 0,
    PC_MOTION_MODE_CAMERA = 1,
    PC_MOTION_MODE_MOVE = 2,
    PC_MOTION_MODE_BOTH = 3
} PcMotionMode;

typedef enum {
    PC_MOTION_CAMERA_ROLL = 0,      /* tilt roll (gravity screen-x relative to neutral) -> L1/R1 */
    PC_MOTION_CAMERA_TWIST = 1,     /* rotation rate around the screen normal -> L1/R1 */
    PC_MOTION_CAMERA_PITCH_RATE = 2 /* rotation rate around the screen up axis -> L1/R1 */
} PcMotionCameraSource;

typedef enum {
    PC_MOTION_ORIENTATION_PORTRAIT = 0,
    PC_MOTION_ORIENTATION_LANDSCAPE_LEFT = 1,  /* UIInterfaceOrientationLandscapeLeft (home indicator left) */
    PC_MOTION_ORIENTATION_LANDSCAPE_RIGHT = 2, /* UIInterfaceOrientationLandscapeRight (home indicator right) */
    PC_MOTION_ORIENTATION_PORTRAIT_UPSIDE_DOWN = 3
} PcMotionOrientation;

/* Raw calibrated device-motion sample in CoreMotion's device frame: x right, y toward the top (portrait), z out of
 * the screen. gravity is in g, acceleration is user acceleration (gravity removed) in g, rotation_rate in rad/s.
 * orientation is the current interface orientation; valid=0 means no fresh sensor sample. */
typedef struct {
    float gravity_x, gravity_y, gravity_z;
    float accel_x, accel_y, accel_z;
    float rotation_x, rotation_y, rotation_z;
    int orientation; /* PcMotionOrientation */
    int valid;
} PcMotionSample;

typedef struct {
    int enabled;             /* 0 (default) disables every motion output/gesture; 1 enables the mapper */
    int mode;                /* PcMotionMode: off (gestures only), camera, move or both */
    int camera_source;       /* PcMotionCameraSource */
    int tilt_sensitivity;    /* percent 25..400, default 100 */
    int tilt_full_scale;     /* degrees 10..80 for full deflection, default 30 */
    int tilt_deadzone;       /* degrees 0..45, default 8 */
    int tilt_hysteresis;     /* degrees 0..30 (engage above deadzone+hysteresis, release below deadzone), default 3 */
    int invert_x;            /* 0/1: flip horizontal tilt/camera direction */
    int invert_y;            /* 0/1: flip vertical tilt direction */
    int smoothing_ms;        /* low-pass time constant 0..500 ms, default 60 (0 = no smoothing) */
    int rotation_full_scale; /* deg/s 20..720 for full rotation-rate deflection, default 120 */
    int camera_sensitivity;  /* percent 25..400, default 100 */
    int camera_threshold;    /* percent 5..100 of full scale to engage L1/R1, default 35 */
    int camera_hysteresis;   /* percentage points 0..50 below the threshold to release, default 10 */
    int camera_pulse;        /* 0/1: pulse L1/R1 at period/duty instead of holding, default 0 */
    int camera_pulse_period; /* frames 2..120, default 8 */
    int camera_pulse_duty;   /* percent on-time 5..100, default 50 */
    int recenter_on_start;   /* 0/1: capture the first valid sample as neutral pose, default 1 */
    int debug;               /* 0/1: log raw/calibrated motion samples when enabled, default 0 */
    int debug_interval;      /* frames between debug lines 1..600, default 30 */
    int gesture_hold_ms;     /* ms a triggered gesture button is held 20..500, default 90 */
    int lift_button;         /* PS1 button bit (pad.h) or 0 none; default PC_PAD_CROSS */
    int lift_threshold;      /* hundredths of g 10..150, default 35 (0.35 g upward acceleration) */
    int lift_confirm_frames; /* consecutive frames above threshold 1..10, default 2 */
    int lift_cooldown_ms;    /* ms 50..2000, default 350 */
    int shake_button;        /* PS1 button bit or 0 none (default) */
    int shake_threshold;     /* hundredths of g 10..150, default 60 */
    int shake_window_ms;     /* ms to see the reverse peak 30..1000, default 180 */
    int shake_cooldown_ms;   /* ms 50..2000, default 400 */
    int twist_button;        /* PS1 button bit or 0 none (default) */
    int twist_threshold;     /* degrees 15..360 accumulated twist, default 90 */
    int twist_cooldown_ms;   /* ms 50..2000, default 400 */
    int flick_button;        /* PS1 button bit or 0 none (default) */
    int flick_threshold;     /* deg/s 30..720 tilt rotation rate, default 180 */
    int flick_cooldown_ms;   /* ms 50..2000, default 300 */
} PcMotionConfig;

typedef struct {
    uint16_t mask;         /* PS1 pad bits contributed now (after pulse modulation) */
    uint16_t logical_mask; /* held/engaged bits before camera pulse modulation (haptic edges) */
    int calibrated;        /* a neutral pose baseline is available */
    int move_active;       /* movement passed its deadzone/hysteresis and is driving arrows */
    int camera_dir;        /* engaged camera direction: -1 L1, +1 R1, 0 none */
    float tilt_x_deg;      /* calibrated roll relative to neutral, degrees (screen x) */
    float tilt_y_deg;      /* calibrated pitch relative to neutral, degrees (screen y) */
    float lift_g;          /* current upward user acceleration in g (world up from gravity) */
    float gravity_x, gravity_y, gravity_z; /* filtered screen-frame gravity (g) */
    float accel_x, accel_y, accel_z;       /* raw screen-frame user acceleration (g) */
    float rotation_x, rotation_y, rotation_z; /* raw screen-frame rotation rate (rad/s) */
    uint32_t frame;
} PcMotionSnapshot;

typedef struct {
    PcMotionConfig config;
    /* filtered sample (screen frame) */
    float gx, gy, gz;       /* gravity (g) */
    float wx, wy, wz;       /* rotation rate (rad/s) */
    int have_filter;
    /* neutral pose baseline (roll/pitch degrees from gravity) */
    float base_roll, base_pitch;
    int calibrated;
    int recenter_pending;
    /* last raw/derived sample for snapshot/debug */
    float raw_gx, raw_gy, raw_gz;
    float raw_ax, raw_ay, raw_az;
    float raw_rx, raw_ry, raw_rz;
    float tilt_x_deg, tilt_y_deg, lift_g;
    float gravity_dx, gravity_dy, gravity_dz; /* raw device gravity, for debug */
    /* latched outputs */
    int move_active;
    uint16_t move_bits;
    int camera_dir;
    int camera_pulse_phase;
    /* gesture detectors */
    int lift_confirm;
    int lift_need_release;
    float lift_hold_ms, lift_cooldown_ms;
    int shake_sign, shake_axis;
    float shake_since_ms, shake_hold_ms, shake_cooldown_ms;
    float twist_accum, twist_hold_ms, twist_cooldown_ms;
    float flick_hold_ms, flick_cooldown_ms;
    uint16_t gesture_bits;
    /* masks/edges */
    uint16_t mask, logical_mask, haptic_mask, haptic_edges;
    uint32_t frame;
    int valid;
} PcMotionPad;

/* Defaults: all off (enabled=0, mode=off), neutral recenter on start, lift -> Cross at 0.35 g. */
void pc_motion_config_init(PcMotionConfig *config);
/* Clamp every field into its valid range and unknown enum values to defaults. Safe on NULL. */
void pc_motion_config_clamp(PcMotionConfig *config);
const char *pc_motion_mode_name(int mode);
int pc_motion_mode_parse(const char *text);
const char *pc_motion_camera_source_name(int source);
int pc_motion_camera_source_parse(const char *text);
const char *pc_motion_button_name(int bit);
int pc_motion_button_parse(const char *text);
/* Reusable validated [motion] key setter for UI/tests (issue #34): returns 1 when applied, 0 for an unknown key or
 * an invalid/out-of-range value (the config is left unchanged). */
int pc_motion_config_set_option(PcMotionConfig *config, const char *key, const char *value);

void pc_motion_pad_init(PcMotionPad *pad, const PcMotionConfig *config);
/* Replace the active config without losing calibration if still enabled in the same neutral frame. */
void pc_motion_pad_set_config(PcMotionPad *pad, const PcMotionConfig *config);
/* Capture the current filtered pose as the neutral baseline on the next valid sample (immediate if samples exist). */
void pc_motion_pad_recenter(PcMotionPad *pad);
/* Clear held outputs/gestures and latches (pause/resume/focus loss); keeps calibration and config. */
void pc_motion_pad_release_all(PcMotionPad *pad);
/* Feed one sample and advance dt seconds (normally 1/60). Invalid/NULL sample still advances timers and clears
 * held outputs. Returns the current mask. */
uint16_t pc_motion_pad_update(PcMotionPad *pad, const PcMotionSample *sample, float dt);
uint16_t pc_motion_pad_mask(const PcMotionPad *pad);
uint16_t pc_motion_pad_take_haptic_edges(PcMotionPad *pad);
void pc_motion_pad_snapshot(const PcMotionPad *pad, PcMotionSnapshot *out);
/* Pure orientation transform exposed for tests/diagnostics: rotate a device-frame vector (x,y,z) into screen
 * coordinates (right, up, out) for the given interface orientation. */
void pc_motion_screen_axes(int orientation, float out_right[3], float out_up[3], float out_out[3]);

#ifdef __cplusplus
}
#endif

#endif /* PC_RUNTIME_MOTION_PAD_H */
