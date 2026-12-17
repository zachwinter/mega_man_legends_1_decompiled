#ifndef PC_PAD_SDL_H
#define PC_PAD_SDL_H

#include "pad.h"
#include "pad_defaults.h"
#include "../runtime/touch_pad.h"
#include "../runtime/motion_pad.h"

#ifdef __cplusplus
extern "C" {
#endif

#include <SDL3/SDL.h>

/* Keyboard and gamepad input for the pad core (docs/pc-port.md, "Clock and pad"): SDL3 events and gamepad state become the 16-bit
 * button mask of src/pc/runtime/pad.h. The frontend owns the event loop: it calls SDL_PollEvent and hands every event to
 * pc_pad_sdl_handle_event; the core asks pc_pad_sdl_mask() at each vblank (pc_pad_sdl_init installs it as the pad source).
 * SDL must have been initialised with SDL_INIT_GAMEPAD (which brings in the events subsystem). Digital pad only (id 0x41):
 * no analog values, no rumble, no DualShock mode. One mapping table per kind lives in pad_sdl.c.
 *
 * Mapping (an [A] choice, psx-spx has none; the table in the doc):
 *   keyboard: arrows = D-pad, Z X A S = CROSS CIRCLE SQUARE TRIANGLE, Q W = L1 R1, 1 2 = L2 R2, Enter = START, Right Shift = SELECT
 *   gamepad: SOUTH/EAST/WEST/NORTH = CROSS/CIRCLE/SQUARE/TRIANGLE, shoulders = L1/R1, BACK/START = SELECT/START, D-pad = D-pad,
 *            stick clicks = L3/R3, triggers = L2/R2 above 50 %, left stick as a second D-pad past the dead zone. */

/* [A] a trigger counts as pressed from this SDL axis value on (the axis runs 0..32767: this is 50.0015 %, "more than half") and
 * the left stick counts as a direction from this distance from the centre on (the dead zone is below it) */
#define PC_PAD_SDL_TRIGGER_MIN 16384
#define PC_PAD_SDL_STICK_MIN 16384
/* gamepads opened at once; their buttons are ORed (any pad drives port 1) */
#define PC_PAD_SDL_MAX_GAMEPADS 4

/* Test-only admission filter. By default (NULL) every gamepad SDL reports is opened, at init and when one is plugged in. A program that
 * must not depend on what is attached to the machine (src/pc/padinput/padinput.c: the headless input test) installs a filter before
 * pc_pad_sdl_init: it is asked once for each gamepad (init's enumeration and every SDL_EVENT_GAMEPAD_ADDED) and a device it refuses is
 * never opened. The game's front end never sets one. The filter stays until it is set again (pc_pad_sdl_quit leaves it). */
typedef bool (*PcPadSdlAdmit)(SDL_JoystickID id, void *user);
void pc_pad_sdl_set_admit_filter(PcPadSdlAdmit admit, void *user);

/* Replace one PS1 button's sources before init. SDL scancode names, SDL button names, left_trigger/right_trigger, or none.
 * Escape and F11 belong to the window. Invalid values return -1 and leave the mapping alone. */
int pc_pad_sdl_bind(int gamepad, u16 bit, const char *name);

/* Opens the gamepads that are present (those the filter admits), clears the keyboard state, installs pc_pad_sdl_mask as the pad core's source. 0, or -1. */
int pc_pad_sdl_init(void);
/* Closes the gamepads and removes the source. */
void pc_pad_sdl_quit(void);
/* Takes keyboard events (SDL_EVENT_KEY_DOWN/UP), gamepad hot-plug (SDL_EVENT_GAMEPAD_ADDED/REMOVED) and window focus loss (releases every key);
 * any other event is ignored. */
void pc_pad_sdl_handle_event(const SDL_Event *event);
/* The mask now: the held keys ORed with every open gamepad's current state (SDL's state as of its last update). */
u16 pc_pad_sdl_mask(void);
/* The gamepads open now. */
int pc_pad_sdl_gamepad_count(void);

/* On-screen touch controls (issue #29): the touch layout/hit map is the pure-C layer of touch_pad.h; these calls wire
 * its mask into pc_pad_sdl_mask (ORed with keyboard/gamepad), feed SDL finger events, and keep the viewport/safe area
 * current. The native UIKit overlay draws the same layout. */
void pc_pad_sdl_set_touch_config(const PcTouchConfig *config);
/* Window size and safe-area insets in points (left/top/right/bottom from the window edges). Recomputes the layout and
 * releases held touches when the geometry changes. */
void pc_pad_sdl_touch_set_viewport(int width, int height, int safe_left, int safe_top, int safe_right, int safe_bottom);
void pc_pad_sdl_touch_release_all(void);
/* Releases every held keyboard key, touch and order-independent gamepad state (focus loss, app pause/resume). */
void pc_pad_sdl_release_all(void);
int pc_pad_sdl_touch_enabled(void);
/* Copies the current touch config/layout/snapshot for drawing or diagnostics; 1 when an enabled layout exists. */
int pc_pad_sdl_touch_state(PcTouchConfig *config, PcTouchLayout *layout, PcTouchSnapshot *snapshot);
/* 1 once after touch state or geometry changed since the last call (overlay redraw). */
int pc_pad_sdl_touch_take_dirty(void);
/* 1 when a new touch button/direction/camera direction engaged since the last call (haptic feedback). */
int pc_pad_sdl_touch_take_press_edge(void);
/* Advance the touch pad's deterministic frame clock one video pump (rotary pulse duty cadence). */
void pc_pad_sdl_touch_tick(void);
/* Test hook: a comma/semicolon-separated list of FRAME:down|move|up|cancel:ID[:X:Y] events in normalized
 * window coordinates, fired one pump per call to pc_pad_sdl_touch_script_tick. Returns 0 (empty or valid), -1 on a
 * malformed script. */
int pc_pad_sdl_touch_script_load(const char *spec);
void pc_pad_sdl_touch_script_tick(void);

/* Native motion controls (issue #33): the pure-C mapper in motion_pad.h is fed calibrated CoreMotion samples by
 * video.c on iOS (or directly by tests) and its mask is ORed with keyboard, gamepad and touch. Disabled by default.
 * pc_pad_sdl_motion_update advances one pump/frame with sample (NULL/invalid clears held motion outputs); recenter
 * captures a new neutral pose; the haptic edge reports a newly engaged motion button/camera direction. */
void pc_pad_sdl_set_motion_config(const PcMotionConfig *config);
void pc_pad_sdl_motion_recenter(void);
void pc_pad_sdl_motion_release_all(void);
uint16_t pc_pad_sdl_motion_update(const PcMotionSample *sample, float dt);
int pc_pad_sdl_motion_enabled(void);
int pc_pad_sdl_motion_state(PcMotionConfig *config, PcMotionSnapshot *snapshot);
int pc_pad_sdl_motion_take_haptic_edge(void);

#ifdef __cplusplus
}
#endif

#endif /* PC_PAD_SDL_H */
