#ifndef PC_VIDEO_H
#define PC_VIDEO_H

#include "common.h"
#include "ps1ptr.h"
#include "../game/user_config.h"
#include "../runtime/touch_pad.h"
#include "../runtime/motion_pad.h"
#include "../gpu/presenter.h"
#include "../gpu/display.h"
#include "../gpu/temporal.h"

#include <stddef.h>
#include <stdint.h>

/* The SDL3 window of the native port (docs/pc-port.md, "Video"): a streaming texture showing one RGB picture, and the event pump that
 * feeds the keyboard and gamepad to the pad core (pad_sdl.h) and notices that the window was closed. No SDL type in this header: the
 * program that does not open a window never links SDL's video. Opening it (SDL_Init with video and gamepad) is the only place the
 * port starts SDL's video; a headless run never calls it. */

typedef struct PcVideo PcVideo;

/* Lifecycle event callback (issue #26): receives a PcAppEvent value (int) mapped by video.c from SDL's application
 * events. Installed by the front end; called synchronously from SDL's event watcher. */
typedef void (*PcVideoLifecycleFn)(int app_event, void *user);

/* Opt-in measurements; present_ns is sampled immediately after SDL_RenderPresent (or the Metal commit/schedule);
 * draw_ns excludes the pacing wait. */
typedef struct {
    uint64_t present_ns, draw_ns, wait_ns;
    u32 reanchors;
} PcVideoTiming;
NATIVE_ONLY(PcVideoTiming);
void pc_video_measure(PcVideo *v);
PcVideoTiming pc_video_timing(const PcVideo *v);

/* Opens the window (`scale` times the PS1's 320x240 as its first size, 1..8; resizable, the picture letterboxed with nearest-neighbour
 * scaling) and the pad input. `pace`: pc_video_present uses absolute 60 Hz deadlines (the PS1's frame rate:
 * a real-time window) and a 15 ms estimated completion gap. A present that completes over two fields after its
 * deadline re-anchors the schedule one field from completion (counted); 0 for unpaced tests.
 * NULL with a message in err (SDL's own) when SDL, the window or the renderer cannot start. */
PcVideo *pc_video_open(int scale, int pace, char *err, size_t err_size);
PcVideo *pc_video_open_player(int scale, int pace, const PcUserConfig *config, int fullscreen, char *err, size_t err_size);
/* As pc_video_open_player, with a provisional CLI presenter override ("auto", "sdl" or "metal"; empty/NULL uses the
 * player config's presenter key, itself defaulting to auto = the existing SDL_Renderer path). */
PcVideo *pc_video_open_player_with_presenter(int scale, int pace, const PcUserConfig *config, int fullscreen,
                                             const char *presenter, char *err, size_t err_size);
/* The same with provisional CLI upscaler/quality overrides too (issue #19): "off"/"fsr1"/"metalfx-spatial" and
 * "native"/"quality"/"balanced"/"performance"/"ultra-performance"; empty/NULL uses the player config's values.
 * Selecting an upscaler with presenter auto chooses the Metal presenter on macOS; an unavailable option is logged
 * with its reason and disabled, keeping the selected presenter. */
PcVideo *pc_video_open_player_with_options(int scale, int pace, const PcUserConfig *config, int fullscreen,
                                           const char *presenter, const char *upscaler, const char *upscale_quality,
                                           char *err, size_t err_size);
/* Desktop fullscreen; 0, or -1 with SDL's error. F11 toggles this at run time. */
int pc_video_set_fullscreen(PcVideo *v, int fullscreen, char *err, size_t err_size);
/* SDL-free binding interface for the game launcher; bit is a PC_PAD_* mask. Before opening the window. */
int pc_video_bind(int gamepad, u16 bit, const char *name);

/* Convert the player config's [touch] keys into the validated pure-C touch settings (issues #29/#32), reusable by
 * a settings UI (#34). Safe on NULL (defaults). */
PcTouchConfig pc_video_touch_config_from_user(const PcUserConfig *config);
/* Convert the player config's [motion] keys into the validated pure-C motion settings (issue #33), reusable by a
 * settings UI (#34). Safe on NULL (defaults, disabled). */
PcMotionConfig pc_video_motion_config_from_user(const PcUserConfig *config);

/* Handles the pending events: keyboard and gamepad to the pad core, a click on the window's close button, SDL_EVENT_QUIT or the Escape
 * key to the quit flag. Returns 1 once a quit was asked for (and from then on), else 0. */
int pc_video_pump(PcVideo *v);

/* Shows the picture rgb[w * h * 3] (R, G, B per pixel, row-major; 1..PC_DISPLAY_MAX of each): uploads it, draws it letterboxed, presents it
 * after, with `pace`, waiting for the later of the absolute deadline and the previous completion plus 15 ms minus
 * the shortest of up to eight recent present times (capped at 15 ms).
 * A size that differs from the last one makes a new texture.
 * 0, or -1 with a message. */
int pc_video_present(PcVideo *v, const u8 *rgb, u32 w, u32 h, char *err, size_t err_size);

/* R1 GPU renderer path (src/pc/gpu/metal/metal_gpu.h, macOS only): whether the window is on the Metal presenter,
 * the presenter's shared Metal device/command-queue handles (void*), and a present of the Metal GPU display area
 * (color/raw are the backend's scaled VRAM MTLTexture handles) through the same fit/filter/pacing as pc_video_present.
 * On non-Apple platforms these report no Metal presenter. */
int pc_video_uses_metal(const PcVideo *v);
void *pc_video_metal_device(PcVideo *v);
void *pc_video_metal_queue(PcVideo *v);
int pc_video_present_metal_gpu(PcVideo *v, void *color_texture, void *raw_texture, const PcDisplayArea *area,
                               char *err, size_t err_size);
/* P6 MetalFX Temporal present: the R1 GPU display plus the R2 depth and R1 auxiliary temporal textures, and the
 * frame serial (one new game-pass picture per flush; unchanged serial reuses the upscaled output). */
int pc_video_present_metal_gpu_ex(PcVideo *v, void *color_texture, void *raw_texture, void *depth_texture,
                                  void *aux_texture, const PcDisplayArea *area, uint64_t frame_serial, char *err,
                                  size_t err_size);
/* The selected upscaler and the P6 temporal helpers (frame snapshot, layout, jitter in PS1 pixels, reactive flag);
 * set_upscaler changes it at run time (safe history invalidation) and returns 0 or -1. */
PcUpscaler pc_video_upscaler(const PcVideo *v);
PcUpscalerQuality pc_video_upscaler_quality(const PcVideo *v);
int pc_video_set_upscaler(PcVideo *v, PcUpscaler upscaler, char *err, size_t err_size);
void pc_video_set_temporal_frame(PcVideo *v, const PcTemporalFrame *frame);
int pc_video_temporal_layout(const PcVideo *v, const PcDisplayArea *area, u32 *in_w, u32 *in_h, u32 *out_w, u32 *out_h);
void pc_video_temporal_jitter_ps1(const PcVideo *v, const PcDisplayArea *area, double jx, double jy, double *ps1_x,
                                  double *ps1_y);
int pc_video_temporal_reactive_mask(const PcVideo *v);

/* Lifecycle hooks for iOS (issue #26): pause stops presenting and releases stale Metal drawables, resume resyncs
 * the drawable for the next frame, low_memory frees rebuildable picture/scratch caches, pause_wait pumps events
 * plus a short delay while the game loop is blocked in the background. Safe no-ops on desktop/SDL drivers. */
void pc_video_set_lifecycle_callback(PcVideo *v, PcVideoLifecycleFn fn, void *user);
void pc_video_lifecycle_pause(PcVideo *v);
void pc_video_lifecycle_resume(PcVideo *v);
void pc_video_lifecycle_low_memory(PcVideo *v);
int pc_video_pause_wait(PcVideo *v);

/* D9 S17's measured-run hook (pc_game --test-late): delays the next present by ns, then re-anchors the 60 Hz schedule
 * after it (counted in reanchors); the delay is not paid back. No effect when the window is not paced. */
void pc_video_set_late(PcVideo *v, uint64_t ns);

/* The last picture handed to pc_video_present (the bytes that were uploaded), for the tests; NULL before the first. */
const u8 *pc_video_last(const PcVideo *v, u32 *w, u32 *h);

/* The frames presented so far */
u32 pc_video_presented(const PcVideo *v);

/* Closes the window and the pad input and stops SDL. NULL is fine. */
void pc_video_close(PcVideo *v);

#endif /* PC_VIDEO_H */
