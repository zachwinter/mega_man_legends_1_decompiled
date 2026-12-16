#ifndef PC_RUNTIME_APP_LIFECYCLE_H
#define PC_RUNTIME_APP_LIFECYCLE_H

/* Application lifecycle state shared by the runtime, the frame loop's wait hook and the front end (issue #26).
 * Pure C, no SDL or platform headers: the front end maps SDL application events and the iOS audio session's
 * notifications to these events, applies the returned actions, and the frame loop's PC_HOOK(idle) blocks while
 * paused. On platforms that do not send lifecycle events the state stays active forever. */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PC_APP_EVENT_WILL_RESIGN_ACTIVE = 1, /* iOS applicationWillResignActive / SDL_EVENT_WILL_ENTER_BACKGROUND */
    PC_APP_EVENT_DID_ENTER_BACKGROUND,   /* applicationDidEnterBackground / SDL_EVENT_DID_ENTER_BACKGROUND */
    PC_APP_EVENT_WILL_ENTER_FOREGROUND,  /* applicationWillEnterForeground / SDL_EVENT_WILL_ENTER_FOREGROUND */
    PC_APP_EVENT_DID_BECOME_ACTIVE,      /* applicationDidBecomeActive / SDL_EVENT_DID_ENTER_FOREGROUND */
    PC_APP_EVENT_LOW_MEMORY,             /* didReceiveMemoryWarning / SDL_EVENT_LOW_MEMORY */
    PC_APP_EVENT_AUDIO_INTERRUPT_BEGAN,  /* AVAudioSessionInterruptionTypeBegan */
    PC_APP_EVENT_AUDIO_INTERRUPT_ENDED,  /* AVAudioSessionInterruptionTypeEnded (detail: shouldResume) */
    PC_APP_EVENT_AUDIO_ROUTE_CHANGED,    /* AVAudioSessionRouteChangeNotification (detail: reason) */
    PC_APP_EVENT_AUDIO_MEDIA_RESET,      /* AVAudioSessionMediaServicesWereResetNotification */
    PC_APP_EVENT_TERMINATING             /* applicationWillTerminate / SDL_EVENT_TERMINATING */
} PcAppEvent;

/* Actions returned by pc_lifecycle_event: what the front end must do after the state has changed. */
#define PC_LIFECYCLE_ACTION_PAUSE 1u                    /* stop the game loop's time, present/audio and presenter */
#define PC_LIFECYCLE_ACTION_RESUME 2u                   /* reverse PAUSE: restore audio session/stream and presenter */
#define PC_LIFECYCLE_ACTION_FLUSH 4u                    /* write back dirty memory cards and changed config */
#define PC_LIFECYCLE_ACTION_LOW_MEMORY 8u               /* free caches/buffers that can be rebuilt */
#define PC_LIFECYCLE_ACTION_AUDIO_INTERRUPT_BEGIN 16u   /* log/drive the audio session interruption state */
#define PC_LIFECYCLE_ACTION_AUDIO_INTERRUPT_END 32u     /* interruption ended (even if still backgrounded) */
#define PC_LIFECYCLE_ACTION_AUDIO_ROUTE_CHANGED 64u     /* audio route changed */
#define PC_LIFECYCLE_ACTION_AUDIO_MEDIA_RESET 128u      /* media services reset: reinitialise/reopen audio */
#define PC_LIFECYCLE_ACTION_TERMINATE 256u              /* application is terminating */

/* Initial/reset state: active (not paused), no audio interruption, zero warnings. Does not clear the wait callback. */
void pc_lifecycle_reset(void);
/* Applies one event; `detail` is the AVAudioSession shouldResume flag for INTERRUPT_ENDED and the route-change
 * reason for ROUTE_CHANGED (0 elsewhere). Returns the PC_LIFECYCLE_ACTION_* bits of the transition. Duplicate
 * events are idempotent: a repeated resign/background does not request another PAUSE or FLUSH, a repeated active
 * does not request another RESUME, and a repeated terminate does nothing. */
uint32_t pc_lifecycle_event(PcAppEvent event, int detail);
/* 1 while the game must not advance: inactive/background/foreground-pending/terminated, an audio interruption,
 * or the in-game settings panel (ui_paused, issue #34) is open. */
int pc_lifecycle_paused(void);
/* Pause/unpause the game loop for an in-app modal panel (iOS settings, issue #34) without changing the app state.
 * Returns the PC_LIFECYCLE_ACTION_PAUSE/RESUME transition bits (0 if the combined paused state did not change). */
uint32_t pc_lifecycle_set_ui_paused(int paused);
int pc_lifecycle_ui_paused(void);
/* The current state as a small token for logs: active, inactive, background, foreground or terminated. */
const char *pc_lifecycle_state_name(void);
uint32_t pc_lifecycle_low_memory_count(void);
int pc_lifecycle_last_audio_should_resume(void);

/* The frame loop's PC_HOOK(idle) calls pc_lifecycle_wait_if_paused while paused: the front end's callback pumps
 * SDL events (so a foreground/active event can arrive) and sleeps briefly until the state unpauses. */
typedef void (*PcLifecycleWaitFn)(void *user);
void pc_lifecycle_set_wait_callback(PcLifecycleWaitFn fn, void *user);
void pc_lifecycle_clear_wait_callback(void);
void pc_lifecycle_wait_if_paused(void);

#ifdef __cplusplus
}
#endif

#endif /* PC_RUNTIME_APP_LIFECYCLE_H */
