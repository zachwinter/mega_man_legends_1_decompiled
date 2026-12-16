/* Application lifecycle state machine (app_lifecycle.h, issue #26). */
#include "app_lifecycle.h"

#include <stddef.h>

enum {
    STATE_ACTIVE,
    STATE_INACTIVE,
    STATE_BACKGROUND,
    STATE_FOREGROUND,
    STATE_TERMINATED
};

static int state = STATE_ACTIVE;
static int audio_interrupted;
static int ui_paused;
static int last_should_resume;
static uint32_t low_memory_count;
static PcLifecycleWaitFn wait_fn;
static void *wait_user;

static int paused_now(void) {
    return state != STATE_ACTIVE || audio_interrupted || ui_paused;
}

void pc_lifecycle_reset(void) {
    state = STATE_ACTIVE;
    audio_interrupted = 0;
    ui_paused = 0;
    last_should_resume = 0;
    low_memory_count = 0;
}

const char *pc_lifecycle_state_name(void) {
    switch (state) {
    case STATE_ACTIVE: return "active";
    case STATE_INACTIVE: return "inactive";
    case STATE_BACKGROUND: return "background";
    case STATE_FOREGROUND: return "foreground";
    case STATE_TERMINATED: return "terminated";
    default: return "unknown";
    }
}

int pc_lifecycle_paused(void) {
    return paused_now();
}

int pc_lifecycle_ui_paused(void) {
    return ui_paused;
}

uint32_t pc_lifecycle_set_ui_paused(int paused) {
    int was_paused, now_paused;
    int on = paused != 0;

    if (ui_paused == on) return 0;
    was_paused = paused_now();
    ui_paused = on;
    now_paused = paused_now();
    if (!was_paused && now_paused) return PC_LIFECYCLE_ACTION_PAUSE;
    if (was_paused && !now_paused) return PC_LIFECYCLE_ACTION_RESUME;
    return 0;
}

uint32_t pc_lifecycle_low_memory_count(void) {
    return low_memory_count;
}

int pc_lifecycle_last_audio_should_resume(void) {
    return last_should_resume;
}

uint32_t pc_lifecycle_event(PcAppEvent event, int detail) {
    uint32_t actions = 0;
    int was_paused = paused_now();

    switch (event) {
    case PC_APP_EVENT_WILL_RESIGN_ACTIVE:
        if (state == STATE_ACTIVE || state == STATE_FOREGROUND) {
            state = STATE_INACTIVE;
            actions |= PC_LIFECYCLE_ACTION_FLUSH;
        } else if (state == STATE_INACTIVE) {
            state = STATE_INACTIVE;
        } else if (state == STATE_BACKGROUND) {
            state = STATE_BACKGROUND;
        }
        break;
    case PC_APP_EVENT_DID_ENTER_BACKGROUND:
        if (state == STATE_ACTIVE || state == STATE_FOREGROUND) {
            state = STATE_BACKGROUND;
            actions |= PC_LIFECYCLE_ACTION_FLUSH;
        } else if (state == STATE_INACTIVE) {
            state = STATE_BACKGROUND;
        }
        break;
    case PC_APP_EVENT_WILL_ENTER_FOREGROUND:
        if (state == STATE_BACKGROUND || state == STATE_INACTIVE) {
            state = STATE_FOREGROUND;
        }
        break;
    case PC_APP_EVENT_DID_BECOME_ACTIVE:
        if (state != STATE_TERMINATED) {
            state = STATE_ACTIVE;
        }
        break;
    case PC_APP_EVENT_LOW_MEMORY:
        low_memory_count++;
        actions |= PC_LIFECYCLE_ACTION_LOW_MEMORY;
        break;
    case PC_APP_EVENT_AUDIO_INTERRUPT_BEGAN:
        if (!audio_interrupted) {
            audio_interrupted = 1;
        }
        actions |= PC_LIFECYCLE_ACTION_AUDIO_INTERRUPT_BEGIN;
        break;
    case PC_APP_EVENT_AUDIO_INTERRUPT_ENDED:
        last_should_resume = detail != 0;
        if (audio_interrupted) {
            audio_interrupted = 0;
            actions |= PC_LIFECYCLE_ACTION_AUDIO_INTERRUPT_END;
        }
        break;
    case PC_APP_EVENT_AUDIO_ROUTE_CHANGED:
        actions |= PC_LIFECYCLE_ACTION_AUDIO_ROUTE_CHANGED;
        break;
    case PC_APP_EVENT_AUDIO_MEDIA_RESET:
        actions |= PC_LIFECYCLE_ACTION_AUDIO_MEDIA_RESET;
        break;
    case PC_APP_EVENT_TERMINATING:
        if (state != STATE_TERMINATED) {
            state = STATE_TERMINATED;
            actions |= PC_LIFECYCLE_ACTION_TERMINATE | PC_LIFECYCLE_ACTION_FLUSH;
        }
        break;
    default:
        break;
    }

    {
        int now_paused = paused_now();

        if (!was_paused && now_paused) {
            actions |= PC_LIFECYCLE_ACTION_PAUSE;
        } else if (was_paused && !now_paused) {
            actions |= PC_LIFECYCLE_ACTION_RESUME;
        }
    }
    return actions;
}

void pc_lifecycle_set_wait_callback(PcLifecycleWaitFn fn, void *user) {
    wait_fn = fn;
    wait_user = user;
}

void pc_lifecycle_clear_wait_callback(void) {
    wait_fn = NULL;
    wait_user = NULL;
}

void pc_lifecycle_wait_if_paused(void) {
    while (paused_now() && wait_fn != NULL) {
        wait_fn(wait_user);
    }
}
