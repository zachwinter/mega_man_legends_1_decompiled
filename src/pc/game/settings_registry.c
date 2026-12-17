/* Generic settings/option registry (issue #34). Metadata over PcUserConfig + dispatch to user_config.c and the
 * reusable touch/motion config APIs. Keep in sync with the [touch]/[motion]/[display]/[audio]/[game] keys; the
 * registry tests check every descriptor's default, round-trip, range and touch/motion set_option equivalence. */
#include "settings_registry.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const PcSettingSectionDescriptor sections[PC_SETTING_SECTION_COUNT] = {
    {PC_SETTING_SECTION_TOUCH, "touch", "Controls / Touch", "On-screen controls, layout and rotary stick"},
    {PC_SETTING_SECTION_MOTION, "motion", "Motion / Gestures", "CoreMotion tilt, camera and gesture buttons"},
    {PC_SETTING_SECTION_DISPLAY, "display", "Display / Renderer", "Window, renderer, upscaling and flicker fixes"},
    {PC_SETTING_SECTION_AUDIO, "audio", "Audio", "Volume, mute and audio latency"},
    {PC_SETTING_SECTION_SYSTEM, "system", "Disc Image / About", "Disc image, logs and startup options"},
};

static const char *const filter_choices[] = {"nearest", "linear"};
static const char *const fit_choices[] = {"4:3", "integer", "stretch"};
static const char *const renderer_choices[] = {"auto", "software"};
static const char *const presenter_choices[] = {"auto", "sdl", "metal"};
static const char *const gpu_renderer_choices[] = {"soft", "metal", "auto"};
static const char *const upscaler_choices[] = {"off", "fsr1", "metalfx-spatial", "metalfx-temporal"};
static const char *const upscale_quality_choices[] = {"native", "quality", "balanced", "performance", "ultra-performance"};
static const char *const fix_flicker_choices[] = {"off", "on", "f1", "f2"};
static const char *const touch_layout_choices[] = {"dpad", "analog", "rotary"};
static const char *const rotary_camera_choices[] = {"off", "hold", "pulse"};
static const char *const motion_mode_choices[] = {"off", "camera", "move", "both"};
static const char *const motion_camera_choices[] = {"roll", "twist", "pitch_rate"};
static const char *const motion_button_choices[] = {
    "none", "select", "l3", "r3", "start", "up", "right", "down", "left",
    "l2", "r2", "l1", "r1", "triangle", "circle", "cross", "square"
};

#define N_OF(a) ((int)(sizeof(a) / sizeof((a)[0])))

static const PcSettingDescriptor settings[] = {
    /* ---- Controls / Touch (issue #29/#32) ---- */
    {PC_SETTING_SECTION_TOUCH, "touch", "enabled", "Touch controls", "Touch overlay",
     PC_SETTING_KIND_BOOL, PC_SETTING_APPLY_LIVE, 0, 1, 1, "1", NULL, 0, "", PC_SETTING_ACTION_NONE,
     "Show the on-screen touch controls; controllers and keyboards still work when off."},
    {PC_SETTING_SECTION_TOUCH, "touch", "opacity", "Opacity", "Touch overlay",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_TOUCH_MIN_OPACITY, PC_TOUCH_MAX_OPACITY, 5, "55", NULL, 0, "%",
     PC_SETTING_ACTION_NONE, "Overall transparency of the touch overlay."},
    {PC_SETTING_SECTION_TOUCH, "touch", "scale", "Control size", "Touch overlay",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_TOUCH_MIN_SCALE, PC_TOUCH_MAX_SCALE, 5, "100", NULL, 0, "%",
     PC_SETTING_ACTION_NONE, "Size of the virtual controls; the layout clamps to the safe area."},
    {PC_SETTING_SECTION_TOUCH, "touch", "layout", "Movement layout", "Touch overlay",
     PC_SETTING_KIND_ENUM, PC_SETTING_APPLY_LIVE, 0, 0, 0, "dpad", touch_layout_choices, N_OF(touch_layout_choices),
     "", PC_SETTING_ACTION_NONE, "Left-side movement control: d-pad, analog stick or rotary arrows + twist camera."},
    {PC_SETTING_SECTION_TOUCH, "touch", "deadzone", "Deadzone", "Touch overlay",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, 0, PC_TOUCH_MAX_DEADZONE, 1, "20", NULL, 0, "%",
     PC_SETTING_ACTION_NONE, "Ignore movement near the centre of the movement control."},
    {PC_SETTING_SECTION_TOUCH, "touch", "lefty", "Swap sides", "Touch overlay",
     PC_SETTING_KIND_BOOL, PC_SETTING_APPLY_LIVE, 0, 1, 1, "0", NULL, 0, "", PC_SETTING_ACTION_NONE,
     "Swap the movement control and face-button sides; shoulders stay on their sides."},
    {PC_SETTING_SECTION_TOUCH, "touch", "camera_drag", "Camera drag", "Touch overlay",
     PC_SETTING_KIND_BOOL, PC_SETTING_APPLY_LIVE, 0, 1, 1, "0", NULL, 0, "", PC_SETTING_ACTION_NONE,
     "Horizontal drag on empty screen area turns the camera (L1/R1)."},
    {PC_SETTING_SECTION_TOUCH, "touch", "haptic", "Haptic feedback", "Touch overlay",
     PC_SETTING_KIND_BOOL, PC_SETTING_APPLY_LIVE, 0, 1, 1, "1", NULL, 0, "", PC_SETTING_ACTION_NONE,
     "Light haptic tap when a touch button, direction or camera turn engages."},
    {PC_SETTING_SECTION_TOUCH, "touch", "rotary_gain", "Rotary sensitivity", "Rotary stick",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_TOUCH_MIN_ROTARY_GAIN, PC_TOUCH_MAX_ROTARY_GAIN, 5, "100", NULL, 0,
     "%", PC_SETTING_ACTION_NONE, "Angular twist sensitivity; 100% is 1:1."},
    {PC_SETTING_SECTION_TOUCH, "touch", "rotary_threshold", "Rotary threshold", "Rotary stick",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_TOUCH_MIN_ROTARY_THRESHOLD, PC_TOUCH_MAX_ROTARY_THRESHOLD, 1, "30",
     NULL, 0, "deg", PC_SETTING_ACTION_NONE, "Scaled twist needed to engage camera L1/R1."},
    {PC_SETTING_SECTION_TOUCH, "touch", "rotary_hysteresis", "Rotary hysteresis", "Rotary stick",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, 0, PC_TOUCH_MAX_ROTARY_HYSTERESIS, 1, "8", NULL, 0, "deg",
     PC_SETTING_ACTION_NONE, "Reverse twist needed to release or switch the engaged camera direction."},
    {PC_SETTING_SECTION_TOUCH, "touch", "rotary_deadzone", "Rotary jitter deadzone", "Rotary stick",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, 0, PC_TOUCH_MAX_ROTARY_DEADZONE, 1, "1", NULL, 0, "deg",
     PC_SETTING_ACTION_NONE, "Per-update angular jitter ignored before accumulation."},
    {PC_SETTING_SECTION_TOUCH, "touch", "rotary_activation", "Rotary activation radius", "Rotary stick",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, 0, PC_TOUCH_MAX_ROTARY_ACTIVATION, 5, "35", NULL, 0, "%",
     PC_SETTING_ACTION_NONE, "Twist inside this radius of the stick is ignored and releases any latch."},
    {PC_SETTING_SECTION_TOUCH, "touch", "rotary_invert", "Invert rotary camera", "Rotary stick",
     PC_SETTING_KIND_BOOL, PC_SETTING_APPLY_LIVE, 0, 1, 1, "0", NULL, 0, "", PC_SETTING_ACTION_NONE,
     "Swap clockwise/counter-clockwise camera directions (default clockwise -> R1)."},
    {PC_SETTING_SECTION_TOUCH, "touch", "rotary_camera", "Rotary camera mode", "Rotary stick",
     PC_SETTING_KIND_ENUM, PC_SETTING_APPLY_LIVE, 0, 0, 0, "hold", rotary_camera_choices, N_OF(rotary_camera_choices),
     "", PC_SETTING_ACTION_NONE, "Camera output when twisting: hold L1/R1, pulse at period/duty, or off."},
    {PC_SETTING_SECTION_TOUCH, "touch", "rotary_pulse_period", "Rotary pulse period", "Rotary stick",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_TOUCH_MIN_ROTARY_PULSE_PERIOD, PC_TOUCH_MAX_ROTARY_PULSE_PERIOD, 1,
     "8", NULL, 0, "frames", PC_SETTING_ACTION_NONE, "Pulse-mode period in video frames."},
    {PC_SETTING_SECTION_TOUCH, "touch", "rotary_pulse_duty", "Rotary pulse duty", "Rotary stick",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_TOUCH_MIN_ROTARY_PULSE_DUTY, PC_TOUCH_MAX_ROTARY_PULSE_DUTY, 5,
     "50", NULL, 0, "%", PC_SETTING_ACTION_NONE, "Pulse-mode on-time within each period."},

    /* ---- Motion / Gestures (issue #33) ---- */
    {PC_SETTING_SECTION_MOTION, "motion", "enabled", "Motion controls", "Tilt & camera",
     PC_SETTING_KIND_BOOL, PC_SETTING_APPLY_LIVE, 0, 1, 1, "0", NULL, 0, "", PC_SETTING_ACTION_NONE,
     "Enable CoreMotion tilt, camera and gesture outputs; off by default."},
    {PC_SETTING_SECTION_MOTION, "motion", "mode", "Motion mode", "Tilt & camera",
     PC_SETTING_KIND_ENUM, PC_SETTING_APPLY_LIVE, 0, 0, 0, "off", motion_mode_choices, N_OF(motion_mode_choices),
     "", PC_SETTING_ACTION_NONE, "Off (gestures only), camera L1/R1, tilt movement, or both."},
    {PC_SETTING_SECTION_MOTION, "motion", "camera_source", "Camera source", "Tilt & camera",
     PC_SETTING_KIND_ENUM, PC_SETTING_APPLY_LIVE, 0, 0, 0, "roll", motion_camera_choices, N_OF(motion_camera_choices),
     "", PC_SETTING_ACTION_NONE, "Camera input: tilt roll, twist around screen normal, or pitch rotation rate."},
    {PC_SETTING_SECTION_MOTION, "motion", "tilt_sensitivity", "Tilt sensitivity", "Tilt & camera",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_MOTION_MIN_SENSITIVITY, PC_MOTION_MAX_SENSITIVITY, 5, "100", NULL, 0,
     "%", PC_SETTING_ACTION_NONE, "Multiplier for tilt movement and camera deflection."},
    {PC_SETTING_SECTION_MOTION, "motion", "tilt_full_scale", "Full tilt angle", "Tilt & camera",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_MOTION_MIN_TILT_FULL_SCALE, PC_MOTION_MAX_TILT_FULL_SCALE, 1, "30",
     NULL, 0, "deg", PC_SETTING_ACTION_NONE, "Tilt in degrees for full deflection."},
    {PC_SETTING_SECTION_MOTION, "motion", "tilt_deadzone", "Tilt deadzone", "Tilt & camera",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, 0, PC_MOTION_MAX_TILT_DEADZONE, 1, "8", NULL, 0, "deg",
     PC_SETTING_ACTION_NONE, "Tilt angle ignored around the neutral pose."},
    {PC_SETTING_SECTION_MOTION, "motion", "tilt_hysteresis", "Tilt hysteresis", "Tilt & camera",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, 0, PC_MOTION_MAX_TILT_HYSTERESIS, 1, "3", NULL, 0, "deg",
     PC_SETTING_ACTION_NONE, "Extra angle above the deadzone needed to engage, released at the deadzone."},
    {PC_SETTING_SECTION_MOTION, "motion", "invert_x", "Invert horizontal tilt", "Tilt & camera",
     PC_SETTING_KIND_BOOL, PC_SETTING_APPLY_LIVE, 0, 1, 1, "0", NULL, 0, "", PC_SETTING_ACTION_NONE,
     "Flip left/right tilt and camera direction."},
    {PC_SETTING_SECTION_MOTION, "motion", "invert_y", "Invert vertical tilt", "Tilt & camera",
     PC_SETTING_KIND_BOOL, PC_SETTING_APPLY_LIVE, 0, 1, 1, "0", NULL, 0, "", PC_SETTING_ACTION_NONE,
     "Flip up/down tilt direction."},
    {PC_SETTING_SECTION_MOTION, "motion", "smoothing_ms", "Smoothing", "Tilt & camera",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, 0, PC_MOTION_MAX_SMOOTHING_MS, 10, "60", NULL, 0, "ms",
     PC_SETTING_ACTION_NONE, "Low-pass filter time constant; 0 uses raw samples."},
    {PC_SETTING_SECTION_MOTION, "motion", "rotation_full_scale", "Rotation full scale", "Tilt & camera",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_MOTION_MIN_ROTATION_FULL_SCALE, PC_MOTION_MAX_ROTATION_FULL_SCALE,
     10, "120", NULL, 0, "deg/s", PC_SETTING_ACTION_NONE, "Rotation rate for full camera deflection."},
    {PC_SETTING_SECTION_MOTION, "motion", "camera_sensitivity", "Camera sensitivity", "Tilt & camera",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_MOTION_MIN_SENSITIVITY, PC_MOTION_MAX_SENSITIVITY, 5, "100", NULL, 0,
     "%", PC_SETTING_ACTION_NONE, "Multiplier for camera L1/R1 deflection."},
    {PC_SETTING_SECTION_MOTION, "motion", "camera_threshold", "Camera threshold", "Tilt & camera",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_MOTION_MIN_CAMERA_THRESHOLD, PC_MOTION_MAX_CAMERA_THRESHOLD, 5, "35",
     NULL, 0, "%", PC_SETTING_ACTION_NONE, "Percent of full scale needed to engage L1/R1."},
    {PC_SETTING_SECTION_MOTION, "motion", "camera_hysteresis", "Camera hysteresis", "Tilt & camera",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, 0, PC_MOTION_MAX_CAMERA_HYSTERESIS, 5, "10", NULL, 0, "%",
     PC_SETTING_ACTION_NONE, "Percentage points below the threshold at which L1/R1 releases."},
    {PC_SETTING_SECTION_MOTION, "motion", "camera_pulse", "Pulse camera", "Tilt & camera",
     PC_SETTING_KIND_BOOL, PC_SETTING_APPLY_LIVE, 0, 1, 1, "0", NULL, 0, "", PC_SETTING_ACTION_NONE,
     "Pulse L1/R1 at period/duty instead of holding continuously."},
    {PC_SETTING_SECTION_MOTION, "motion", "camera_pulse_period", "Camera pulse period", "Tilt & camera",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_MOTION_MIN_PULSE_PERIOD, PC_MOTION_MAX_PULSE_PERIOD, 1, "8", NULL, 0,
     "frames", PC_SETTING_ACTION_NONE, "Pulse-mode period in video frames."},
    {PC_SETTING_SECTION_MOTION, "motion", "camera_pulse_duty", "Camera pulse duty", "Tilt & camera",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_MOTION_MIN_PULSE_DUTY, PC_MOTION_MAX_PULSE_DUTY, 5, "50", NULL, 0,
     "%", PC_SETTING_ACTION_NONE, "Pulse-mode on-time within each period."},
    {PC_SETTING_SECTION_MOTION, "motion", "recenter_on_start", "Recenter on start", "Tilt & camera",
     PC_SETTING_KIND_BOOL, PC_SETTING_APPLY_LIVE, 0, 1, 1, "1", NULL, 0, "", PC_SETTING_ACTION_NONE,
     "Capture the first valid pose as the neutral baseline at launch/resume."},
    {PC_SETTING_SECTION_MOTION, "motion", "debug", "Motion debug log", "Debug",
     PC_SETTING_KIND_BOOL, PC_SETTING_APPLY_LIVE, 0, 1, 1, "0", NULL, 0, "", PC_SETTING_ACTION_NONE,
     "Log raw/calibrated motion samples to ios-last.log."},
    {PC_SETTING_SECTION_MOTION, "motion", "debug_interval", "Debug log interval", "Debug",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, 1, PC_MOTION_MAX_DEBUG_INTERVAL, 1, "30", NULL, 0, "frames",
     PC_SETTING_ACTION_NONE, "Frames between debug lines."},
    {PC_SETTING_SECTION_MOTION, "motion", "gesture_hold_ms", "Gesture hold time", "Gestures",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_MOTION_MIN_GESTURE_HOLD, PC_MOTION_MAX_GESTURE_HOLD, 10, "90", NULL, 0,
     "ms", PC_SETTING_ACTION_NONE, "How long a triggered gesture button stays pressed."},
    {PC_SETTING_SECTION_MOTION, "motion", "lift_button", "Lift button", "Gestures",
     PC_SETTING_KIND_ENUM, PC_SETTING_APPLY_LIVE, 0, 0, 0, "cross", motion_button_choices,
     N_OF(motion_button_choices), "", PC_SETTING_ACTION_NONE, "Button pressed when the phone is lifted (default Cross/jump)."},
    {PC_SETTING_SECTION_MOTION, "motion", "lift_threshold", "Lift threshold", "Gestures",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_MOTION_MIN_LIFT_THRESHOLD, PC_MOTION_MAX_GESTURE_THRESHOLD, 5, "35",
     NULL, 0, "0.01 g", PC_SETTING_ACTION_NONE, "Upward acceleration needed to trigger lift."},
    {PC_SETTING_SECTION_MOTION, "motion", "lift_confirm_frames", "Lift confirm frames", "Gestures",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, 1, PC_MOTION_MAX_LIFT_CONFIRM, 1, "2", NULL, 0, "frames",
     PC_SETTING_ACTION_NONE, "Consecutive frames above the lift threshold to trigger."},
    {PC_SETTING_SECTION_MOTION, "motion", "lift_cooldown_ms", "Lift cooldown", "Gestures",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_MOTION_MIN_GESTURE_COOLDOWN, PC_MOTION_MAX_GESTURE_COOLDOWN, 10,
     "350", NULL, 0, "ms", PC_SETTING_ACTION_NONE, "Minimum time between lift triggers."},
    {PC_SETTING_SECTION_MOTION, "motion", "shake_button", "Shake button", "Gestures",
     PC_SETTING_KIND_ENUM, PC_SETTING_APPLY_LIVE, 0, 0, 0, "none", motion_button_choices, N_OF(motion_button_choices),
     "", PC_SETTING_ACTION_NONE, "Optional button triggered by shaking the phone."},
    {PC_SETTING_SECTION_MOTION, "motion", "shake_threshold", "Shake threshold", "Gestures",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_MOTION_MIN_LIFT_THRESHOLD, PC_MOTION_MAX_GESTURE_THRESHOLD, 5, "60",
     NULL, 0, "0.01 g", PC_SETTING_ACTION_NONE, "Opposing acceleration peak needed to trigger shake."},
    {PC_SETTING_SECTION_MOTION, "motion", "shake_window_ms", "Shake window", "Gestures",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_MOTION_MIN_SHAKE_WINDOW, PC_MOTION_MAX_SHAKE_WINDOW, 10, "180", NULL,
     0, "ms", PC_SETTING_ACTION_NONE, "Time window in which the reverse shake peak must appear."},
    {PC_SETTING_SECTION_MOTION, "motion", "shake_cooldown_ms", "Shake cooldown", "Gestures",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_MOTION_MIN_GESTURE_COOLDOWN, PC_MOTION_MAX_GESTURE_COOLDOWN, 10,
     "400", NULL, 0, "ms", PC_SETTING_ACTION_NONE, "Minimum time between shake triggers."},
    {PC_SETTING_SECTION_MOTION, "motion", "twist_button", "Twist button", "Gestures",
     PC_SETTING_KIND_ENUM, PC_SETTING_APPLY_LIVE, 0, 0, 0, "none", motion_button_choices, N_OF(motion_button_choices),
     "", PC_SETTING_ACTION_NONE, "Optional button triggered by twisting the phone."},
    {PC_SETTING_SECTION_MOTION, "motion", "twist_threshold", "Twist threshold", "Gestures",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_MOTION_MIN_TWIST_THRESHOLD, PC_MOTION_MAX_TWIST_THRESHOLD, 5, "90",
     NULL, 0, "deg", PC_SETTING_ACTION_NONE, "Accumulated twist angle needed to trigger."},
    {PC_SETTING_SECTION_MOTION, "motion", "twist_cooldown_ms", "Twist cooldown", "Gestures",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_MOTION_MIN_GESTURE_COOLDOWN, PC_MOTION_MAX_GESTURE_COOLDOWN, 10,
     "400", NULL, 0, "ms", PC_SETTING_ACTION_NONE, "Minimum time between twist triggers."},
    {PC_SETTING_SECTION_MOTION, "motion", "flick_button", "Flick button", "Gestures",
     PC_SETTING_KIND_ENUM, PC_SETTING_APPLY_LIVE, 0, 0, 0, "none", motion_button_choices, N_OF(motion_button_choices),
     "", PC_SETTING_ACTION_NONE, "Optional button triggered by a fast tilt flick."},
    {PC_SETTING_SECTION_MOTION, "motion", "flick_threshold", "Flick threshold", "Gestures",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_MOTION_MIN_FLICK_THRESHOLD, PC_MOTION_MAX_FLICK_THRESHOLD, 10, "180",
     NULL, 0, "deg/s", PC_SETTING_ACTION_NONE, "Tilt rotation rate needed to trigger flick."},
    {PC_SETTING_SECTION_MOTION, "motion", "flick_cooldown_ms", "Flick cooldown", "Gestures",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, PC_MOTION_MIN_GESTURE_COOLDOWN, PC_MOTION_MAX_GESTURE_COOLDOWN, 10,
     "300", NULL, 0, "ms", PC_SETTING_ACTION_NONE, "Minimum time between flick triggers."},
    {PC_SETTING_SECTION_MOTION, "", "recenter", "Recenter motion", "Tilt & camera",
     PC_SETTING_KIND_ACTION, PC_SETTING_APPLY_LIVE, 0, 0, 0, "", NULL, 0, "", PC_SETTING_ACTION_RECENTER_MOTION,
     "Capture the current phone pose as the neutral tilt baseline."},

    /* ---- Display / Renderer ---- */
    {PC_SETTING_SECTION_DISPLAY, "game", "scale", "Window scale", "Window",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_RESTART, 1, 8, 1, "2", NULL, 0, "x", PC_SETTING_ACTION_NONE,
     "Initial window scale of the 320x240 picture (restart required)."},
    {PC_SETTING_SECTION_DISPLAY, "game", "fullscreen", "Fullscreen", "Window",
     PC_SETTING_KIND_BOOL, PC_SETTING_APPLY_RESTART, 0, 1, 1, "false", NULL, 0, "", PC_SETTING_ACTION_NONE,
     "Open the player window fullscreen (restart required)."},
    {PC_SETTING_SECTION_DISPLAY, "display", "monitor", "Monitor", "Window",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_RESTART, 0, 0, 1, "0", NULL, 0, "", PC_SETTING_ACTION_NONE,
     "Display index for fullscreen/window placement; 0 is primary."},
    {PC_SETTING_SECTION_DISPLAY, "display", "filter", "Texture filter", "Renderer",
     PC_SETTING_KIND_ENUM, PC_SETTING_APPLY_RESTART, 0, 0, 0, "nearest", filter_choices, N_OF(filter_choices), "",
     PC_SETTING_ACTION_NONE, "Nearest keeps crisp pixels; linear smooths scaling."},
    {PC_SETTING_SECTION_DISPLAY, "display", "fit", "Picture fit", "Renderer",
     PC_SETTING_KIND_ENUM, PC_SETTING_APPLY_RESTART, 0, 0, 0, "4:3", fit_choices, N_OF(fit_choices), "",
     PC_SETTING_ACTION_NONE, "Aspect fit (4:3), integer scaling, or stretch to the window."},
    {PC_SETTING_SECTION_DISPLAY, "display", "renderer", "SDL renderer", "Renderer",
     PC_SETTING_KIND_ENUM, PC_SETTING_APPLY_RESTART, 0, 0, 0, "auto", renderer_choices, N_OF(renderer_choices), "",
     PC_SETTING_ACTION_NONE, "SDL_Renderer driver: auto or software."},
    {PC_SETTING_SECTION_DISPLAY, "display", "presenter", "Presenter", "Renderer",
     PC_SETTING_KIND_ENUM, PC_SETTING_APPLY_RESTART, 0, 0, 0, "auto", presenter_choices, N_OF(presenter_choices), "",
     PC_SETTING_ACTION_NONE, "Presentation path: auto, SDL renderer, or Metal presenter."},
    {PC_SETTING_SECTION_DISPLAY, "display", "gpu_renderer", "GPU renderer", "Renderer",
     PC_SETTING_KIND_ENUM, PC_SETTING_APPLY_RESTART, 0, 0, 0, "soft", gpu_renderer_choices, N_OF(gpu_renderer_choices),
     "", PC_SETTING_ACTION_NONE, "Software GPU (authoritative) or R1 Metal GPU with scaled VRAM."},
    {PC_SETTING_SECTION_DISPLAY, "display", "gpu_scale", "GPU VRAM scale", "Renderer",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_RESTART, 0, 8, 1, "0", NULL, 0, "x", PC_SETTING_ACTION_NONE,
     "R1 Metal VRAM scale 1..8; 0 uses the device policy default."},
    {PC_SETTING_SECTION_DISPLAY, "display", "upscaler", "Upscaler", "Upscaling & flicker",
     PC_SETTING_KIND_ENUM, PC_SETTING_APPLY_RESTART, 0, 0, 0, "off", upscaler_choices, N_OF(upscaler_choices), "",
     PC_SETTING_ACTION_NONE, "Off, FSR 1, MetalFX Spatial or MetalFX Temporal."},
    {PC_SETTING_SECTION_DISPLAY, "display", "upscale_quality", "Upscale quality", "Upscaling & flicker",
     PC_SETTING_KIND_ENUM, PC_SETTING_APPLY_RESTART, 0, 0, 0, "quality", upscale_quality_choices,
     N_OF(upscale_quality_choices), "", PC_SETTING_ACTION_NONE, "Internal render quality for MetalFX upscaling."},
    {PC_SETTING_SECTION_DISPLAY, "display", "fix_flicker", "Flicker fix", "Upscaling & flicker",
     PC_SETTING_KIND_ENUM, PC_SETTING_APPLY_RESTART, 0, 0, 0, "off", fix_flicker_choices, N_OF(fix_flicker_choices), "",
     PC_SETTING_ACTION_NONE, "Off, on (F1+F2), F1 near-plane clipping, or F2 depth-tested opaque 3D."},

    /* ---- Audio ---- */
    {PC_SETTING_SECTION_AUDIO, "audio", "volume", "Volume", "Output",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_LIVE, 0, 100, 5, "100", NULL, 0, "%", PC_SETTING_ACTION_NONE,
     "Speaker/headphone output level."},
    {PC_SETTING_SECTION_AUDIO, "audio", "mute", "Mute", "Output",
     PC_SETTING_KIND_BOOL, PC_SETTING_APPLY_LIVE, 0, 1, 1, "0", NULL, 0, "", PC_SETTING_ACTION_NONE,
     "Silence game and CD audio without changing the volume value."},
    {PC_SETTING_SECTION_AUDIO, "game", "audio_latency", "Audio latency", "Output",
     PC_SETTING_KIND_INT, PC_SETTING_APPLY_RESTART, 20, 180, 1, "0", NULL, 0, "ms", PC_SETTING_ACTION_NONE,
     "Audio target latency; 0 uses the audio backend default (restart required)."},

    /* ---- Disc Image / About / Logs ---- */
    {PC_SETTING_SECTION_SYSTEM, "launcher", "skip", "Skip launcher on startup", "Launcher",
     PC_SETTING_KIND_BOOL, PC_SETTING_APPLY_RESTART, 0, 1, 1, "0", NULL, 0, "", PC_SETTING_ACTION_NONE,
     "Desktop: start the game directly without showing the launcher."},
    {PC_SETTING_SECTION_SYSTEM, "", "replace_disc", "Replace Disc Image…", "Disc image",
     PC_SETTING_KIND_ACTION, PC_SETTING_APPLY_RESTART, 0, 0, 0, "", NULL, 0, "", PC_SETTING_ACTION_REPLACE_DISC,
     "Import a different CHD/CUE+BIN disc image; the new image applies on the next launch."},
};

int pc_settings_section_count(void) {
    return PC_SETTING_SECTION_COUNT;
}

const PcSettingSectionDescriptor *pc_settings_section(int section) {
    return section >= 0 && section < PC_SETTING_SECTION_COUNT ? &sections[section] : NULL;
}

int pc_settings_count(void) {
    return (int)(sizeof(settings) / sizeof(settings[0]));
}

const PcSettingDescriptor *pc_settings_at(int index) {
    return index >= 0 && index < pc_settings_count() ? &settings[index] : NULL;
}

int pc_settings_find(const char *ini_section, const char *key) {
    int i;

    if (key == NULL) return -1;
    if (ini_section == NULL) ini_section = "";
    for (i = 0; i < pc_settings_count(); i++) {
        if (settings[i].kind == PC_SETTING_KIND_ACTION) {
            if (ini_section[0] == 0 && strcmp(settings[i].key, key) == 0) return i;
            continue;
        }
        if (strcmp(settings[i].ini_section, ini_section) == 0 && strcmp(settings[i].key, key) == 0) return i;
    }
    return -1;
}

int pc_settings_action_index(int action) {
    int i;

    if (action == PC_SETTING_ACTION_NONE) return -1;
    for (i = 0; i < pc_settings_count(); i++) {
        if (settings[i].kind == PC_SETTING_KIND_ACTION && settings[i].action == (PcSettingAction)action) return i;
    }
    return -1;
}

const PcSettingDescriptor *pc_settings_find_action(int action) {
    int index = pc_settings_action_index(action);
    return index >= 0 ? &settings[index] : NULL;
}

int pc_settings_get(const PcUserConfig *config, int index, char *out, size_t size) {
    const PcSettingDescriptor *d = pc_settings_at(index);

    if (config == NULL || d == NULL || d->kind == PC_SETTING_KIND_ACTION) return -1;
    return pc_user_config_get_option(config, d->ini_section, d->key, out, size);
}

/* The touch/motion config APIs are the reusable validators for those sections; check a value through them too so a
 * registry entry can never accept something the runtime mapper rejects. */
static int touch_motion_accepts(const PcUserConfig *config, const PcSettingDescriptor *d, const char *value) {
    if (d->section == PC_SETTING_SECTION_TOUCH) {
        PcTouchConfig tc = pc_settings_touch_config(config);
        return pc_touch_config_set_option(&tc, d->key, value);
    }
    if (d->section == PC_SETTING_SECTION_MOTION) {
        PcMotionConfig mc = pc_settings_motion_config(config);
        return pc_motion_config_set_option(&mc, d->key, value);
    }
    return 1;
}

int pc_settings_set(PcUserConfig *config, int index, const char *value) {
    const PcSettingDescriptor *d = pc_settings_at(index);
    PcUserConfig next;

    if (config == NULL || value == NULL || d == NULL || d->kind == PC_SETTING_KIND_ACTION) return -1;
    next = *config;
    if (pc_user_config_set_option(&next, d->ini_section, d->key, value) != 0) return -1;
    if (!touch_motion_accepts(&next, d, value)) return -1;
    *config = next;
    return 0;
}

int pc_settings_reset(PcUserConfig *config, int index) {
    const PcSettingDescriptor *d = pc_settings_at(index);
    PcUserConfig defaults;
    char value[128];

    if (config == NULL || d == NULL || d->kind == PC_SETTING_KIND_ACTION) return -1;
    pc_user_config_init(&defaults);
    if (pc_user_config_get_option(&defaults, d->ini_section, d->key, value, sizeof(value)) != 0) return -1;
    return pc_settings_set(config, index, value);
}

int pc_settings_reset_section(PcUserConfig *config, int section) {
    int i, rc = 0;

    if (config == NULL || section < 0 || section >= PC_SETTING_SECTION_COUNT) return -1;
    for (i = 0; i < pc_settings_count(); i++) {
        if (settings[i].section == section && settings[i].kind != PC_SETTING_KIND_ACTION &&
            pc_settings_reset(config, i) != 0) {
            rc = -1;
        }
    }
    return rc;
}

void pc_settings_reset_all(PcUserConfig *config) {
    int i;

    if (config == NULL) return;
    for (i = 0; i < pc_settings_count(); i++) {
        if (settings[i].kind != PC_SETTING_KIND_ACTION) (void)pc_settings_reset(config, i);
    }
}

int pc_settings_valid(const PcUserConfig *config, char *err, size_t size) {
    int i;

    if (config == NULL) {
        if (err != NULL && size != 0) snprintf(err, size, "no configuration");
        return -1;
    }
    for (i = 0; i < pc_settings_count(); i++) {
        const PcSettingDescriptor *d = &settings[i];
        char value[256];
        PcUserConfig check;

        if (d->kind == PC_SETTING_KIND_ACTION) continue;
        pc_user_config_init(&check);
        if (pc_settings_get(config, i, value, sizeof(value)) != 0 ||
            pc_settings_set(&check, i, value) != 0) {
            if (err != NULL && size != 0) {
                snprintf(err, size, "%s.%s: invalid value", d->ini_section, d->key);
            }
            return -1;
        }
    }
    return 0;
}

int pc_settings_load(const char *path, PcUserConfig *config, char *err, size_t size) {
    if (path == NULL || config == NULL) {
        if (err != NULL && size != 0) snprintf(err, size, "invalid settings path");
        return -1;
    }
    return pc_user_config_load(path, config, NULL, err, size);
}

int pc_settings_save(const char *path, const PcUserConfig *config, char *err, size_t size) {
    if (path == NULL || config == NULL) {
        if (err != NULL && size != 0) snprintf(err, size, "invalid settings path");
        return -1;
    }
    return pc_user_config_save(path, config, err, size);
}

int pc_settings_is_live(int index) {
    const PcSettingDescriptor *d = pc_settings_at(index);
    return d != NULL && d->apply == PC_SETTING_APPLY_LIVE;
}

int pc_settings_is_restart(int index) {
    const PcSettingDescriptor *d = pc_settings_at(index);
    return d != NULL && d->apply == PC_SETTING_APPLY_RESTART;
}

PcTouchConfig pc_settings_touch_config(const PcUserConfig *config) {
    PcTouchConfig tc;

    pc_touch_config_init(&tc);
    if (config != NULL) {
        tc.enabled = config->touch_enabled;
        tc.layout = pc_touch_layout_parse(config->touch_layout);
        tc.lefty = config->touch_lefty;
        tc.camera_drag = config->touch_camera_drag;
        tc.haptic = config->touch_haptic;
        tc.opacity = config->touch_opacity;
        tc.scale = config->touch_scale;
        tc.deadzone = config->touch_deadzone;
        tc.rotary_gain = config->touch_rotary_gain;
        tc.rotary_threshold = config->touch_rotary_threshold;
        tc.rotary_hysteresis = config->touch_rotary_hysteresis;
        tc.rotary_deadzone = config->touch_rotary_deadzone;
        tc.rotary_activation = config->touch_rotary_activation;
        tc.rotary_invert = config->touch_rotary_invert;
        tc.rotary_camera = pc_touch_camera_mode_parse(config->touch_rotary_camera);
        tc.rotary_pulse_period = config->touch_rotary_pulse_period;
        tc.rotary_pulse_duty = config->touch_rotary_pulse_duty;
    }
    pc_touch_config_clamp(&tc);
    return tc;
}

PcMotionConfig pc_settings_motion_config(const PcUserConfig *config) {
    PcMotionConfig mc;

    pc_motion_config_init(&mc);
    if (config != NULL) {
        int bit;

        mc.enabled = config->motion_enabled;
        mc.mode = pc_motion_mode_parse(config->motion_mode);
        mc.camera_source = pc_motion_camera_source_parse(config->motion_camera_source);
        mc.tilt_sensitivity = config->motion_tilt_sensitivity;
        mc.tilt_full_scale = config->motion_tilt_full_scale;
        mc.tilt_deadzone = config->motion_tilt_deadzone;
        mc.tilt_hysteresis = config->motion_tilt_hysteresis;
        mc.invert_x = config->motion_invert_x;
        mc.invert_y = config->motion_invert_y;
        mc.smoothing_ms = config->motion_smoothing_ms;
        mc.rotation_full_scale = config->motion_rotation_full_scale;
        mc.camera_sensitivity = config->motion_camera_sensitivity;
        mc.camera_threshold = config->motion_camera_threshold;
        mc.camera_hysteresis = config->motion_camera_hysteresis;
        mc.camera_pulse = config->motion_camera_pulse;
        mc.camera_pulse_period = config->motion_camera_pulse_period;
        mc.camera_pulse_duty = config->motion_camera_pulse_duty;
        mc.recenter_on_start = config->motion_recenter_on_start;
        mc.debug = config->motion_debug;
        mc.debug_interval = config->motion_debug_interval;
        mc.gesture_hold_ms = config->motion_gesture_hold_ms;
        bit = pc_motion_button_parse(config->motion_lift_button);
        mc.lift_button = bit > 0 ? bit : 0;
        bit = pc_motion_button_parse(config->motion_shake_button);
        mc.shake_button = bit > 0 ? bit : 0;
        bit = pc_motion_button_parse(config->motion_twist_button);
        mc.twist_button = bit > 0 ? bit : 0;
        bit = pc_motion_button_parse(config->motion_flick_button);
        mc.flick_button = bit > 0 ? bit : 0;
        mc.lift_threshold = config->motion_lift_threshold;
        mc.lift_confirm_frames = config->motion_lift_confirm_frames;
        mc.lift_cooldown_ms = config->motion_lift_cooldown_ms;
        mc.shake_threshold = config->motion_shake_threshold;
        mc.shake_window_ms = config->motion_shake_window_ms;
        mc.shake_cooldown_ms = config->motion_shake_cooldown_ms;
        mc.twist_threshold = config->motion_twist_threshold;
        mc.twist_cooldown_ms = config->motion_twist_cooldown_ms;
        mc.flick_threshold = config->motion_flick_threshold;
        mc.flick_cooldown_ms = config->motion_flick_cooldown_ms;
    }
    pc_motion_config_clamp(&mc);
    return mc;
}

int pc_settings_apply(const PcUserConfig *config, int index, const PcSettingsApplyOps *ops,
                      PcSettingsApplyResult *result) {
    const PcSettingDescriptor *d;
    PcSettingsApplyResult local = {0, 0, -1, index};
    int rc = 0;

    if (result != NULL) *result = local;
    if (config == NULL) return -1;
    if (index < 0) return pc_settings_apply_all(config, ops, result);
    d = pc_settings_at(index);
    if (d == NULL) return -1;
    local.section = d->section;
    if (d->kind == PC_SETTING_KIND_ACTION) {
        if (result != NULL) *result = local;
        return 0;
    }
    if (d->apply == PC_SETTING_APPLY_RESTART) {
        local.restart_required = 1;
        if (result != NULL) *result = local;
        return 0;
    }
    switch (d->section) {
        case PC_SETTING_SECTION_TOUCH:
            if (ops != NULL && ops->apply_touch != NULL) {
                PcTouchConfig tc = pc_settings_touch_config(config);
                rc = ops->apply_touch(ops->user, &tc);
                if (rc == 0) local.applied = 1;
            }
            break;
        case PC_SETTING_SECTION_MOTION:
            if (ops != NULL && ops->apply_motion != NULL) {
                PcMotionConfig mc = pc_settings_motion_config(config);
                rc = ops->apply_motion(ops->user, &mc);
                if (rc == 0) local.applied = 1;
            }
            break;
        case PC_SETTING_SECTION_AUDIO:
            if (ops != NULL && ops->apply_audio != NULL) {
                rc = ops->apply_audio(ops->user, config->volume, config->mute);
                if (rc == 0) local.applied = 1;
            }
            break;
        default:
            break;
    }
    if (result != NULL) *result = local;
    return rc;
}

int pc_settings_apply_all(const PcUserConfig *config, const PcSettingsApplyOps *ops,
                          PcSettingsApplyResult *result) {
    PcSettingsApplyResult local = {0, 0, -1, -1};
    int rc = 0;

    if (result != NULL) *result = local;
    if (config == NULL) return -1;
    if (ops != NULL) {
        if (ops->apply_touch != NULL) {
            PcTouchConfig tc = pc_settings_touch_config(config);
            if (ops->apply_touch(ops->user, &tc) != 0) rc = -1;
            else local.applied = 1;
        }
        if (ops->apply_motion != NULL) {
            PcMotionConfig mc = pc_settings_motion_config(config);
            if (ops->apply_motion(ops->user, &mc) != 0) rc = -1;
            else local.applied = 1;
        }
        if (ops->apply_audio != NULL) {
            if (ops->apply_audio(ops->user, config->volume, config->mute) != 0) rc = -1;
            else local.applied = 1;
        }
    }
    if (result != NULL) *result = local;
    return rc;
}
