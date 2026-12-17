/* The SDL3 window (video.h). */
#include "video.h"

#include "app_identity.h"
#include "pad_sdl.h"

#ifdef __APPLE__
#include "../gpu/metal/metal_presenter.h"
#endif
#ifdef PC_IOS
#include "../runtime/app_lifecycle.h"
#include "ios_runtime.h"
#endif

#include <SDL3/SDL.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__unix__) && !defined(__APPLE__)
#include <errno.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define WINDOW_W 320
#define WINDOW_H 240

struct PcVideo {
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Texture *texture;
#ifdef __APPLE__
    PcMetalPresenter *metal;   /* provisional opt-in Metal presenter; NULL on the SDL_Renderer path */
#else
    void *metal;
#endif
    PcPresenterConfig presenter;
    SDL_ScaleMode filter;
    SDL_RendererLogicalPresentation fit;
    u32 tex_w, tex_h;
    u8 *last;               /* the picture of the last present */
    u32 last_w, last_h;
    int quit, pad;
    int suspended;          /* iOS lifecycle paused: no present until resumed */
    PcVideoLifecycleFn lifecycle_fn;
    void *lifecycle_user;
    int lifecycle_watch;
    PcPresenterPacer pacer;
    PcVideoTiming timing;
};

#ifdef PC_IOS
static void video_update_motion_input(PcVideo *v) {
    PcMotionConfig mc;
    PcMotionSnapshot snap;
    PcMotionSample sample;

    (void)v;
    if (!pc_pad_sdl_motion_enabled()) {
        return;
    }
    if (pc_ios_motion_take_recenter()) {
        pc_pad_sdl_motion_recenter();
    }
    if (pc_ios_motion_latest(&sample)) {
        pc_pad_sdl_motion_update(&sample, 1.0f / 60.0f);
    } else {
        pc_pad_sdl_motion_update(NULL, 1.0f / 60.0f);
    }
    if (pc_pad_sdl_motion_take_haptic_edge()) {
        pc_ios_haptic_tap();
    }
    (void)pc_pad_sdl_motion_state(&mc, &snap);
    if (mc.debug && snap.frame != 0 && (snap.frame % (uint32_t)mc.debug_interval) == 0) {
        fprintf(stderr, "pc_game: ios motion: debug frame=%u g=%.3f,%.3f,%.3f accel=%.3f,%.3f,%.3f "
                        "rot=%.2f,%.2f,%.2f tilt=%.1f,%.1f lift=%.2f cal=%d mask=0x%04x\n",
                snap.frame, snap.gravity_x, snap.gravity_y, snap.gravity_z,
                snap.accel_x, snap.accel_y, snap.accel_z,
                snap.rotation_x, snap.rotation_y, snap.rotation_z,
                snap.tilt_x_deg, snap.tilt_y_deg, snap.lift_g, snap.calibrated, (unsigned)snap.mask);
    }
}
#endif

static void set_err(char *err, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

#ifdef PC_IOS
/* SDL delivers application lifecycle events only to event watchers (not the event queue). Translate them to the
 * platform-neutral app_lifecycle events for the front end. */
static bool SDLCALL video_lifecycle_watch(void *userdata, SDL_Event *event) {
    PcVideo *v = userdata;
    PcAppEvent app_event = 0;

    switch (event->type) {
    case SDL_EVENT_WILL_ENTER_BACKGROUND: app_event = PC_APP_EVENT_WILL_RESIGN_ACTIVE; break;
    case SDL_EVENT_DID_ENTER_BACKGROUND: app_event = PC_APP_EVENT_DID_ENTER_BACKGROUND; break;
    case SDL_EVENT_WILL_ENTER_FOREGROUND: app_event = PC_APP_EVENT_WILL_ENTER_FOREGROUND; break;
    case SDL_EVENT_DID_ENTER_FOREGROUND: app_event = PC_APP_EVENT_DID_BECOME_ACTIVE; break;
    case SDL_EVENT_LOW_MEMORY: app_event = PC_APP_EVENT_LOW_MEMORY; break;
    case SDL_EVENT_TERMINATING: app_event = PC_APP_EVENT_TERMINATING; break;
    default: break;
    }
    if (app_event != 0 && v != NULL && v->lifecycle_fn != NULL) {
        v->lifecycle_fn((int)app_event, v->lifecycle_user);
    }
    return true;
}
#endif

PcTouchConfig pc_video_touch_config_from_user(const PcUserConfig *config) {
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

PcMotionConfig pc_video_motion_config_from_user(const PcUserConfig *config) {
    PcMotionConfig mc;

    pc_motion_config_init(&mc);
    if (config != NULL) {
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
        {
            int bit = pc_motion_button_parse(config->motion_lift_button);
            mc.lift_button = bit > 0 ? bit : 0;
            bit = pc_motion_button_parse(config->motion_shake_button);
            mc.shake_button = bit > 0 ? bit : 0;
            bit = pc_motion_button_parse(config->motion_twist_button);
            mc.twist_button = bit > 0 ? bit : 0;
            bit = pc_motion_button_parse(config->motion_flick_button);
            mc.flick_button = bit > 0 ? bit : 0;
        }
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

static void video_update_touch_viewport(PcVideo *v) {
    int w = 0, h = 0, sl = 0, st = 0, sr = 0, sb = 0;
    SDL_Rect safe;

    if (v == NULL || v->window == NULL) return;
    if (!SDL_GetWindowSize(v->window, &w, &h) || w <= 0 || h <= 0) return;
    safe.x = safe.y = 0;
    safe.w = w;
    safe.h = h;
    (void)SDL_GetWindowSafeArea(v->window, &safe);
    if (safe.w > 0 && safe.h > 0) {
        sl = safe.x;
        st = safe.y;
        sr = w - (safe.x + safe.w);
        sb = h - (safe.y + safe.h);
        if (sr < 0) sr = 0;
        if (sb < 0) sb = 0;
    }
    pc_pad_sdl_touch_set_viewport(w, h, sl, st, sr, sb);
}

static void video_update_touch_input(PcVideo *v) {
    if (v == NULL) return;
    video_update_touch_viewport(v);
    pc_pad_sdl_touch_tick();
    pc_pad_sdl_touch_script_tick();
#ifdef PC_IOS
    if (pc_pad_sdl_touch_take_press_edge()) {
        pc_ios_haptic_tap();
    }
    if (pc_pad_sdl_touch_take_dirty()) {
        pc_ios_touch_overlay_refresh();
    }
#else
    (void)pc_pad_sdl_touch_take_press_edge();
    (void)pc_pad_sdl_touch_take_dirty();
#endif
}

static void set_err(char *err, size_t n, const char *fmt, ...) {
    va_list ap;

    if (err != NULL && n != 0) {
        va_start(ap, fmt);
        vsnprintf(err, n, fmt, ap);
        va_end(ap);
    }
}

int pc_user_renderer_available(const char *name) {
    if (strcmp(name, "auto") == 0 || strcmp(name, "software") == 0) return 1;
    for (int i = 0; i < SDL_GetNumRenderDrivers(); i++) {
        if (strcmp(name, SDL_GetRenderDriver(i)) == 0) return 1;
    }
    return 0;
}

static SDL_Window *create_window_props(const char *title, int w, int h, SDL_DisplayID display, int metal) {
    SDL_Window *window = NULL;
    SDL_PropertiesID props = SDL_CreateProperties();
    int position = SDL_WINDOWPOS_CENTERED_DISPLAY(display);

    if (!props) return NULL;
    if (SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, title) &&
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, w) &&
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, h) &&
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, position) &&
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, position) &&
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true) &&
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true) &&
        (!metal || (SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_METAL_BOOLEAN, true) &&
                    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true)))) {
        window = SDL_CreateWindowWithProperties(props);
    }
    SDL_DestroyProperties(props);
    return window;
}

static bool create_window(PcVideo *v, int scale, int monitor, SDL_DisplayID *display, bool *warned) {
    const char *title = "Mega Man Legends (PC port)";
    int w = WINDOW_W * scale, h = WINDOW_H * scale;
    *display = 0;

    if (monitor != 0) {
        int count = 0;
        SDL_DisplayID *displays = SDL_GetDisplays(&count);
        if (displays != NULL && monitor > 0 && monitor <= count) *display = displays[monitor - 1];
        SDL_free(displays);
        if (!*display && !*warned) {
            fprintf(stderr, "pc_game: display %d is unavailable; using the primary display\n", monitor);
            *warned = true;
        }
    }
    if (!*display) {
        return SDL_CreateWindowAndRenderer(title, w, h, SDL_WINDOW_RESIZABLE, &v->window, &v->renderer);
    }

    v->window = create_window_props(title, w, h, *display, 0);
    if (!v->window) return false;
    v->renderer = SDL_CreateRenderer(v->window, NULL);
    if (!v->renderer) return false;
    SDL_ShowWindow(v->window);
    SDL_SyncWindow(v->window);
    return true;
}

#ifdef __APPLE__
/* Metal window: SDL_WINDOW_METAL + high pixel density gives the CAMetalLayer its true Retina backing pixels.
 * The presenter creates the SDL Metal view; the window is shown once the view is attached. */
static bool create_metal_window(PcVideo *v, int scale, int monitor, SDL_DisplayID *display, bool *warned) {
    const char *title = "Mega Man Legends (PC port)";
    int w = WINDOW_W * scale, h = WINDOW_H * scale;
    *display = 0;

    if (monitor != 0) {
        int count = 0;
        SDL_DisplayID *displays = SDL_GetDisplays(&count);
        if (displays != NULL && monitor > 0 && monitor <= count) *display = displays[monitor - 1];
        SDL_free(displays);
        if (!*display && !*warned) {
            fprintf(stderr, "pc_game: display %d is unavailable; using the primary display\n", monitor);
            *warned = true;
        }
    }
    if (!*display) {
        v->window = SDL_CreateWindow(title, w, h, SDL_WINDOW_METAL | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_RESIZABLE |
                                                      SDL_WINDOW_HIDDEN);
    } else {
        v->window = create_window_props(title, w, h, *display, 1);
    }
    return v->window != NULL;
}
#endif

/* Xlib can exit inside GLX setup, before SDL can return a failure. Probe before
 * the parent starts SDL (and its threads), so that exit cannot kill the player.
 * macOS and Windows have no X11 GLX fatal-exit path (and macOS must not fork
 * after Cocoa/Objective-C startup). */
static int probe_video(void) {
#if defined(__unix__) && !defined(__APPLE__)
    /* Card state is still clean here; inherited atexit handlers must have no work. */
    fflush(NULL);
    pid_t child = fork();
    int status;
    if (child == 0) {
        SDL_Window *window = NULL;
        SDL_Renderer *renderer = NULL;
        int ok = SDL_Init(SDL_INIT_VIDEO) && SDL_CreateWindowAndRenderer(
            "Video probe", WINDOW_W, WINDOW_H, SDL_WINDOW_HIDDEN, &window, &renderer);
        _exit(ok ? 0 : 1);
    }
    if (child < 0) return 0;
    while (waitpid(child, &status, 0) < 0) {
        if (errno != EINTR) return 0;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
#else
    return 1;
#endif
}

/* Linux X11 forces an EGL retry when GLX startup failed; the Cocoa and Windows
 * backends have no GLX/EGL fork path (Cocoa's FORCE_EGL switches OpenGL to GLES). */
static void retry_video_hint(void) {
#ifndef __APPLE__
    SDL_SetHintWithPriority(SDL_HINT_VIDEO_FORCE_EGL, "1", SDL_HINT_OVERRIDE);
#endif
}

static const char *startup_name(int attempt, int probe_failed) {
#ifdef __APPLE__
    (void)probe_failed;
    return attempt == 0 ? "default" : attempt == 1 ? "retry" : "software";
#else
    return attempt == 0 && !probe_failed ? "default" : attempt < 2 ? "EGL" : "software/EGL";
#endif
}

PcVideo *pc_video_open_player_with_presenter(int scale, int pace, const PcUserConfig *config, int fullscreen,
                                             const char *presenter, char *err, size_t err_size) {
    return pc_video_open_player_with_options(scale, pace, config, fullscreen, presenter, NULL, NULL, err, err_size);
}

PcVideo *pc_video_open_player_with_options(int scale, int pace, const PcUserConfig *config, int fullscreen,
                                           const char *presenter, const char *upscaler_cli, const char *upscale_quality_cli,
                                           char *err, size_t err_size) {
    PcVideo *v;
    int probe_failed;
    bool warned = false;
    SDL_DisplayID display = 0;
    PcPresenterKind choice;
    PcUpscaler upscaler;
    PcUpscalerQuality quality;

    if (scale < 1 || scale > 8) {
        set_err(err, err_size, "the window scale %d is not in 1..8", scale);
        return NULL;
    }
    v = calloc(1, sizeof(*v));
    if (v == NULL) {
        set_err(err, err_size, "out of memory");
        return NULL;
    }
    choice = pc_presenter_select(config != NULL ? config->presenter : NULL, presenter);
    upscaler = pc_upscaler_select(config != NULL ? config->upscaler : NULL, upscaler_cli);
    quality = pc_upscaler_quality_select(config != NULL ? config->upscale_quality : NULL, upscale_quality_cli);
    if (upscaler != PC_UPSCALER_OFF && choice == PC_PRESENTER_AUTO && pc_presenter_kind_supported(PC_PRESENTER_METAL)) {
        choice = PC_PRESENTER_METAL;
        fprintf(stderr, "pc_game: upscaler=%s selects the Metal presenter\n", pc_upscaler_name(upscaler));
    }
    choice = pc_presenter_resolve(choice);
    if (choice == PC_PRESENTER_METAL && !pc_presenter_kind_supported(choice)) {
        fprintf(stderr, "pc_game: presenter=metal is not available on this platform; using the SDL renderer\n");
        choice = PC_PRESENTER_SDL;
    }
    if (upscaler != PC_UPSCALER_OFF && choice != PC_PRESENTER_METAL) {
        fprintf(stderr, "pc_game: upscaler=%s requires the Metal presenter; using the SDL renderer without upscaling\n",
                pc_upscaler_name(upscaler));
        upscaler = PC_UPSCALER_OFF;
    }
#ifdef __APPLE__
    if (choice == PC_PRESENTER_METAL && upscaler != PC_UPSCALER_OFF) {
        PcUpscalerCaps caps;
        PcUpscalerMenuEntry *entry;
        pc_metal_query_upscaler_caps(&caps, upscaler, quality);
        entry = pc_upscaler_caps_entry(&caps, upscaler);
        if (entry == NULL || !entry->selectable || !entry->available) {
            fprintf(stderr, "pc_game: upscaler=%s unavailable: %s; upscaling disabled\n",
                    pc_upscaler_name(upscaler),
                    entry != NULL && entry->reason[0] ? entry->reason : "not supported by this build or device");
            upscaler = PC_UPSCALER_OFF;
        }
    }
#endif
    v->presenter.kind = choice;
    v->presenter.filter = PC_PRESENTER_FILTER_NEAREST;
    v->presenter.fit = PC_PRESENTER_FIT_4_3;
    v->presenter.upscaler = upscaler;
    v->presenter.upscaler_quality = quality;
    v->filter = SDL_SCALEMODE_NEAREST;
    v->fit = SDL_LOGICAL_PRESENTATION_LETTERBOX;
    if (config != NULL) {
        if (config->filter == PC_USER_FILTER_LINEAR) {
            v->filter = SDL_SCALEMODE_LINEAR;
            v->presenter.filter = PC_PRESENTER_FILTER_LINEAR;
        }
        if (config->fit == PC_USER_FIT_INTEGER) {
            v->fit = SDL_LOGICAL_PRESENTATION_INTEGER_SCALE;
            v->presenter.fit = PC_PRESENTER_FIT_INTEGER;
        } else if (config->fit == PC_USER_FIT_STRETCH) {
            v->fit = SDL_LOGICAL_PRESENTATION_STRETCH;
            v->presenter.fit = PC_PRESENTER_FIT_STRETCH;
        }
        if (strcmp(config->renderer, "auto") != 0) {
            SDL_SetHintWithPriority(SDL_HINT_RENDER_DRIVER, config->renderer, SDL_HINT_DEFAULT);
        }
    }
    pc_app_identity_init();    /* before the first window: the desktop's name for it (app_identity.h) */
#ifdef PC_IOS
    /* Defer the home-indicator edge swipe (the first swipe only reveals the indicator) so touches near the bottom do
     * not accidentally leave the game; fullscreen landscape needs no visible home bar. */
    if (SDL_GetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR) == NULL) {
        (void)SDL_SetHintWithPriority(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "2", SDL_HINT_DEFAULT);
    }
    /* The game is landscape-only. Without this hint SDL treats a RESIZABLE window as allowing every orientation,
     * overriding Info.plist and starting the window in the device's portrait bounds (wrong overlay layout and
     * drawable geometry). Match Info.plist's two landscape orientations explicitly. */
    if (SDL_GetHint(SDL_HINT_ORIENTATIONS) == NULL) {
        (void)SDL_SetHintWithPriority(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight", SDL_HINT_DEFAULT);
    }
#endif
    probe_failed = !probe_video();
    if (probe_failed) retry_video_hint();
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        set_err(err, err_size, "SDL_Init: %s", SDL_GetError());
        free(v);
        return NULL;
    }
    /* Reinitialise video after a failed backend: X11 may otherwise retain its GLX selection.
     * On macOS the retry stays on Cocoa with the chosen/default renderer, then falls back to software. */
    for (int attempt = 0; attempt < 3; attempt++) {
        if (attempt) {
#ifdef __APPLE__
            if (v->metal != NULL) {
                pc_metal_presenter_close(v->metal);
                v->metal = NULL;
            }
#endif
            SDL_DestroyRenderer(v->renderer);
            SDL_DestroyWindow(v->window);
            v->renderer = NULL;
            v->window = NULL;
            SDL_QuitSubSystem(SDL_INIT_VIDEO);
            retry_video_hint();
            if (attempt == 2) SDL_SetHintWithPriority(SDL_HINT_RENDER_DRIVER, "software", SDL_HINT_OVERRIDE);
            if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) continue;
        }
#ifdef __APPLE__
        if (attempt == 0 && v->presenter.kind == PC_PRESENTER_METAL && v->metal == NULL) {
            if (create_metal_window(v, scale, config != NULL ? config->monitor : 0, &display, &warned)) {
                char merr[256] = "unknown error";
                PcMetalCaps caps;
                PcMetalPresenter *metal = pc_metal_presenter_create(v->window, &v->presenter, merr, sizeof(merr));
                if (metal != NULL) {
                    v->metal = metal;
                    SDL_ShowWindow(v->window);
                    SDL_SyncWindow(v->window);
                    pc_metal_query_caps(&caps);
                    fprintf(stderr, "pc_game: video=%s presenter=metal device=%s family=%s arch=%s gpu=%s metal_fx_spatial=%d metal_fx_temporal=%d metal_fx_temporal_reactive=%d max_gpu_scale=%d default_gpu_scale=%d%s%s\n",
                            SDL_GetCurrentVideoDriver(), caps.device_name[0] ? caps.device_name : pc_metal_presenter_device(metal),
                            caps.family[0] ? caps.family : "unknown", caps.architecture[0] ? caps.architecture : "unknown",
                            caps.gpu_kind[0] ? caps.gpu_kind : "unknown", caps.metal_fx_spatial, caps.metal_fx_temporal,
                            caps.metal_fx_temporal_reactive, caps.max_gpu_scale, caps.default_gpu_scale,
                            caps.scale_reason[0] ? " scale_reason=" : "", caps.scale_reason);
                    if (v->presenter.upscaler != PC_UPSCALER_OFF) {
                        PcUpscalerCaps ucaps;
                        pc_metal_query_upscaler_caps(&ucaps, v->presenter.upscaler, v->presenter.upscaler_quality);
                        fprintf(stderr, "pc_game: upscaler=%s quality=%s scale=%.2f%s%s\n",
                                pc_upscaler_name(v->presenter.upscaler),
                                pc_upscaler_quality_name(v->presenter.upscaler_quality),
                                pc_upscaler_quality_scale(v->presenter.upscaler_quality),
                                ucaps.quality_fixed ? "; " : "",
                                ucaps.quality_fixed ? ucaps.quality_reason : "");
                    }
                    break;
                }
                fprintf(stderr, "pc_game: Metal presenter unavailable: %s; falling back to the SDL renderer%s\n", merr,
                        v->presenter.upscaler != PC_UPSCALER_OFF ? " (upscaling disabled)" : "");
                SDL_DestroyWindow(v->window);
                v->window = NULL;
            } else {
                fprintf(stderr, "pc_game: Metal window unavailable: %s; falling back to the SDL renderer%s\n", SDL_GetError(),
                        v->presenter.upscaler != PC_UPSCALER_OFF ? " (upscaling disabled)" : "");
            }
            v->presenter.kind = PC_PRESENTER_SDL;
            v->presenter.upscaler = PC_UPSCALER_OFF;
        }
#endif
        if (v->metal == NULL && create_window(v, scale, config != NULL ? config->monitor : 0, &display, &warned)) {
            fprintf(stderr, "pc_game: video=%s renderer=%s startup=%s\n", SDL_GetCurrentVideoDriver(),
                    SDL_GetRendererName(v->renderer), startup_name(attempt, probe_failed));
            break;
        }
    }
    if (v->metal == NULL && v->renderer == NULL) {
        set_err(err, err_size, "cannot create the window: %s", SDL_GetError());
        SDL_DestroyWindow(v->window);
        SDL_Quit();
        free(v);
        return NULL;
    }
    pc_app_icon_set(v->window);
    if (v->metal == NULL) {
        SDL_SetRenderVSync(v->renderer, 0);     /* paced by pc_video_present, not by the display */
    }
    {
        PcTouchConfig tc = pc_video_touch_config_from_user(config);
#ifndef PC_IOS
        /* Desktop input stays keyboard/gamepad only unless a test hook explicitly injects touches. */
        if (getenv("MML_TOUCH_INJECT") == NULL && getenv("MML_TOUCH_FORCE") == NULL) {
            tc.enabled = 0;
        }
#endif
        pc_pad_sdl_set_touch_config(&tc);
    }
    {
        PcMotionConfig mc = pc_video_motion_config_from_user(config);
#ifndef PC_IOS
        if (getenv("MML_MOTION_FORCE") == NULL) {
            mc.enabled = 0;
        }
#endif
        pc_pad_sdl_set_motion_config(&mc);
    }
    if (pc_pad_sdl_init() != 0) {
        set_err(err, err_size, "the pad input could not start: %s", SDL_GetError());
#ifdef __APPLE__
        if (v->metal != NULL) pc_metal_presenter_close(v->metal);
#endif
        SDL_DestroyRenderer(v->renderer);
        SDL_DestroyWindow(v->window);
        SDL_Quit();
        free(v);
        return NULL;
    }
    v->pad = 1;
    video_update_touch_viewport(v);
    {
        const char *inject = getenv("MML_TOUCH_INJECT");

        if (inject != NULL && inject[0] != 0 && pc_pad_sdl_touch_script_load(inject) != 0) {
            fprintf(stderr, "pc_game: touch inject: invalid MML_TOUCH_INJECT script\n");
        }
    }
#ifdef PC_IOS
    pc_ios_touch_overlay_install(v->window);
    {
        PcTouchConfig tc;
        PcTouchLayout tl;
        PcTouchSnapshot snap;

        (void)pc_pad_sdl_touch_state(&tc, &tl, &snap);
        fprintf(stderr, "pc_game: ios touch: enabled=%d layout=%s scale=%d opacity=%d deadzone=%d lefty=%d camera_drag=%d haptic=%d window=%dx%d safe=%.0f,%.0f,%.0f,%.0f\n",
                tc.enabled, pc_touch_layout_name(tc.layout), tc.scale, tc.opacity, tc.deadzone, tc.lefty,
                tc.camera_drag, tc.haptic, (int)tl.view_w, (int)tl.view_h,
                tl.safe_x0 * tl.view_w, tl.safe_y0 * tl.view_h,
                tl.safe_x1 * tl.view_w, tl.safe_y1 * tl.view_h);
        fprintf(stderr, "pc_game: ios touch: rotary camera=%s gain=%d threshold=%d hysteresis=%d deadzone=%d activation=%d invert=%d pulse_period=%d pulse_duty=%d\n",
                pc_touch_camera_mode_name(tc.rotary_camera), tc.rotary_gain, tc.rotary_threshold,
                tc.rotary_hysteresis, tc.rotary_deadzone, tc.rotary_activation, tc.rotary_invert,
                tc.rotary_pulse_period, tc.rotary_pulse_duty);
    }
    {
        PcMotionConfig mc = pc_video_motion_config_from_user(config);

        fprintf(stderr, "pc_game: ios motion: enabled=%d mode=%s camera_source=%s tilt_sens=%d tilt_full=%d tilt_deadzone=%d tilt_hysteresis=%d invert_x=%d invert_y=%d smoothing_ms=%d rotation_full=%d camera_sens=%d camera_threshold=%d camera_hysteresis=%d camera_pulse=%d pulse_period=%d pulse_duty=%d recenter_on_start=%d debug=%d debug_interval=%d\n",
                mc.enabled, pc_motion_mode_name(mc.mode), pc_motion_camera_source_name(mc.camera_source),
                mc.tilt_sensitivity, mc.tilt_full_scale, mc.tilt_deadzone, mc.tilt_hysteresis,
                mc.invert_x, mc.invert_y, mc.smoothing_ms, mc.rotation_full_scale, mc.camera_sensitivity,
                mc.camera_threshold, mc.camera_hysteresis, mc.camera_pulse, mc.camera_pulse_period,
                mc.camera_pulse_duty, mc.recenter_on_start, mc.debug, mc.debug_interval);
        fprintf(stderr, "pc_game: ios motion: gestures hold_ms=%d lift=%s/%d/%d/%d shake=%s/%d/%d/%d twist=%s/%d/%d flick=%s/%d/%d\n",
                mc.gesture_hold_ms, pc_motion_button_name(mc.lift_button), mc.lift_threshold,
                mc.lift_confirm_frames, mc.lift_cooldown_ms, pc_motion_button_name(mc.shake_button),
                mc.shake_threshold, mc.shake_window_ms, mc.shake_cooldown_ms,
                pc_motion_button_name(mc.twist_button), mc.twist_threshold, mc.twist_cooldown_ms,
                pc_motion_button_name(mc.flick_button), mc.flick_threshold, mc.flick_cooldown_ms);
        if (!mc.enabled) {
            fprintf(stderr, "pc_game: ios motion: sensor=disabled reason=motion is disabled\n");
        }
        (void)pc_ios_motion_start(&mc);
    }
    if (!v->lifecycle_watch) {
        if (SDL_AddEventWatch(video_lifecycle_watch, v)) {
            v->lifecycle_watch = 1;
        } else {
            fprintf(stderr, "pc_game: lifecycle: cannot install the SDL event watcher: %s\n", SDL_GetError());
        }
    }
#endif
    pc_presenter_pacer_init(&v->pacer, pace, SDL_GetTicksNS());
    if (fullscreen) {
        char why[256];
        if (display) {
            /* SDL remembers the requested display for the subsequent fullscreen call, even when the window manager
             * controls the windowed position (as on Wayland). */
            int position = SDL_WINDOWPOS_CENTERED_DISPLAY(display);
            (void)SDL_SetWindowPosition(v->window, position, position);
        }
        if (pc_video_set_fullscreen(v, 1, why, sizeof(why)) != 0) {
            fprintf(stderr, "pc_game: fullscreen unavailable: %s; staying windowed\n", why);
        }
    }
    return v;
}

PcVideo *pc_video_open_player(int scale, int pace, const PcUserConfig *config, int fullscreen, char *err, size_t err_size) {
    return pc_video_open_player_with_presenter(scale, pace, config, fullscreen, NULL, err, err_size);
}

PcVideo *pc_video_open(int scale, int pace, char *err, size_t err_size) {
    return pc_video_open_player(scale, pace, NULL, 0, err, err_size);
}

int pc_video_uses_metal(const PcVideo *v) {
#ifdef __APPLE__
    return v != NULL && v->metal != NULL;
#else
    (void)v;
    return 0;
#endif
}

void *pc_video_metal_device(PcVideo *v) {
#ifdef __APPLE__
    if (v == NULL || v->metal == NULL) return NULL;
    return pc_metal_presenter_device_handle(v->metal);
#else
    (void)v;
    return NULL;
#endif
}

void *pc_video_metal_queue(PcVideo *v) {
#ifdef __APPLE__
    if (v == NULL || v->metal == NULL) return NULL;
    return pc_metal_presenter_queue_handle(v->metal);
#else
    (void)v;
    return NULL;
#endif
}

int pc_video_present_metal_gpu(PcVideo *v, void *color_texture, void *raw_texture, const PcDisplayArea *area,
                               char *err, size_t err_size) {
#ifdef __APPLE__
    Uint64 begin = v->pacer.measure ? SDL_GetTicksNS() : 0, waited = 0;
    Uint64 present_start = 0;
    int failed = 0;

    if (v == NULL || v->metal == NULL) {
        set_err(err, err_size, "the window is not on the Metal presenter");
        return -1;
    }
    if (v->suspended) {
        return 0;
    }
    if (area == NULL || area->w == 0 || area->h == 0) {
        set_err(err, err_size, "an empty picture");
        return -1;
    }
    if (pc_metal_presenter_render_gpu(v->metal, color_texture, raw_texture, area, err, err_size) != 0) {
        return -1;
    }
    if (v->pacer.paced) {
        Uint64 now = SDL_GetTicksNS();
        uint64_t delay = pc_presenter_pacer_delay_ns(&v->pacer, now);

        if (delay != 0) SDL_DelayNS(delay);
        if (v->pacer.late_ns != 0) SDL_DelayNS(v->pacer.late_ns);
        present_start = SDL_GetTicksNS();
        if (v->pacer.measure) waited = present_start - now;
    }
    failed = pc_metal_presenter_present(v->metal, err, err_size) != 0;
    if (failed) return -1;
    {
        Uint64 last_ns = SDL_GetTicksNS();
        pc_presenter_pacer_finish(&v->pacer, present_start, last_ns);
        if (v->pacer.measure) {
            v->timing.present_ns = last_ns;
            v->timing.draw_ns = v->timing.present_ns - begin - waited;
            v->timing.wait_ns = waited;
            v->timing.reanchors = v->pacer.reanchors;
        }
    }
    return 0;
#else
    (void)v; (void)color_texture; (void)raw_texture; (void)area;
    set_err(err, err_size, "the Metal GPU renderer is not available on this platform");
    return -1;
#endif
}

int pc_video_present_metal_gpu_ex(PcVideo *v, void *color_texture, void *raw_texture, void *depth_texture,
                                  void *aux_texture, const PcDisplayArea *area, uint64_t frame_serial, char *err,
                                  size_t err_size) {
#ifdef __APPLE__
    Uint64 begin = v->pacer.measure ? SDL_GetTicksNS() : 0, waited = 0;
    Uint64 present_start = 0;
    int failed = 0;

    if (v == NULL || v->metal == NULL) {
        set_err(err, err_size, "the window is not on the Metal presenter");
        return -1;
    }
    if (v->suspended) {
        return 0;
    }
    if (area == NULL || area->w == 0 || area->h == 0) {
        set_err(err, err_size, "an empty picture");
        return -1;
    }
    if (pc_metal_presenter_render_gpu_ex(v->metal, color_texture, raw_texture, depth_texture, aux_texture, area,
                                         frame_serial, err, err_size) != 0) {
        return -1;
    }
    if (v->pacer.paced) {
        Uint64 now = SDL_GetTicksNS();
        uint64_t delay = pc_presenter_pacer_delay_ns(&v->pacer, now);

        if (delay != 0) SDL_DelayNS(delay);
        if (v->pacer.late_ns != 0) SDL_DelayNS(v->pacer.late_ns);
        present_start = SDL_GetTicksNS();
        if (v->pacer.measure) waited = present_start - now;
    }
    failed = pc_metal_presenter_present(v->metal, err, err_size) != 0;
    if (failed) return -1;
    {
        Uint64 last_ns = SDL_GetTicksNS();
        pc_presenter_pacer_finish(&v->pacer, present_start, last_ns);
        if (v->pacer.measure) {
            v->timing.present_ns = last_ns;
            v->timing.draw_ns = v->timing.present_ns - begin - waited;
            v->timing.wait_ns = waited;
            v->timing.reanchors = v->pacer.reanchors;
        }
    }
    return 0;
#else
    (void)v; (void)color_texture; (void)raw_texture; (void)depth_texture; (void)aux_texture; (void)area;
    (void)frame_serial;
    set_err(err, err_size, "the Metal GPU renderer is not available on this platform");
    return -1;
#endif
}

PcUpscaler pc_video_upscaler(const PcVideo *v) {
    return v != NULL ? v->presenter.upscaler : PC_UPSCALER_OFF;
}

PcUpscalerQuality pc_video_upscaler_quality(const PcVideo *v) {
    return v != NULL ? v->presenter.upscaler_quality : PC_UPSCALER_DEFAULT_QUALITY;
}

int pc_video_set_upscaler(PcVideo *v, PcUpscaler upscaler, char *err, size_t err_size) {
    if (v == NULL) {
        set_err(err, err_size, "no video");
        return -1;
    }
#ifdef __APPLE__
    if (v->metal != NULL) {
        if (pc_metal_presenter_set_upscaler(v->metal, upscaler, err, err_size) != 0) return -1;
    }
#endif
    v->presenter.upscaler = upscaler;
    return 0;
}

void pc_video_set_temporal_frame(PcVideo *v, const PcTemporalFrame *frame) {
#ifdef __APPLE__
    if (v != NULL && v->metal != NULL) pc_metal_presenter_set_temporal_frame(v->metal, frame);
#else
    (void)v; (void)frame;
#endif
}

int pc_video_temporal_layout(const PcVideo *v, const PcDisplayArea *area, u32 *in_w, u32 *in_h, u32 *out_w, u32 *out_h) {
#ifdef __APPLE__
    if (v != NULL && v->metal != NULL) return pc_metal_presenter_temporal_layout(v->metal, area, in_w, in_h, out_w, out_h);
#endif
    if (in_w != NULL) *in_w = 0;
    if (in_h != NULL) *in_h = 0;
    if (out_w != NULL) *out_w = 0;
    if (out_h != NULL) *out_h = 0;
    (void)v; (void)area;
    return -1;
}

void pc_video_temporal_jitter_ps1(const PcVideo *v, const PcDisplayArea *area, double jx, double jy, double *ps1_x,
                                  double *ps1_y) {
#ifdef __APPLE__
    if (v != NULL && v->metal != NULL) {
        pc_metal_presenter_temporal_jitter_ps1(v->metal, area, jx, jy, ps1_x, ps1_y);
        return;
    }
#endif
    if (ps1_x != NULL) *ps1_x = 0.0;
    if (ps1_y != NULL) *ps1_y = 0.0;
    (void)v; (void)area; (void)jx; (void)jy;
}

int pc_video_temporal_reactive_mask(const PcVideo *v) {
#ifdef __APPLE__
    if (v != NULL && v->metal != NULL) return pc_metal_presenter_temporal_reactive_mask(v->metal);
#endif
    (void)v;
    return 0;
}

int pc_video_set_fullscreen(PcVideo *v, int fullscreen, char *err, size_t err_size) {
#ifdef __APPLE__
    if (v->metal != NULL) {
        return pc_metal_presenter_set_fullscreen(v->metal, fullscreen, err, err_size);
    }
#endif
    if (!SDL_SetWindowFullscreen(v->window, fullscreen != 0)) {
        set_err(err, err_size, "cannot change fullscreen: %s", SDL_GetError());
        return -1;
    }
    return 0;
}

int pc_video_bind(int gamepad, u16 bit, const char *name) {
    return pc_pad_sdl_bind(gamepad, bit, name);
}

int pc_video_pump(PcVideo *v) {
    SDL_Event ev;

    if (v == NULL) {
        return 0;
    }
    SDL_UpdateGamepads();
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_EVENT_QUIT || ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED ||
            (ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_ESCAPE)) {
            v->quit = 1;
        } else if ((ev.type == SDL_EVENT_KEY_DOWN || ev.type == SDL_EVENT_KEY_UP) && ev.key.scancode == SDL_SCANCODE_F11) {
            if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat) {
                char err[256];
                if (pc_video_set_fullscreen(v, !(SDL_GetWindowFlags(v->window) & SDL_WINDOW_FULLSCREEN), err, sizeof(err)) != 0) {
                    fprintf(stderr, "pc_game: %s\n", err);
                }
            }
        } else {
            pc_pad_sdl_handle_event(&ev);
        }
    }
    video_update_touch_input(v);
#ifdef PC_IOS
    video_update_motion_input(v);
#endif
#ifdef __APPLE__
    if (v->metal != NULL && !v->suspended) {
        int pw = 0, ph = 0;
        if (SDL_GetWindowSizeInPixels(v->window, &pw, &ph) && pw > 0 && ph > 0) {
            char err[256];
            if (pc_metal_presenter_resize(v->metal, (u32)pw, (u32)ph, err, sizeof(err)) != 0) {
                fprintf(stderr, "pc_game: %s\n", err);
            }
        }
    }
#endif
    return v->quit;
}

int pc_video_present(PcVideo *v, const u8 *rgb, u32 w, u32 h, char *err, size_t err_size) {
    size_t bytes = (size_t)w * h * 3;
    Uint64 begin = v->pacer.measure ? SDL_GetTicksNS() : 0, waited = 0;
    Uint64 present_start = 0;
    int failed = 0;

    if (v == NULL) {
        set_err(err, err_size, "no video");
        return -1;
    }
    if (v->suspended) {
        return 0;
    }
    if (w < 1 || h < 1) {
        set_err(err, err_size, "an empty picture");
        return -1;
    }
    if (v->metal == NULL) {
        if (v->texture == NULL || v->tex_w != w || v->tex_h != h) {
            if (v->texture != NULL) {
                SDL_DestroyTexture(v->texture);
            }
            v->texture = SDL_CreateTexture(v->renderer, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, (int)w, (int)h);
            if (v->texture == NULL) {
                set_err(err, err_size, "cannot create the %ux%u texture: %s", w, h, SDL_GetError());
                return -1;
            }
            SDL_SetTextureScaleMode(v->texture, v->filter);
            SDL_SetRenderLogicalPresentation(v->renderer, (int)w, (int)h, v->fit);
            v->tex_w = w;
            v->tex_h = h;
        }
    }
    {
        u8 *copy = realloc(v->last, bytes);

        if (copy == NULL) {
            set_err(err, err_size, "out of memory");
            return -1;
        }
        v->last = copy;
        memcpy(v->last, rgb, bytes);
        v->last_w = w;
        v->last_h = h;
    }
#ifdef __APPLE__
    if (v->metal != NULL) {
        if (pc_metal_presenter_render(v->metal, rgb, w, h, err, err_size) != 0) {
            return -1;
        }
    } else
#endif
    if (!SDL_UpdateTexture(v->texture, NULL, rgb, (int)(w * 3)) || !SDL_RenderClear(v->renderer) ||
        !SDL_RenderTexture(v->renderer, v->texture, NULL, NULL)) {
        set_err(err, err_size, "drawing the picture: %s", SDL_GetError());
        return -1;
    }
    if (v->pacer.paced) {
        Uint64 now = SDL_GetTicksNS();
        uint64_t delay = pc_presenter_pacer_delay_ns(&v->pacer, now);

        if (delay != 0) {
            SDL_DelayNS(delay);
        }
        if (v->pacer.late_ns != 0) {
            /* The measured-run hook re-anchors once; its synthetic delay is never paid back. */
            SDL_DelayNS(v->pacer.late_ns);
        }
        present_start = SDL_GetTicksNS();
        if (v->pacer.measure) waited = present_start - now;
    }
#ifdef __APPLE__
    if (v->metal != NULL) {
        failed = pc_metal_presenter_present(v->metal, err, err_size) != 0;
    } else
#endif
    if (!SDL_RenderPresent(v->renderer)) {
        set_err(err, err_size, "presenting the picture: %s", SDL_GetError());
        failed = 1;
    }
    if (failed) {
        return -1;
    }
    {
        Uint64 last_ns = SDL_GetTicksNS();
        pc_presenter_pacer_finish(&v->pacer, present_start, last_ns);
        if (v->pacer.measure) {
            v->timing.present_ns = last_ns;
            v->timing.draw_ns = v->timing.present_ns - begin - waited;
            v->timing.wait_ns = waited;
            v->timing.reanchors = v->pacer.reanchors;
        }
    }
    return 0;
}

void pc_video_set_lifecycle_callback(PcVideo *v, PcVideoLifecycleFn fn, void *user) {
    if (v == NULL) return;
    v->lifecycle_fn = fn;
    v->lifecycle_user = user;
}

void pc_video_lifecycle_pause(PcVideo *v) {
    if (v == NULL) return;
    v->suspended = 1;
    pc_pad_sdl_release_all();
#ifdef PC_IOS
    pc_ios_motion_set_active(0);
    pc_ios_touch_overlay_refresh();
#endif
#ifdef __APPLE__
    if (v->metal != NULL) pc_metal_presenter_set_suspended(v->metal, 1);
#endif
}

void pc_video_lifecycle_resume(PcVideo *v) {
    if (v == NULL) return;
    v->suspended = 0;
    pc_pad_sdl_release_all();
#ifdef PC_IOS
    pc_ios_motion_set_active(1);
    pc_pad_sdl_motion_recenter();
    video_update_touch_viewport(v);
    pc_ios_touch_overlay_refresh();
#endif
#ifdef __APPLE__
    if (v->metal != NULL) {
        pc_metal_presenter_set_suspended(v->metal, 0);
        {
            int pw = 0, ph = 0;
            if (SDL_GetWindowSizeInPixels(v->window, &pw, &ph) && pw > 0 && ph > 0) {
                char err[256];
                if (pc_metal_presenter_resize(v->metal, (u32)pw, (u32)ph, err, sizeof(err)) != 0) {
                    fprintf(stderr, "pc_game: %s\n", err);
                }
            }
        }
    }
#endif
}

void pc_video_lifecycle_low_memory(PcVideo *v) {
    if (v == NULL) return;
    free(v->last);
    v->last = NULL;
    v->last_w = 0;
    v->last_h = 0;
#ifdef __APPLE__
    if (v->metal != NULL) pc_metal_presenter_low_memory(v->metal);
#endif
}

int pc_video_pause_wait(PcVideo *v) {
    if (v == NULL) {
        SDL_Delay(16);
        return 0;
    }
    SDL_Delay(16);
    return pc_video_pump(v);
}

void pc_video_measure(PcVideo *v) {
    v->pacer.measure = 1;
#ifdef __APPLE__
    if (v->metal != NULL) {
        fprintf(stderr, "pc_game: perf video=%s presenter=metal device=%s vsync=0 target=60Hz\n",
                SDL_GetCurrentVideoDriver(), pc_metal_presenter_device(v->metal));
        if (v->presenter.upscaler != PC_UPSCALER_OFF) {
            fprintf(stderr, "pc_game: perf upscaler=%s quality=%s\n", pc_upscaler_name(v->presenter.upscaler),
                    pc_upscaler_quality_name(v->presenter.upscaler_quality));
        }
        return;
    }
#endif
    fprintf(stderr, "pc_game: perf video=%s renderer=%s vsync=0 target=60Hz\n",
            SDL_GetCurrentVideoDriver(), SDL_GetRendererName(v->renderer));
}

PcVideoTiming pc_video_timing(const PcVideo *v) {
    return v->timing;
}

void pc_video_set_late(PcVideo *v, uint64_t ns) {
    v->pacer.late_ns = ns;
}

const u8 *pc_video_last(const PcVideo *v, u32 *w, u32 *h) {
    if (v->last == NULL) {
        return NULL;
    }
    *w = v->last_w;
    *h = v->last_h;
    return v->last;
}

u32 pc_video_presented(const PcVideo *v) {
    return v->pacer.presented;
}

void pc_video_close(PcVideo *v) {
    if (v == NULL) {
        return;
    }
#ifdef PC_IOS
    if (v->lifecycle_watch) {
        SDL_RemoveEventWatch(video_lifecycle_watch, v);
        v->lifecycle_watch = 0;
    }
#endif
#ifdef PC_IOS
    pc_ios_motion_stop();
    pc_ios_touch_overlay_remove();
#endif
    if (v->pad) {
        pc_pad_sdl_quit();
    }
#ifdef __APPLE__
    if (v->metal != NULL) {
        pc_metal_presenter_close(v->metal);
        v->metal = NULL;
    }
#endif
    if (v->texture != NULL) {
        SDL_DestroyTexture(v->texture);
    }
    SDL_DestroyRenderer(v->renderer);
    SDL_DestroyWindow(v->window);
    SDL_Quit();
    free(v->last);
    free(v);
}
