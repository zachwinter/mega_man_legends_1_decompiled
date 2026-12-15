#ifndef PC_RUNTIME_TOUCH_PAD_H
#define PC_RUNTIME_TOUCH_PAD_H

/* Touch controls overlay mapping (issue #29): pure C, no SDL or platform headers. The layout is computed in the
 * window's normalized coordinates (0..1, origin top-left) from the window size and safe-area insets so hit testing and
 * native overlay drawing share one geometry. Each touch finger is captured by the control it starts on; a finger on
 * the virtual d-pad/analog keeps steering while it moves, a face/shoulder/start/select button stays with its own
 * finger and releases when slid far off, and optional camera dragging turns horizontal drags on empty screen area
 * into L1/R1 (the game's camera turn). The mask uses the PS1 pad bits of pad.h. */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PC_TOUCH_MAX_FINGERS 10
#define PC_TOUCH_MIN_OPACITY 15
#define PC_TOUCH_MAX_OPACITY 100
#define PC_TOUCH_MIN_SCALE 50
#define PC_TOUCH_MAX_SCALE 150
#define PC_TOUCH_MAX_DEADZONE 50
#define PC_TOUCH_LAYOUT_NAME_MAX 16

typedef enum {
    PC_TOUCH_LAYOUT_DPAD = 0,
    PC_TOUCH_LAYOUT_ANALOG = 1
} PcTouchLayoutMode;

typedef enum {
    PC_TOUCH_TARGET_NONE = 0,
    PC_TOUCH_TARGET_DPAD,
    PC_TOUCH_TARGET_ANALOG,
    PC_TOUCH_TARGET_CROSS,
    PC_TOUCH_TARGET_CIRCLE,
    PC_TOUCH_TARGET_SQUARE,
    PC_TOUCH_TARGET_TRIANGLE,
    PC_TOUCH_TARGET_L1,
    PC_TOUCH_TARGET_L2,
    PC_TOUCH_TARGET_R1,
    PC_TOUCH_TARGET_R2,
    PC_TOUCH_TARGET_START,
    PC_TOUCH_TARGET_SELECT,
    PC_TOUCH_TARGET_CAMERA,
    PC_TOUCH_TARGET_COUNT
} PcTouchTarget;

#define PC_TOUCH_TARGET_BIT(target) (1u << (unsigned)(target))

typedef struct {
    int enabled;      /* touch controls enabled */
    int layout;       /* PcTouchLayoutMode */
    int lefty;        /* swap the movement and face-button sides */
    int camera_drag;  /* horizontal drag on empty screen area maps to L1/R1 */
    int haptic;       /* light haptic feedback on new button presses */
    int opacity;      /* percent, PC_TOUCH_MIN_OPACITY..PC_TOUCH_MAX_OPACITY */
    int scale;        /* percent, PC_TOUCH_MIN_SCALE..PC_TOUCH_MAX_SCALE */
    int deadzone;     /* percent of the movement control radius, 0..PC_TOUCH_MAX_DEADZONE */
} PcTouchConfig;

typedef struct {
    float cx, cy;     /* normalized center */
    float rx, ry;     /* normalized half extents (physical circle in a non-square window) */
    int present;      /* this target exists in the current layout */
} PcTouchRegion;

typedef struct {
    PcTouchConfig config;
    float view_w, view_h;
    float safe_x0, safe_y0, safe_x1, safe_y1; /* normalized safe-area rectangle */
    float drag_threshold;                      /* camera drag distance in points */
    PcTouchRegion region[PC_TOUCH_TARGET_COUNT];
} PcTouchLayout;

typedef struct {
    uint64_t id;
    float x, y;        /* current normalized position */
    float start_x, start_y;
    uint16_t bits;     /* PS1 pad bits this finger currently contributes */
    int target;        /* PcTouchTarget */
    int active;
} PcTouchFinger;

typedef struct {
    PcTouchConfig config;
    PcTouchLayout layout;
    int layout_valid;
    PcTouchFinger fingers[PC_TOUCH_MAX_FINGERS];
    uint16_t mask;
    uint16_t press_edges;
    uint16_t release_edges;
} PcTouchPad;

typedef struct {
    uint16_t mask;
    uint32_t active_targets; /* PC_TOUCH_TARGET_BIT of targets with a finger on them */
    float stick_x, stick_y;  /* latest movement control vector, -1..1 (screen coordinates) */
    int finger_count;
} PcTouchSnapshot;

/* Defaults: enabled, d-pad layout, 55 % opacity, 100 % scale, 20 % deadzone, right-handed, no camera drag, haptic on. */
void pc_touch_config_init(PcTouchConfig *config);
/* Clamp every field into its valid range and unknown layout values to d-pad. Safe on NULL. */
void pc_touch_config_clamp(PcTouchConfig *config);
const char *pc_touch_layout_name(int layout);
int pc_touch_layout_parse(const char *text);

/* Compute the normalized control layout inside the window's safe area (all sizes in points; insets from the window
 * edges). Handles tiny windows and over-large insets by shrinking/ignoring them rather than producing regions outside
 * the screen. Safe on NULL out; a disabled config still gets a layout so the overlay can be re-enabled in place. */
void pc_touch_layout_compute(const PcTouchConfig *config, float width, float height,
                             float safe_left, float safe_top, float safe_right, float safe_bottom,
                             PcTouchLayout *out);
/* Target under a normalized point, or PC_TOUCH_TARGET_NONE (disabled layouts and points outside all controls). */
int pc_touch_hit_test(const PcTouchLayout *layout, float x, float y);
/* Whether a normalized point lies in a target's region with radius scale (1.0 is the exact region). */
int pc_touch_point_in_region(const PcTouchLayout *layout, int target, float x, float y, float tolerance);

void pc_touch_pad_init(PcTouchPad *pad, const PcTouchConfig *config);
void pc_touch_pad_set_layout(PcTouchPad *pad, const PcTouchLayout *layout);
void pc_touch_pad_finger_down(PcTouchPad *pad, uint64_t id, float x, float y);
void pc_touch_pad_finger_motion(PcTouchPad *pad, uint64_t id, float x, float y);
void pc_touch_pad_finger_up(PcTouchPad *pad, uint64_t id);
void pc_touch_pad_finger_cancel(PcTouchPad *pad, uint64_t id);
/* Releases every finger (app pause/resume, focus loss, layout change): the mask becomes 0 with release edges. */
void pc_touch_pad_release_all(PcTouchPad *pad);
uint16_t pc_touch_pad_mask(const PcTouchPad *pad);
/* Newly pressed bits since the last call (for haptic feedback), consumed by the call. */
uint16_t pc_touch_pad_take_press_edges(PcTouchPad *pad);
int pc_touch_pad_finger_count(const PcTouchPad *pad);
void pc_touch_pad_snapshot(const PcTouchPad *pad, PcTouchSnapshot *out);

#ifdef __cplusplus
}
#endif

#endif /* PC_RUNTIME_TOUCH_PAD_H */
