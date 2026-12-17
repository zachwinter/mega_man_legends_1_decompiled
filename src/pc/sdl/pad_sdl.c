/* Keyboard and gamepad input for the pad core (pad_sdl.h; docs/pc-port.md, "Clock and pad"). */
#include "pad_sdl.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int source;    /* an SDL_Scancode or an SDL_GamepadButton */
    u16 bit;       /* the PC_PAD_ bit it presses */
    int fallback;  /* the default source, kept when a binding replaces source */
} Mapping;

#define MAP(source, bit) {source, bit, source}

/* The mapping tables: the only place the assignment is written. */
static Mapping k_keys[] = {
    MAP(SDL_SCANCODE_UP, PC_PAD_UP),
    MAP(SDL_SCANCODE_DOWN, PC_PAD_DOWN),
    MAP(SDL_SCANCODE_LEFT, PC_PAD_LEFT),
    MAP(SDL_SCANCODE_RIGHT, PC_PAD_RIGHT),
    MAP(SDL_SCANCODE_Z, PC_PAD_CROSS),
    MAP(SDL_SCANCODE_X, PC_PAD_CIRCLE),
    MAP(SDL_SCANCODE_A, PC_PAD_SQUARE),
    MAP(SDL_SCANCODE_S, PC_PAD_TRIANGLE),
    MAP(SDL_SCANCODE_Q, PC_PAD_L1),
    MAP(SDL_SCANCODE_W, PC_PAD_R1),
    MAP(SDL_SCANCODE_1, PC_PAD_L2),
    MAP(SDL_SCANCODE_2, PC_PAD_R2),
    MAP(SDL_SCANCODE_RETURN, PC_PAD_START),
    MAP(SDL_SCANCODE_KP_ENTER, PC_PAD_START),
    MAP(SDL_SCANCODE_RSHIFT, PC_PAD_SELECT),
    MAP(SDL_SCANCODE_UNKNOWN, PC_PAD_L3),
    MAP(SDL_SCANCODE_UNKNOWN, PC_PAD_R3),
};

/* Sources after SDL's button range name its two trigger axes. */
#define LEFT_TRIGGER SDL_GAMEPAD_BUTTON_COUNT
#define RIGHT_TRIGGER (SDL_GAMEPAD_BUTTON_COUNT + 1)

static Mapping k_buttons[] = {
    MAP(SDL_GAMEPAD_BUTTON_SOUTH, PC_PAD_CROSS),
    MAP(SDL_GAMEPAD_BUTTON_EAST, PC_PAD_CIRCLE),
    MAP(SDL_GAMEPAD_BUTTON_WEST, PC_PAD_SQUARE),
    MAP(SDL_GAMEPAD_BUTTON_NORTH, PC_PAD_TRIANGLE),
    MAP(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, PC_PAD_L1),
    MAP(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, PC_PAD_R1),
    MAP(SDL_GAMEPAD_BUTTON_BACK, PC_PAD_SELECT),
    MAP(SDL_GAMEPAD_BUTTON_START, PC_PAD_START),
    MAP(SDL_GAMEPAD_BUTTON_DPAD_UP, PC_PAD_UP),
    MAP(SDL_GAMEPAD_BUTTON_DPAD_DOWN, PC_PAD_DOWN),
    MAP(SDL_GAMEPAD_BUTTON_DPAD_LEFT, PC_PAD_LEFT),
    MAP(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, PC_PAD_RIGHT),
    MAP(SDL_GAMEPAD_BUTTON_LEFT_STICK, PC_PAD_L3),
    MAP(SDL_GAMEPAD_BUTTON_RIGHT_STICK, PC_PAD_R3),
    MAP(LEFT_TRIGGER, PC_PAD_L2),
    MAP(RIGHT_TRIGGER, PC_PAD_R2),
};

#define N_KEYS (sizeof(k_keys) / sizeof(k_keys[0]))
#define N_BUTTONS (sizeof(k_buttons) / sizeof(k_buttons[0]))

static bool key_down[N_KEYS];
static SDL_Gamepad *gamepads[PC_PAD_SDL_MAX_GAMEPADS];

static PcPadSdlAdmit admit_filter;
static void *admit_user;

/* Touch controls state (issue #29). The layout is computed from the window size/safe area; finger events come from
 * SDL_EVENT_FINGER_DOWN/MOTION/UP/CANCELED and update the pure-C touch_pad state. */
static PcTouchPad touch;
static PcTouchConfig touch_config;
static int touch_config_set;
static PcMotionPad motion;
static PcMotionConfig motion_config;
static int motion_config_set;
static int motion_initialized;
static int touch_viewport_valid;
static int touch_view_w, touch_view_h;
static int touch_safe_left, touch_safe_top, touch_safe_right, touch_safe_bottom;
static int touch_dirty;

#define TOUCH_SCRIPT_MAX 128
typedef struct {
    int frame;
    int type;               /* SDL_EVENT_FINGER_* */
    uint64_t id;
    float x, y;
    int fired;
} TouchScriptEvent;

static TouchScriptEvent touch_script[TOUCH_SCRIPT_MAX];
static int touch_script_count;
static int touch_script_tick_no;
static int touch_script_active;

static void touch_defaults(void) {
    if (!touch_config_set) {
        pc_touch_config_init(&touch_config);
        touch_config_set = 1;
    }
    pc_touch_config_clamp(&touch_config);
}

static void motion_defaults(void) {
    if (!motion_config_set) {
        pc_motion_config_init(&motion_config);
        motion_config_set = 1;
    }
    pc_motion_config_clamp(&motion_config);
}

void pc_pad_sdl_set_motion_config(const PcMotionConfig *config) {
    if (config != NULL) {
        motion_config = *config;
    } else {
        pc_motion_config_init(&motion_config);
    }
    pc_motion_config_clamp(&motion_config);
    motion_config_set = 1;
    if (motion_initialized) {
        pc_motion_pad_set_config(&motion, &motion_config);
    }
}

void pc_pad_sdl_motion_recenter(void) {
    pc_motion_pad_recenter(&motion);
}

void pc_pad_sdl_motion_release_all(void) {
    pc_motion_pad_release_all(&motion);
}

uint16_t pc_pad_sdl_motion_update(const PcMotionSample *sample, float dt) {
    return pc_motion_pad_update(&motion, sample, dt);
}

int pc_pad_sdl_motion_enabled(void) {
    return motion.config.enabled != 0;
}

int pc_pad_sdl_motion_state(PcMotionConfig *config, PcMotionSnapshot *snapshot) {
    if (config != NULL) *config = motion.config;
    if (snapshot != NULL) pc_motion_pad_snapshot(&motion, snapshot);
    return motion.config.enabled != 0;
}

int pc_pad_sdl_motion_take_haptic_edge(void) {
    uint16_t edges = pc_motion_pad_take_haptic_edges(&motion);

    return motion.config.enabled && edges != 0;
}

static void touch_recompute_layout(void) {
    PcTouchConfig cfg;

    if (!touch_viewport_valid) return;
    touch_defaults();
    cfg = touch_config;
    pc_touch_pad_release_all(&touch);
    pc_touch_layout_compute(&cfg, (float)touch_view_w, (float)touch_view_h,
                            (float)touch_safe_left, (float)touch_safe_top,
                            (float)touch_safe_right, (float)touch_safe_bottom, &touch.layout);
    pc_touch_pad_set_layout(&touch, &touch.layout);
    touch_dirty = 1;
}

void pc_pad_sdl_set_touch_config(const PcTouchConfig *config) {
    if (config != NULL) {
        touch_config = *config;
    } else {
        pc_touch_config_init(&touch_config);
    }
    pc_touch_config_clamp(&touch_config);
    touch_config_set = 1;
    if (touch.layout_valid) {
        pc_touch_pad_init(&touch, &touch_config);
        touch_viewport_valid = 1;   /* recompute below with the stored viewport */
        touch_recompute_layout();
    }
}

void pc_pad_sdl_touch_set_viewport(int width, int height, int safe_left, int safe_top, int safe_right, int safe_bottom) {
    if (width <= 0 || height <= 0) return;
    if (touch_viewport_valid && touch_view_w == width && touch_view_h == height &&
        touch_safe_left == safe_left && touch_safe_top == safe_top &&
        touch_safe_right == safe_right && touch_safe_bottom == safe_bottom) {
        return;
    }
    touch_view_w = width;
    touch_view_h = height;
    touch_safe_left = safe_left;
    touch_safe_top = safe_top;
    touch_safe_right = safe_right;
    touch_safe_bottom = safe_bottom;
    touch_viewport_valid = 1;
    touch_recompute_layout();
}

void pc_pad_sdl_touch_release_all(void) {
    pc_touch_pad_release_all(&touch);
    touch_dirty = 1;
}

int pc_pad_sdl_touch_enabled(void) {
    return touch.layout_valid && touch.layout.config.enabled;
}

int pc_pad_sdl_touch_state(PcTouchConfig *config, PcTouchLayout *layout, PcTouchSnapshot *snapshot) {
    if (config != NULL) *config = touch.layout_valid ? touch.layout.config : touch_config;
    if (layout != NULL) *layout = touch.layout;
    if (snapshot != NULL) pc_touch_pad_snapshot(&touch, snapshot);
    return touch.layout_valid && touch.layout.config.enabled;
}

int pc_pad_sdl_touch_take_dirty(void) {
    int dirty = touch_dirty;

    touch_dirty = 0;
    return dirty;
}

int pc_pad_sdl_touch_take_press_edge(void) {
    uint16_t edges = pc_touch_pad_take_haptic_edges(&touch);

    return touch.layout_valid && touch.layout.config.haptic && edges != 0;
}

void pc_pad_sdl_touch_tick(void) {
    uint16_t before = touch.mask;

    if (!touch.layout_valid || !touch.layout.config.enabled) return;
    pc_touch_pad_tick(&touch);
    if (touch.mask != before) touch_dirty = 1;
}

static void touch_finger_event(int type, uint64_t id, float x, float y) {
    if (!touch.layout_valid || !touch.layout.config.enabled) return;
    switch (type) {
    case SDL_EVENT_FINGER_DOWN:
        pc_touch_pad_finger_down(&touch, id, x, y);
        break;
    case SDL_EVENT_FINGER_MOTION:
        pc_touch_pad_finger_motion(&touch, id, x, y);
        break;
    case SDL_EVENT_FINGER_UP:
        pc_touch_pad_finger_up(&touch, id);
        break;
    case SDL_EVENT_FINGER_CANCELED:
        pc_touch_pad_finger_cancel(&touch, id);
        break;
    default:
        return;
    }
    touch_dirty = 1;
}

static int parse_ull(const char *text, uint64_t *out) {
    char *end;
    unsigned long long v;

    if (text == NULL || *text == 0) return -1;
    v = strtoull(text, &end, 10);
    if (end == text || *end != 0) return -1;
    *out = (uint64_t)v;
    return 0;
}

static int parse_float_text(const char *text, float *out) {
    char *end;
    double v;

    if (text == NULL || *text == 0) return -1;
    v = strtod(text, &end);
    if (end == text || *end != 0) return -1;
    *out = (float)v;
    return 0;
}

int pc_pad_sdl_touch_script_load(const char *spec) {
    char *copy;
    char *save = NULL;
    char *token;

    touch_script_count = 0;
    touch_script_tick_no = 0;
    touch_script_active = 0;
    if (spec == NULL || *spec == 0) return 0;
    copy = strdup(spec);
    if (copy == NULL) return -1;
    for (token = strtok_r(copy, ";,", &save); token != NULL; token = strtok_r(NULL, ";,", &save)) {
        char *fields[5];
        char *fsave = NULL;
        char *field = strtok_r(token, ":", &fsave);
        int count = 0, type = 0, frame = -1;
        uint64_t id = 0;
        float x = 0.0f, y = 0.0f;
        TouchScriptEvent *ev;

        while (field != NULL && count < 5) {
            fields[count++] = field;
            field = strtok_r(NULL, ":", &fsave);
        }
        if (count < 3 || touch_script_count >= TOUCH_SCRIPT_MAX) {
            free(copy);
            return -1;
        }
        {
            char *end;
            long f = strtol(fields[0], &end, 10);

            if (end == fields[0] || *end != 0 || f < 0) {
                free(copy);
                return -1;
            }
            frame = (int)f;
        }
        if (strcmp(fields[1], "d") == 0 || strcmp(fields[1], "down") == 0) type = SDL_EVENT_FINGER_DOWN;
        else if (strcmp(fields[1], "m") == 0 || strcmp(fields[1], "move") == 0) type = SDL_EVENT_FINGER_MOTION;
        else if (strcmp(fields[1], "u") == 0 || strcmp(fields[1], "up") == 0) type = SDL_EVENT_FINGER_UP;
        else if (strcmp(fields[1], "c") == 0 || strcmp(fields[1], "cancel") == 0) type = SDL_EVENT_FINGER_CANCELED;
        else {
            free(copy);
            return -1;
        }
        if (parse_ull(fields[2], &id) != 0) {
            free(copy);
            return -1;
        }
        if (type == SDL_EVENT_FINGER_DOWN || type == SDL_EVENT_FINGER_MOTION) {
            if (count < 5 || parse_float_text(fields[3], &x) != 0 || parse_float_text(fields[4], &y) != 0) {
                free(copy);
                return -1;
            }
        } else {
            if (count >= 4 && parse_float_text(fields[3], &x) != 0) {
                free(copy);
                return -1;
            }
            if (count >= 5 && parse_float_text(fields[4], &y) != 0) {
                free(copy);
                return -1;
            }
        }
        ev = &touch_script[touch_script_count++];
        ev->frame = frame;
        ev->type = type;
        ev->id = id;
        ev->x = x;
        ev->y = y;
        ev->fired = 0;
    }
    free(copy);
    touch_script_active = touch_script_count > 0;
    return 0;
}

void pc_pad_sdl_touch_script_tick(void) {
    int i, remaining = 0;

    if (!touch_script_active) return;
    for (i = 0; i < touch_script_count; i++) {
        TouchScriptEvent *ev = &touch_script[i];

        if (!ev->fired && ev->frame <= touch_script_tick_no) {
            ev->fired = 1;
            touch_finger_event(ev->type, ev->id, ev->x, ev->y);
            fprintf(stderr, "pc_game: touch inject: frame=%d %s id=%llu x=%.3f y=%.3f mask=0x%04x\n",
                    ev->frame,
                    ev->type == SDL_EVENT_FINGER_DOWN ? "down" :
                    ev->type == SDL_EVENT_FINGER_MOTION ? "move" :
                    ev->type == SDL_EVENT_FINGER_UP ? "up" : "cancel",
                    (unsigned long long)ev->id, (double)ev->x, (double)ev->y,
                    (unsigned)pc_touch_pad_mask(&touch));
        }
        if (!ev->fired) remaining = 1;
    }
    touch_script_tick_no++;
    if (!remaining) touch_script_active = 0;
}

int pc_pad_sdl_bind(int gamepad, u16 bit, const char *name) {
    Mapping *map = gamepad ? k_buttons : k_keys;
    size_t count = gamepad ? N_BUTTONS : N_KEYS, i;
    int source, found = 0;

    if (strcmp(name, "none") == 0) {
        source = gamepad ? SDL_GAMEPAD_BUTTON_INVALID : SDL_SCANCODE_UNKNOWN;
    } else if (gamepad) {
        /* SDL mapping strings retain a/b/x/y; accept the SDL3 positional names too. */
        if (strcmp(name, "south") == 0) name = "a";
        else if (strcmp(name, "east") == 0) name = "b";
        else if (strcmp(name, "west") == 0) name = "x";
        else if (strcmp(name, "north") == 0) name = "y";
        source = strcmp(name, "left_trigger") == 0 ? LEFT_TRIGGER :
                 strcmp(name, "right_trigger") == 0 ? RIGHT_TRIGGER : (int)SDL_GetGamepadButtonFromString(name);
        if (source == SDL_GAMEPAD_BUTTON_INVALID) return -1;
    } else {
        source = SDL_GetScancodeFromName(name);
        if (source == SDL_SCANCODE_UNKNOWN || source == SDL_SCANCODE_ESCAPE || source == SDL_SCANCODE_F11) return -1;
    }
    for (i = 0; i < count; i++) {
        if (map[i].bit == bit) {
            /* START has two default keys. An explicit binding replaces both. */
            map[i].source = !found ? source : (gamepad ? SDL_GAMEPAD_BUTTON_INVALID : SDL_SCANCODE_UNKNOWN);
            found = 1;
        }
    }
    return found ? 0 : -1;
}

const char *pc_pad_sdl_default_name(int gamepad, unsigned bit) {
    const Mapping *map = gamepad ? k_buttons : k_keys;
    size_t count = gamepad ? N_BUTTONS : N_KEYS, i;

    for (i = 0; i < count; i++) {
        int source = map[i].fallback;

        if (map[i].bit != bit) continue;
        /* The first row wins: START's keyboard default names its first key, Return. */
        if (!gamepad) return source == SDL_SCANCODE_UNKNOWN ? "" : SDL_GetScancodeName((SDL_Scancode)source);
        if (source == LEFT_TRIGGER) return "left_trigger";
        if (source == RIGHT_TRIGGER) return "right_trigger";
        return source == SDL_GAMEPAD_BUTTON_INVALID ? "" : SDL_GetGamepadStringForButton((SDL_GamepadButton)source);
    }
    return NULL;
}

void pc_pad_sdl_set_admit_filter(PcPadSdlAdmit admit, void *user) {
    admit_filter = admit;
    admit_user = user;
}

static void open_gamepad(SDL_JoystickID id) {
    int i;

    if (admit_filter != NULL && !admit_filter(id, admit_user)) {
        return;
    }
    for (i = 0; i < PC_PAD_SDL_MAX_GAMEPADS; i++) {
        if (gamepads[i] != NULL && SDL_GetGamepadID(gamepads[i]) == id) {
            return;    /* already open */
        }
    }
    for (i = 0; i < PC_PAD_SDL_MAX_GAMEPADS; i++) {
        if (gamepads[i] == NULL) {
            gamepads[i] = SDL_OpenGamepad(id);
#ifdef _WIN32
            /* the Windows first-look log (m7-winwindow1, docs/pc-windows.md): each gamepad the game takes, at start or plugged in */
            fprintf(stderr, "pc_game: gamepad %u \"%s\" opened=%d\n", (unsigned)id, SDL_GetGamepadNameForID(id), gamepads[i] != NULL);
#endif
            return;
        }
    }
}

static void close_gamepad(SDL_JoystickID id) {
    int i;

    for (i = 0; i < PC_PAD_SDL_MAX_GAMEPADS; i++) {
        if (gamepads[i] != NULL && SDL_GetGamepadID(gamepads[i]) == id) {
            SDL_CloseGamepad(gamepads[i]);
            gamepads[i] = NULL;
        }
    }
}

int pc_pad_sdl_init(void) {
    int count = 0;
    SDL_JoystickID *ids;
    int i;

    if (!SDL_WasInit(SDL_INIT_GAMEPAD)) {
        return -1;
    }
    touch_defaults();
    pc_touch_pad_init(&touch, &touch_config);
    touch_dirty = 1;
    motion_defaults();
    pc_motion_pad_init(&motion, &motion_config);
    motion_initialized = 1;
    if (touch_viewport_valid) {
        touch_viewport_valid = 0;
        pc_pad_sdl_touch_set_viewport(touch_view_w, touch_view_h, touch_safe_left, touch_safe_top,
                                      touch_safe_right, touch_safe_bottom);
    }
    for (i = 0; i < (int)N_KEYS; i++) {
        key_down[i] = false;
    }
#ifdef _WIN32
    {   /* the Windows first-look log (m7-winwindow1): every joystick SDL sees (XInput, DirectInput, ...) and whether it is a gamepad */
        int njs = 0;
        SDL_JoystickID *js = SDL_GetJoysticks(&njs);

        fprintf(stderr, "pc_game: joysticks=%d\n", njs);
        for (i = 0; js != NULL && i < njs; i++) {
            fprintf(stderr, "pc_game: joystick %u \"%s\" gamepad=%d\n", (unsigned)js[i], SDL_GetJoystickNameForID(js[i]),
                    (int)SDL_IsGamepad(js[i]));
        }
        SDL_free(js);
    }
#endif
    ids = SDL_GetGamepads(&count);
    if (ids != NULL) {
        for (i = 0; i < count; i++) {
            open_gamepad(ids[i]);
        }
        SDL_free(ids);
    }
    pc_pad_set_source(pc_pad_sdl_mask);
#ifdef PC_IOS
    fprintf(stderr, "pc_game: ios input: %d gamepad(s) at startup\n", pc_pad_sdl_gamepad_count());
#endif
    return 0;
}

void pc_pad_sdl_quit(void) {
    int i;

    pc_pad_set_source(NULL);
    pc_touch_pad_release_all(&touch);
    pc_motion_pad_release_all(&motion);
    motion_initialized = 0;
    touch_dirty = 0;
    touch_script_count = 0;
    touch_script_active = 0;
    for (i = 0; i < PC_PAD_SDL_MAX_GAMEPADS; i++) {
        if (gamepads[i] != NULL) {
            SDL_CloseGamepad(gamepads[i]);
            gamepads[i] = NULL;
        }
    }
    for (i = 0; i < (int)N_KEYS; i++) {
        key_down[i] = false;
    }
}

void pc_pad_sdl_handle_event(const SDL_Event *event) {
    size_t i;

    switch (event->type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        for (i = 0; i < N_KEYS; i++) {
            if (k_keys[i].source != SDL_SCANCODE_UNKNOWN && (int)event->key.scancode == k_keys[i].source) {
                key_down[i] = event->key.down;
            }
        }
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        pc_pad_sdl_release_all();
        break;
    case SDL_EVENT_GAMEPAD_ADDED:
        open_gamepad(event->gdevice.which);
#ifdef PC_IOS
        if (SDL_GetGamepadNameForID(event->gdevice.which) != NULL) {
            fprintf(stderr, "pc_game: ios input: gamepad connected \"%s\" (open=%d)\n",
                    SDL_GetGamepadNameForID(event->gdevice.which), pc_pad_sdl_gamepad_count());
        }
#endif
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
#ifdef PC_IOS
        {
            const char *name = SDL_GetGamepadNameForID(event->gdevice.which);
            fprintf(stderr, "pc_game: ios input: gamepad disconnected \"%s\"\n", name != NULL ? name : "?");
        }
#endif
        close_gamepad(event->gdevice.which);
        break;
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
        touch_finger_event(event->type, event->tfinger.fingerID, event->tfinger.x, event->tfinger.y);
        break;
    default:
        break;
    }
    (void)i;
}

static void prune_gamepads(void) {
    int i;

    for (i = 0; i < PC_PAD_SDL_MAX_GAMEPADS; i++) {
        if (gamepads[i] != NULL && !SDL_GamepadConnected(gamepads[i])) {
#ifdef PC_IOS
            const char *name = SDL_GetGamepadName(gamepads[i]);
            fprintf(stderr, "pc_game: ios input: gamepad lost \"%s\"\n", name != NULL ? name : "?");
#endif
            SDL_CloseGamepad(gamepads[i]);
            gamepads[i] = NULL;
        }
    }
}

void pc_pad_sdl_release_all(void) {
    int i, count = 0;
    SDL_JoystickID *ids;

    for (i = 0; i < (int)N_KEYS; i++) {
        key_down[i] = false;
    }
    pc_touch_pad_release_all(&touch);
    pc_motion_pad_release_all(&motion);
    touch_dirty = 1;
    prune_gamepads();
    /* Re-enumerate on lifecycle resume/focus loss so a controller connected while backgrounded is picked up even if
     * its hotplug event was missed. */
    ids = SDL_GetGamepads(&count);
    if (ids != NULL) {
        for (i = 0; i < count; i++) {
            open_gamepad(ids[i]);
        }
        SDL_free(ids);
    }
}

static u16 gamepad_mask(SDL_Gamepad *pad) {
    u16 m = 0;
    size_t i;
    int x = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX);
    int y = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY);    /* SDL: up is negative */

    for (i = 0; i < N_BUTTONS; i++) {
        int source = k_buttons[i].source;
        int pressed = source == LEFT_TRIGGER ? SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) >= PC_PAD_SDL_TRIGGER_MIN :
                      source == RIGHT_TRIGGER ? SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) >= PC_PAD_SDL_TRIGGER_MIN :
                      source != SDL_GAMEPAD_BUTTON_INVALID && SDL_GetGamepadButton(pad, (SDL_GamepadButton)source);
        if (pressed) {
            m |= k_buttons[i].bit;
        }
    }
    if (x <= -PC_PAD_SDL_STICK_MIN) {
        m |= PC_PAD_LEFT;
    }
    if (x >= PC_PAD_SDL_STICK_MIN) {
        m |= PC_PAD_RIGHT;
    }
    if (y <= -PC_PAD_SDL_STICK_MIN) {
        m |= PC_PAD_UP;
    }
    if (y >= PC_PAD_SDL_STICK_MIN) {
        m |= PC_PAD_DOWN;
    }
    return m;
}

u16 pc_pad_sdl_mask(void) {
    u16 m = 0;
    size_t i;

    prune_gamepads();
    for (i = 0; i < N_KEYS; i++) {
        if (key_down[i]) {
            m |= k_keys[i].bit;
        }
    }
    for (i = 0; i < PC_PAD_SDL_MAX_GAMEPADS; i++) {
        if (gamepads[i] != NULL) {
            m |= gamepad_mask(gamepads[i]);
        }
    }
    m |= pc_touch_pad_mask(&touch);
    m |= pc_motion_pad_mask(&motion);
    return m;
}

int pc_pad_sdl_gamepad_count(void) {
    int n = 0, i;

    for (i = 0; i < PC_PAD_SDL_MAX_GAMEPADS; i++) {
        n += gamepads[i] != NULL;
    }
    return n;
}
