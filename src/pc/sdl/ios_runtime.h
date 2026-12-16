#ifndef PC_SDL_IOS_RUNTIME_H
#define PC_SDL_IOS_RUNTIME_H

/* iOS-only runtime bridge (issue #26): container-home fallback, AVAudioSession configuration and audio-session
 * notifications (interruption, route change, media services reset). Implemented in
 * src/pc/gpu/metal/ios_runtime.mm for the iOS build; the desktop build keeps using desktop paths/audio unchanged. */

#include <stddef.h>
#include "../runtime/motion_pad.h"
#include "../game/user_config.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PC_IOS_AUDIO_EVENT_INTERRUPTION_BEGAN = 1,
    PC_IOS_AUDIO_EVENT_INTERRUPTION_ENDED,
    PC_IOS_AUDIO_EVENT_ROUTE_CHANGED,
    PC_IOS_AUDIO_EVENT_MEDIA_SERVICES_RESET
} PcIosAudioEvent;

/* Called on the main thread. detail is AVAudioSessionInterruptionOptionShouldResume for INTERRUPTION_ENDED and
 * AVAudioSessionRouteChangeReason for ROUTE_CHANGED (0 otherwise). */
typedef void (*PcIosAudioEventHandler)(PcIosAudioEvent event, int detail, void *user);

/* One-time iOS runtime init (idempotent): records whether the container home is available. */
int pc_ios_runtime_init(void);

/* The app container home (HOME when absolute, else NSHomeDirectory()) copied into out; 0 or -1. */
int pc_ios_runtime_home(char *out, size_t size);

/* Registers the audio-session event handler (main thread); NULL clears it. */
void pc_ios_audio_session_set_handler(PcIosAudioEventHandler handler, void *user);

/* Sets the session category for game playback (AVAudioSessionCategoryPlayback, mode Default, no mixing) and
 * registers interruption/route/media-reset observers. Call before SDL opens its audio device so our observers
 * run before SDL's CoreAudio listener; 0 or -1 (with a message on stderr). */
int pc_ios_audio_session_start(void);
/* Removes observers and deactivates the session (with NotifyOthersOnDeactivation). */
void pc_ios_audio_session_stop(void);
/* Activates/deactivates the AVAudioSession around foreground/background and interruptions. 0 or -1. */
int pc_ios_audio_session_set_active(int active);
/* Re-applies the category and activates the session after a media-services reset. 0 or -1. */
int pc_ios_audio_session_reconfigure(void);
const char *pc_ios_audio_session_category(void);

/* Always-on iOS diagnostic log: tees stdout/stderr (console + file) into <log_dir>/logs/ios-last.log, rotating
 * the previous file to ios-prev.log. <log_dir> is the app's Documents/Mega Man Legends PC directory. Returns 0 or
 * -1; MML_IOS_LOG=0 disables the file tee (console stays). Call once from pc_main before game startup. */
int pc_ios_log_tee_start(const char *log_dir);
const char *pc_ios_log_tee_path(void);

/* iOS first-run / disc image import (issue #27). Called from pc_main before the game's argument synthesis:
 * runs MML_IOS_IMPORT_SOURCE when set; skips onboarding for an explicit MML_IOS_DISC/MML_IOS_CUE, headless smoke,
 * an explicit --cue/--chd in MML_IOS_ARGS, or a config.ini disc that still validates; otherwise presents the UIKit
 * onboarding screen with the Files document picker until a valid image is imported. Returns 0 when a valid disc is
 * configured (or an explicit override is active), -1 when the import/onboarding failed. */
int pc_ios_first_run(const char *config_path, const char *documents);

/* Installs the in-game three-finger long-press menu (Settings / Disc Image) for replacing the imported image or
 * opening the settings panel; the frontend calls it once the SDL window exists (non-headless runs). */
void pc_ios_install_replace_gesture(void);
/* Present the Disc Image replace alert (also reachable from the settings panel's Replace Disc Image action). */
void pc_ios_show_replace_menu(void);

/* On-screen touch controls overlay and haptics (issue #29). The native UIKit overlay draws the pure-C touch layout
 * from src/pc/runtime/touch_pad.h (same geometry the SDL finger events hit-test) as a non-interactive sibling above the
 * SDL/Metal view; touches pass through to SDL. Install once the SDL window exists (pc_video_open), refresh when the
 * touch state/layout changes (pc_video_pump), and remove before the window is destroyed. */
void pc_ios_touch_overlay_install(void *sdl_window);
void pc_ios_touch_overlay_refresh(void);
void pc_ios_touch_overlay_remove(void);
/* Light UIImpactFeedbackGenerator tap for a new touch button press (no-op on Simulator / when unavailable). */
void pc_ios_haptic_tap(void);

/* Native CoreMotion bridge (issue #33). The manager samples CMDeviceMotion at 60 Hz on a background queue, copies the
 * latest calibrated gravity/user-acceleration/rotation-rate snapshot thread-safely, and feeds video.c -> the pure-C
 * mapper (motion_pad.h). start() logs the sensor availability reason (the Simulator and devices without device motion
 * stay inert, never crash); set_active(0/1) stops/starts sampling on app lifecycle pause/resume; stop() tears down.
 * latest() returns 1 with the latest sample (or 0 before the first sample) and attaches the current interface
 * orientation. recenter() requests a neutral-pose capture consumed by take_recenter() in the video pump. */
int pc_ios_motion_start(const PcMotionConfig *config);
/* Update the enabled/motion configuration without starting sampling (settings panel live-apply, issue #34);
 * stops an active sensor when disabled. pc_ios_motion_set_active(1) starts it on resume/close. */
void pc_ios_motion_set_config(const PcMotionConfig *config);
void pc_ios_motion_stop(void);
void pc_ios_motion_set_active(int active);
int pc_ios_motion_latest(PcMotionSample *out);
void pc_ios_motion_recenter(void);
int pc_ios_motion_take_recenter(void);
int pc_ios_motion_available(void);
const char *pc_ios_motion_status_reason(void);

/* Native settings UI host (issue #34). pc_main registers the running player's config pointer/path and callbacks;
 * the UIKit panel reads/writes/validates through the pure-C settings registry, persists atomically with
 * pc_settings_save, and calls pause/resume (game loop + audio/video), apply (live touch/motion/audio), recenter
 * and replace-disc actions. The gear button on the touch overlay and the three-finger menu open the panel. */
typedef struct {
    void *user;
    void (*pause)(void *user);               /* panel opened: suspend game loop/audio/presenter */
    void (*resume)(void *user);              /* panel closed: resume */
    int (*apply)(void *user, int setting_index); /* live-apply one registry option (-1 = all live domains) */
    int (*save)(void *user);                 /* persist config.ini; 0 or -1 */
    void (*recenter_motion)(void *user);     /* capture/recenter neutral motion pose */
    void (*replace_disc)(void *user);        /* show the disc replace menu/picker */
} PcIosSettingsHost;

void pc_ios_settings_attach(PcUserConfig *config, const char *config_path, const PcIosSettingsHost *host);
void pc_ios_settings_detach(void);
int pc_ios_settings_is_open(void);
/* Open/close programmatically (the gear button/menu call these too; env test hooks can open on launch). */
void pc_ios_settings_open(int section);
void pc_ios_settings_close(void);
/* Install the visible gear button above the touch overlay (called by attach once the SDL/UIKit view exists). */
void pc_ios_settings_install_button(void);

#ifdef __cplusplus
}
#endif

#endif /* PC_SDL_IOS_RUNTIME_H */
