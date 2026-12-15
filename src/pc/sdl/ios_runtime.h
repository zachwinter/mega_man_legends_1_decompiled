#ifndef PC_SDL_IOS_RUNTIME_H
#define PC_SDL_IOS_RUNTIME_H

/* iOS-only runtime bridge (issue #26): container-home fallback, AVAudioSession configuration and audio-session
 * notifications (interruption, route change, media services reset). Implemented in
 * src/pc/gpu/metal/ios_runtime.mm for the iOS build; the desktop build keeps using desktop paths/audio unchanged. */

#include <stddef.h>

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

/* iOS first-run / disc image import (issue #27). Called from pc_main before the game's argument synthesis:
 * runs MML_IOS_IMPORT_SOURCE when set; skips onboarding for an explicit MML_IOS_DISC/MML_IOS_CUE, headless smoke,
 * an explicit --cue/--chd in MML_IOS_ARGS, or a config.ini disc that still validates; otherwise presents the UIKit
 * onboarding screen with the Files document picker until a valid image is imported. Returns 0 when a valid disc is
 * configured (or an explicit override is active), -1 when the import/onboarding failed. */
int pc_ios_first_run(const char *config_path, const char *documents);

/* Installs the in-game three-finger long-press "Disc Image" menu for replacing the imported image; the frontend
 * calls it once the SDL window exists (non-headless runs). */
void pc_ios_install_replace_gesture(void);

#ifdef __cplusplus
}
#endif

#endif /* PC_SDL_IOS_RUNTIME_H */
