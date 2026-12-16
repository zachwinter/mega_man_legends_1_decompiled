/* The player's INI file. The parser and writer share the same key and value rules. */
#define _XOPEN_SOURCE 700
#include "user_config.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define LEGACY_LINE_MAX (PC_USER_PATH_MAX + 128)
#define INI_LINE_MAX (2 * PC_USER_PATH_MAX + 128)
#define QUOTED_DISC "# mml-pc: quoted disc paths"

static const char *const buttons[PC_USER_BUTTONS] = {
    "select", "l3", "r3", "start", "up", "right", "down", "left",
    "l2", "r2", "l1", "r1", "triangle", "circle", "cross", "square"
};

typedef enum {
    GAME, KEYBOARD, GAMEPAD, DISPLAY, TOUCH, MOTION, AUDIO, CARDS, LAUNCHER, SECTION_COUNT,
    UNKNOWN_SECTION
} Section;

static const char *const sections[SECTION_COUNT] = {
    "game", "keyboard", "gamepad", "display", "touch", "motion", "audio", "cards", "launcher"
};

static const char *const section_comments[SECTION_COUNT] = {
    "Game startup", "Keyboard bindings", "Gamepad bindings", "Window and rendering",
    "On-screen touch controls (iOS)", "Native motion controls (iOS)", "Speaker output", "Memory cards",
    "Launcher settings and recent discs"
};

typedef enum { NUMBER, FULLSCREEN, DISC, BINDING, FILTER, FIT, RENDERER, PRESENTER, GPU_RENDERER, UPSCALER, UPSCALE_QUALITY, FLICKER, LAYOUT, ROTARY_CAMERA, MOTION_MODE, MOTION_CAMERA_SOURCE, MOTION_BUTTON, PATH } ValueKind;

typedef struct {
    Section section;
    const char *name;
    ValueKind kind;
    size_t offset;
    int low, high, fallback;
} Field;

#define FIELD(section, name, kind) {section, #name, kind, offsetof(PcUserConfig, name), 0, 0, 0}
#define INTEGER(section, name, low, high, fallback) {section, #name, NUMBER, offsetof(PcUserConfig, name), low, high, fallback}
#define NAMED(section, key, member, kind, low, high, fallback) {section, key, kind, offsetof(PcUserConfig, member), low, high, fallback}
#define RECENT(n) {LAUNCHER, "recent" #n, PATH, offsetof(PcUserConfig, recent[n - 1]), 0, 0, 0}

static const Field fields[] = {
    FIELD(GAME, disc, DISC),
    INTEGER(GAME, scale, 1, 8, 2),
    FIELD(GAME, fullscreen, FULLSCREEN),
    INTEGER(GAME, audio_latency, 20, 180, 0),
    INTEGER(DISPLAY, monitor, 0, INT_MAX, 0),
    FIELD(DISPLAY, filter, FILTER),
    FIELD(DISPLAY, fit, FIT),
    FIELD(DISPLAY, renderer, RENDERER),
    FIELD(DISPLAY, presenter, PRESENTER),
    FIELD(DISPLAY, gpu_renderer, GPU_RENDERER),
    INTEGER(DISPLAY, gpu_scale, 0, 8, 0),
    FIELD(DISPLAY, upscaler, UPSCALER),
    FIELD(DISPLAY, upscale_quality, UPSCALE_QUALITY),
    FIELD(DISPLAY, fix_flicker, FLICKER),
    NAMED(TOUCH, "enabled", touch_enabled, NUMBER, 0, 1, 1),
    NAMED(TOUCH, "opacity", touch_opacity, NUMBER, 15, 100, 55),
    NAMED(TOUCH, "scale", touch_scale, NUMBER, 50, 150, 100),
    NAMED(TOUCH, "layout", touch_layout, LAYOUT, 0, 0, 0),
    NAMED(TOUCH, "deadzone", touch_deadzone, NUMBER, 0, 50, 20),
    NAMED(TOUCH, "lefty", touch_lefty, NUMBER, 0, 1, 0),
    NAMED(TOUCH, "camera_drag", touch_camera_drag, NUMBER, 0, 1, 0),
    NAMED(TOUCH, "haptic", touch_haptic, NUMBER, 0, 1, 1),
    NAMED(TOUCH, "rotary_gain", touch_rotary_gain, NUMBER, 25, 400, 100),
    NAMED(TOUCH, "rotary_threshold", touch_rotary_threshold, NUMBER, 5, 180, 30),
    NAMED(TOUCH, "rotary_hysteresis", touch_rotary_hysteresis, NUMBER, 0, 90, 8),
    NAMED(TOUCH, "rotary_deadzone", touch_rotary_deadzone, NUMBER, 0, 45, 1),
    NAMED(TOUCH, "rotary_activation", touch_rotary_activation, NUMBER, 0, 100, 35),
    NAMED(TOUCH, "rotary_invert", touch_rotary_invert, NUMBER, 0, 1, 0),
    NAMED(TOUCH, "rotary_camera", touch_rotary_camera, ROTARY_CAMERA, 0, 0, 0),
    NAMED(TOUCH, "rotary_pulse_period", touch_rotary_pulse_period, NUMBER, 2, 120, 8),
    NAMED(TOUCH, "rotary_pulse_duty", touch_rotary_pulse_duty, NUMBER, 5, 100, 50),
    NAMED(MOTION, "enabled", motion_enabled, NUMBER, 0, 1, 0),
    NAMED(MOTION, "mode", motion_mode, MOTION_MODE, 0, 0, 0),
    NAMED(MOTION, "camera_source", motion_camera_source, MOTION_CAMERA_SOURCE, 0, 0, 0),
    NAMED(MOTION, "tilt_sensitivity", motion_tilt_sensitivity, NUMBER, 25, 400, 100),
    NAMED(MOTION, "tilt_full_scale", motion_tilt_full_scale, NUMBER, 10, 80, 30),
    NAMED(MOTION, "tilt_deadzone", motion_tilt_deadzone, NUMBER, 0, 45, 8),
    NAMED(MOTION, "tilt_hysteresis", motion_tilt_hysteresis, NUMBER, 0, 30, 3),
    NAMED(MOTION, "invert_x", motion_invert_x, NUMBER, 0, 1, 0),
    NAMED(MOTION, "invert_y", motion_invert_y, NUMBER, 0, 1, 0),
    NAMED(MOTION, "smoothing_ms", motion_smoothing_ms, NUMBER, 0, 500, 60),
    NAMED(MOTION, "rotation_full_scale", motion_rotation_full_scale, NUMBER, 20, 720, 120),
    NAMED(MOTION, "camera_sensitivity", motion_camera_sensitivity, NUMBER, 25, 400, 100),
    NAMED(MOTION, "camera_threshold", motion_camera_threshold, NUMBER, 5, 100, 35),
    NAMED(MOTION, "camera_hysteresis", motion_camera_hysteresis, NUMBER, 0, 50, 10),
    NAMED(MOTION, "camera_pulse", motion_camera_pulse, NUMBER, 0, 1, 0),
    NAMED(MOTION, "camera_pulse_period", motion_camera_pulse_period, NUMBER, 2, 120, 8),
    NAMED(MOTION, "camera_pulse_duty", motion_camera_pulse_duty, NUMBER, 5, 100, 50),
    NAMED(MOTION, "recenter_on_start", motion_recenter_on_start, NUMBER, 0, 1, 1),
    NAMED(MOTION, "debug", motion_debug, NUMBER, 0, 1, 0),
    NAMED(MOTION, "debug_interval", motion_debug_interval, NUMBER, 1, 600, 30),
    NAMED(MOTION, "gesture_hold_ms", motion_gesture_hold_ms, NUMBER, 20, 500, 90),
    NAMED(MOTION, "lift_button", motion_lift_button, MOTION_BUTTON, 0, 0, 1),
    NAMED(MOTION, "lift_threshold", motion_lift_threshold, NUMBER, 10, 150, 35),
    NAMED(MOTION, "lift_confirm_frames", motion_lift_confirm_frames, NUMBER, 1, 10, 2),
    NAMED(MOTION, "lift_cooldown_ms", motion_lift_cooldown_ms, NUMBER, 50, 2000, 350),
    NAMED(MOTION, "shake_button", motion_shake_button, MOTION_BUTTON, 0, 0, 0),
    NAMED(MOTION, "shake_threshold", motion_shake_threshold, NUMBER, 10, 150, 60),
    NAMED(MOTION, "shake_window_ms", motion_shake_window_ms, NUMBER, 30, 1000, 180),
    NAMED(MOTION, "shake_cooldown_ms", motion_shake_cooldown_ms, NUMBER, 50, 2000, 400),
    NAMED(MOTION, "twist_button", motion_twist_button, MOTION_BUTTON, 0, 0, 0),
    NAMED(MOTION, "twist_threshold", motion_twist_threshold, NUMBER, 15, 360, 90),
    NAMED(MOTION, "twist_cooldown_ms", motion_twist_cooldown_ms, NUMBER, 50, 2000, 400),
    NAMED(MOTION, "flick_button", motion_flick_button, MOTION_BUTTON, 0, 0, 0),
    NAMED(MOTION, "flick_threshold", motion_flick_threshold, NUMBER, 30, 720, 180),
    NAMED(MOTION, "flick_cooldown_ms", motion_flick_cooldown_ms, NUMBER, 50, 2000, 300),
    INTEGER(AUDIO, volume, 0, 100, 100),
    INTEGER(AUDIO, mute, 0, 1, 0),
    FIELD(CARDS, card1, PATH),
    INTEGER(CARDS, card2, 0, 1, 0),
    FIELD(CARDS, card2_path, PATH),
    INTEGER(LAUNCHER, skip, 0, 1, 0),
    RECENT(1), RECENT(2), RECENT(3), RECENT(4), RECENT(5), RECENT(6), RECENT(7), RECENT(8)
};

enum {
    FIXED_FIELDS = sizeof(fields) / sizeof(*fields),
    FIELD_COUNT = FIXED_FIELDS + 2 * PC_USER_BUTTONS
};

static const char *const filters[] = {"nearest", "linear"};
static const char *const fits[] = {"4:3", "integer", "stretch"};
static const char *const presenters[] = {"auto", "sdl", "metal"};
static const char *const gpu_renderers[] = {"soft", "metal", "auto"};
static const char *const upscalers[] = {"off", "fsr1", "metalfx-spatial", "metalfx-temporal"};
static const char *const upscale_qualities[] = {"native", "quality", "balanced", "performance", "ultra-performance"};
static const char *const flicker_modes[] = {"off", "on", "f1", "f2"};
static const char *const touch_layouts[] = {"dpad", "analog", "rotary"};
static const char *const touch_camera_modes[] = {"off", "hold", "pulse"};
static const char *const motion_modes[] = {"off", "camera", "move", "both"};
static const char *const motion_camera_sources[] = {"roll", "twist", "pitch_rate"};
static const char *const motion_buttons[] = {
    "none", "select", "l3", "r3", "start", "up", "right", "down", "left",
    "l2", "r2", "l1", "r1", "triangle", "circle", "cross", "square"
};

const char *pc_user_button_name(int index) {
    return index >= 0 && index < PC_USER_BUTTONS ? buttons[index] : "";
}

void pc_user_config_init(PcUserConfig *config) {
    memset(config, 0, sizeof(*config));
    config->scale = 2;
    config->volume = 100;
    strcpy(config->renderer, "auto");
    strcpy(config->presenter, "auto");
    strcpy(config->gpu_renderer, "soft");
    config->gpu_scale = 0;
    strcpy(config->upscaler, "off");
    strcpy(config->upscale_quality, "quality");
    strcpy(config->fix_flicker, "off");
    config->touch_enabled = 1;
    config->touch_opacity = 55;
    config->touch_scale = 100;
    strcpy(config->touch_layout, "dpad");
    config->touch_deadzone = 20;
    config->touch_lefty = 0;
    config->touch_camera_drag = 0;
    config->touch_haptic = 1;
    config->touch_rotary_gain = 100;
    config->touch_rotary_threshold = 30;
    config->touch_rotary_hysteresis = 8;
    config->touch_rotary_deadzone = 1;
    config->touch_rotary_activation = 35;
    config->touch_rotary_invert = 0;
    strcpy(config->touch_rotary_camera, "hold");
    config->touch_rotary_pulse_period = 8;
    config->touch_rotary_pulse_duty = 50;
    config->motion_enabled = 0;
    strcpy(config->motion_mode, "off");
    strcpy(config->motion_camera_source, "roll");
    config->motion_tilt_sensitivity = 100;
    config->motion_tilt_full_scale = 30;
    config->motion_tilt_deadzone = 8;
    config->motion_tilt_hysteresis = 3;
    config->motion_invert_x = 0;
    config->motion_invert_y = 0;
    config->motion_smoothing_ms = 60;
    config->motion_rotation_full_scale = 120;
    config->motion_camera_sensitivity = 100;
    config->motion_camera_threshold = 35;
    config->motion_camera_hysteresis = 10;
    config->motion_camera_pulse = 0;
    config->motion_camera_pulse_period = 8;
    config->motion_camera_pulse_duty = 50;
    config->motion_recenter_on_start = 1;
    config->motion_debug = 0;
    config->motion_debug_interval = 30;
    config->motion_gesture_hold_ms = 90;
    strcpy(config->motion_lift_button, "cross");
    config->motion_lift_threshold = 35;
    config->motion_lift_confirm_frames = 2;
    config->motion_lift_cooldown_ms = 350;
    strcpy(config->motion_shake_button, "none");
    config->motion_shake_threshold = 60;
    config->motion_shake_window_ms = 180;
    config->motion_shake_cooldown_ms = 400;
    strcpy(config->motion_twist_button, "none");
    config->motion_twist_threshold = 90;
    config->motion_twist_cooldown_ms = 400;
    strcpy(config->motion_flick_button, "none");
    config->motion_flick_threshold = 180;
    config->motion_flick_cooldown_ms = 300;
}

static Field field_at(int index) {
    if (index < FIXED_FIELDS) return fields[index];

    int button = (index - FIXED_FIELDS) % PC_USER_BUTTONS;
    int pad = index >= FIXED_FIELDS + PC_USER_BUTTONS;
    size_t offset = pad ? offsetof(PcUserConfig, gamepad) : offsetof(PcUserConfig, keyboard);
    return (Field){pad ? GAMEPAD : KEYBOARD, buttons[button], BINDING,
                   offset + (size_t)button * PC_USER_BINDING_MAX, 0, 0, 0};
}

static char *trim(char *text) {
    char *end;

    while (isspace((unsigned char)*text)) text++;
    end = text + strlen(text);
    while (end > text && isspace((unsigned char)end[-1])) *--end = 0;
    return text;
}

static void warning(const char *path, unsigned line, const char *key) {
    if (path != NULL) {
        fprintf(stderr, "pc_game: config %s:%u: invalid %s; using default\n", path, line, key);
    }
}

static int number(const char *value, int low, int high) {
    char *end;
    long n;

    if (!isdigit((unsigned char)*value)) return -1;
    errno = 0;
    n = strtol(value, &end, 10);
    return errno != 0 || *end != 0 || n < low || n > high ? -1 : (int)n;
}

static int choice(const char *value, const char *const *names, int count) {
    for (int i = 0; i < count; i++) {
        if (strcmp(value, names[i]) == 0) return i;
    }
    return -1;
}

/* Quoted paths use \", \\, \n, \r and \t. A nonquoted path keeps its interior bytes literally. */
static int unquote(const char *value, char decoded[PC_USER_PATH_MAX]) {
    size_t n = 0;

    for (size_t i = 1; value[i] != 0; i++) {
        char c = value[i];
        if (c == '"') {
            decoded[n] = 0;
            return value[i + 1] == 0 ? 0 : -1;
        }
        if (c == '\\') {
            c = value[++i];
            switch (c) {
                case 'n': c = '\n'; break;
                case 'r': c = '\r'; break;
                case 't': c = '\t'; break;
                case '\\': case '"': break;
                default: return -1;
            }
        }
        if (n + 1 == PC_USER_PATH_MAX) return -1;
        decoded[n++] = c;
    }
    return -1;
}

static int parse_path(const char *path, const char *value, char *out, int quotes, int empty_ok) {
    char decoded[PC_USER_PATH_MAX];

    *out = 0;
    if (quotes && *value == '"') {
        if (unquote(value, decoded) != 0) return 0;
        value = decoded;
    }
    if (*value == 0) return empty_ok;
    if (pc_user_disc_path(path, value, out, PC_USER_PATH_MAX) == 0) return 1;
    *out = 0;
    return 0;
}

static int apply_value(PcUserConfig *config, Field field, const char *path, const char *value, int quoted_disc) {
    /* A native config member at its offsetof, with the type from the matching field entry. */
    void *out = (char *)config + field.offset;
    int i;

    switch (field.kind) {
        case NUMBER:
            i = number(value, field.low, field.high);
            *(int *)out = i < 0 ? field.fallback : i;
            return i >= 0 || (field.low > field.fallback && strcmp(value, "0") == 0);
        case FULLSCREEN:
            i = strcmp(value, "true") == 0 || strcmp(value, "1") == 0;
            *(int *)out = i;
            return i || strcmp(value, "false") == 0 || strcmp(value, "0") == 0;
        case FILTER:
            i = choice(value, filters, sizeof(filters) / sizeof(*filters));
            *(PcUserFilter *)out = i < 0 ? PC_USER_FILTER_NEAREST : (PcUserFilter)i;
            return i >= 0;
        case FIT:
            i = choice(value, fits, sizeof(fits) / sizeof(*fits));
            *(PcUserFit *)out = i < 0 ? PC_USER_FIT_4_3 : (PcUserFit)i;
            return i >= 0;
        case RENDERER:
            i = strlen(value) < PC_USER_RENDERER_MAX && pc_user_renderer_available(value);
            strcpy(out, i ? value : "auto");
            return i;
        case PRESENTER:
            i = choice(value, presenters, sizeof(presenters) / sizeof(*presenters));
            strcpy(out, i < 0 ? "auto" : value);
            return i >= 0;
        case GPU_RENDERER:
            i = choice(value, gpu_renderers, sizeof(gpu_renderers) / sizeof(*gpu_renderers));
            strcpy(out, i < 0 ? "soft" : value);
            return i >= 0;
        case UPSCALER:
            i = choice(value, upscalers, sizeof(upscalers) / sizeof(*upscalers));
            strcpy(out, i < 0 ? "off" : value);
            return i >= 0;
        case UPSCALE_QUALITY:
            i = choice(value, upscale_qualities, sizeof(upscale_qualities) / sizeof(*upscale_qualities));
            strcpy(out, i < 0 ? "quality" : value);
            return i >= 0;
        case FLICKER:
            i = choice(value, flicker_modes, sizeof(flicker_modes) / sizeof(*flicker_modes));
            strcpy(out, i < 0 ? "off" : value);
            return i >= 0;
        case LAYOUT:
            i = choice(value, touch_layouts, sizeof(touch_layouts) / sizeof(*touch_layouts));
            strcpy(out, i < 0 ? "dpad" : value);
            return i >= 0;
        case ROTARY_CAMERA:
            i = choice(value, touch_camera_modes, sizeof(touch_camera_modes) / sizeof(*touch_camera_modes));
            strcpy(out, i < 0 ? "hold" : value);
            return i >= 0;
        case MOTION_MODE:
            i = choice(value, motion_modes, sizeof(motion_modes) / sizeof(*motion_modes));
            strcpy(out, i < 0 ? "off" : value);
            return i >= 0;
        case MOTION_CAMERA_SOURCE:
            i = choice(value, motion_camera_sources, sizeof(motion_camera_sources) / sizeof(*motion_camera_sources));
            strcpy(out, i < 0 ? "roll" : value);
            return i >= 0;
        case MOTION_BUTTON: {
            const char *fallback = field.fallback ? "cross" : "none";

            i = choice(value, motion_buttons, sizeof(motion_buttons) / sizeof(*motion_buttons));
            strcpy(out, i < 0 ? fallback : value);
            return i >= 0;
        }
        case DISC:
            return parse_path(path, value, out, quoted_disc, quoted_disc && *value == '"');
        case PATH:
            return parse_path(path, value, out, 1, 1);
        case BINDING:
            if (strcmp(value, "default") == 0) {
                *(char *)out = 0;
                return 1;
            }
            i = *value != 0 && strlen(value) < PC_USER_BINDING_MAX;
            strcpy(out, i ? value : "");
            return i;
    }
    return 0;
}

typedef struct ConfigLine {
    struct ConfigLine *next;
    size_t length, start, end;
    int key, quoted_disc, section_anchor;
    char text[];
} ConfigLine;

typedef struct {
    ConfigLine *first;
    ConfigLine *keys[FIELD_COUNT];
    ConfigLine *sections[SECTION_COUNT];
    const char *eol;
} ConfigFile;

typedef struct {
    Section section;
    int quoted_disc;
} ParseState;

/* The writer records the effective assignment of each key and byte offsets around its value. Earlier duplicates
 * remain untouched. The same parse also finds where to append keys to the last occurrence of each section. */
static void parse_line(PcUserConfig *config, ParseState *state, const char *path, unsigned lineno, int warn,
                       const char *raw, size_t len, ConfigLine *line) {
    char buf[INI_LINE_MAX], *key, *eq, *value;
    const char *diag = warn ? path : NULL;
    int field_index;
    int quoted_disc = state->quoted_disc;

    state->quoted_disc = 0;
    if (len && raw[len - 1] == '\n') len--;
    if (len >= sizeof(buf) || memchr(raw, 0, len) != NULL ||
        (len >= LEGACY_LINE_MAX && !quoted_disc && state->section <= GAMEPAD)) {
        warning(diag, lineno, "line (too long or contains NUL)");
        return;
    }
    memcpy(buf, raw, len);
    buf[len] = 0;
    /* Keep CRLF outside the value span, including for empty assignments. */
    if (len && buf[len - 1] == '\r') buf[len - 1] = 0;
    key = trim(buf);
    if (strcmp(key, QUOTED_DISC) == 0) state->quoted_disc = 1;
    if (*key == 0 || *key == '#' || *key == ';') return;
    if (*key == '[') {
        size_t length = strlen(key);

        state->section = UNKNOWN_SECTION;
        if (length >= 2 && key[length - 1] == ']') {
            key[length - 1] = 0;
            int i = choice(++key, sections, SECTION_COUNT);
            if (i >= 0) state->section = (Section)i;
        }
        if (state->section == UNKNOWN_SECTION) warning(diag, lineno, "section");
        else if (line != NULL) line->section_anchor = 1;
        return;
    }
    eq = strchr(key, '=');
    if (eq == NULL) {
        warning(diag, lineno, "line (expected key=value)");
        return;
    }
    if (line != NULL) line->section_anchor = 1;
    *eq++ = 0;
    key = trim(key);
    value = trim(eq);
    for (field_index = 0; field_index < FIELD_COUNT; field_index++) {
        Field field = field_at(field_index);
        if (field.section != state->section || strcmp(field.name, key) != 0) continue;
        if (line != NULL) {
            line->key = field_index;
            line->start = (size_t)(value - buf);
            line->end = line->start + strlen(value);
        }
        if (line != NULL) line->quoted_disc = quoted_disc;
        if (!apply_value(config, field, path, value, quoted_disc)) warning(diag, lineno, key);
        return;
    }
    warning(diag, lineno, key);
}

static int read_config(FILE *file, const char *path, PcUserConfig *config, ConfigFile *preserve) {
    char *raw = NULL;
    size_t capacity = 0;
    ssize_t len;
    ConfigLine **append = preserve != NULL ? &preserve->first : NULL;
    ParseState state = {GAME, 0};
    unsigned lineno = 0;

    while ((len = getline(&raw, &capacity, file)) >= 0) {
        ConfigLine *line = NULL;
        if (preserve != NULL) {
            line = malloc(sizeof(*line) + (size_t)len);
            if (line == NULL) break;
            *line = (ConfigLine){.length = (size_t)len, .key = -1};
            memcpy(line->text, raw, (size_t)len);
            *append = line;
            append = &line->next;
            if (preserve->eol == NULL && len && raw[len - 1] == '\n') {
                preserve->eol = len >= 2 && raw[len - 2] == '\r' ? "\r\n" : "\n";
            }
        }
        parse_line(config, &state, path, ++lineno, preserve == NULL, raw, (size_t)len, line);
        if (preserve != NULL) {
            if (line->section_anchor && state.section < SECTION_COUNT) preserve->sections[state.section] = line;
            if (line->key >= 0) preserve->keys[line->key] = line;
        }
    }
    free(raw);
    return ferror(file) || len >= 0 || !feof(file) ? -1 : 0;
}

int pc_user_config_parse(FILE *file, const char *path, PcUserConfig *config) {
    return read_config(file, path, config, NULL);
}

static const char config_template[] =
    "# Mega Man Legends PC player settings; see docs/playing.md\n"
    "[game]\n# disc=/absolute/path/to/your/disc.chd\n"
    "scale=2\nfullscreen=false\n# audio_latency=67\n\n"
    "[keyboard]\n# cross=Z\n\n[gamepad]\n# cross=south\n\n"
    "[display]\n# monitor=0\n# filter=nearest\n# fit=4:3\n# renderer=auto\n# presenter=auto\n# gpu_renderer=soft\n# gpu_scale=0\n# upscaler=off\n# upscale_quality=quality\n# fix_flicker=off\n\n"
    "[touch]\n# enabled=1\n# opacity=55\n# scale=100\n# layout=dpad\n# deadzone=20\n# lefty=0\n# camera_drag=0\n# haptic=1\n"
    "# rotary_gain=100\n# rotary_threshold=30\n# rotary_hysteresis=8\n# rotary_deadzone=1\n"
    "# rotary_activation=35\n# rotary_invert=0\n# rotary_camera=hold\n"
    "# rotary_pulse_period=8\n# rotary_pulse_duty=50\n\n"
    "[motion]\n# enabled=0\n# mode=off\n# camera_source=roll\n"
    "# tilt_sensitivity=100\n# tilt_full_scale=30\n# tilt_deadzone=8\n# tilt_hysteresis=3\n"
    "# invert_x=0\n# invert_y=0\n# smoothing_ms=60\n# rotation_full_scale=120\n"
    "# camera_sensitivity=100\n# camera_threshold=35\n# camera_hysteresis=10\n"
    "# camera_pulse=0\n# camera_pulse_period=8\n# camera_pulse_duty=50\n"
    "# recenter_on_start=1\n# debug=0\n# debug_interval=30\n# gesture_hold_ms=90\n"
    "# lift_button=cross\n# lift_threshold=35\n# lift_confirm_frames=2\n# lift_cooldown_ms=350\n"
    "# shake_button=none\n# shake_threshold=60\n# shake_window_ms=180\n# shake_cooldown_ms=400\n"
    "# twist_button=none\n# twist_threshold=90\n# twist_cooldown_ms=400\n"
    "# flick_button=none\n# flick_threshold=180\n# flick_cooldown_ms=300\n\n"
    "[audio]\n# volume=100\n# mute=0\n\n"
    "[cards]\n# card1=\n# card2=0\n# card2_path=\n\n"
    "[launcher]\n# skip=0\n# recent1=\n# recent2=\n# recent3=\n# recent4=\n"
    "# recent5=\n# recent6=\n# recent7=\n# recent8=\n";

int pc_user_config_load(const char *path, PcUserConfig *config, int *created, char *err, size_t size) {
    FILE *file;
    int result;

    pc_user_config_init(config);
    if (created != NULL) *created = 0;
    file = fopen(path, "rb");
    if (file == NULL && errno == ENOENT) {
        if (created == NULL) return 0;
        if (pc_user_ensure_parent(path, err, size) != 0) return -1;
        file = fopen(path, "wx");
        if (file != NULL) {
            result = fputs(config_template, file);
            if (fclose(file) != 0 || result == EOF) {
                snprintf(err, size, "cannot write config %s", path);
                return -1;
            }
            *created = 1;
            return 0;
        }
        if (errno == EEXIST) file = fopen(path, "rb");
    }
    if (file == NULL) {
        snprintf(err, size, "cannot open config %s: %s", path, strerror(errno));
        return -1;
    }
    result = pc_user_config_parse(file, path, config);
    if (fclose(file) != 0 || result != 0) {
        snprintf(err, size, "cannot read config %s", path);
        return -1;
    }
    return 0;
}

void pc_user_config_add_recent(PcUserConfig *config, const char *disc) {
    char resolved[PC_USER_PATH_MAX], previous[PC_USER_PATH_MAX];
    size_t count = 0;

    if (pc_user_resolve_path(disc, resolved) != 0) return;
    for (size_t i = 0; i < PC_USER_RECENT_MAX && count < PC_USER_RECENT_MAX - 1; i++) {
        const char *entry = config->recent[i];
        if (*entry == 0 ||
            (pc_user_resolve_path(entry, previous) == 0 && strcmp(resolved, previous) == 0)) continue;
        if (i != count) strcpy(config->recent[count], entry);
        count++;
    }
    memmove(config->recent[1], config->recent[0], count * sizeof(config->recent[0]));
    strcpy(config->recent[0], resolved);
    for (size_t i = count + 1; i < PC_USER_RECENT_MAX; i++) config->recent[i][0] = 0;
}

static int path_needs_quotes(const char *value) {
    size_t len = strlen(value);
    return len && (isspace((unsigned char)*value) || isspace((unsigned char)value[len - 1]) ||
                   strpbrk(value, "\r\n") != NULL);
}

static void quote_path(char out[INI_LINE_MAX], const char *value) {
    size_t n = 0;
    out[n++] = '"';
    for (; *value != 0; value++) {
        char c = *value;
        switch (c) {
            case '\n': out[n++] = '\\'; c = 'n'; break;
            case '\r': out[n++] = '\\'; c = 'r'; break;
            case '\t': out[n++] = '\\'; c = 't'; break;
            case '\\': case '"': out[n++] = '\\'; break;
        }
        out[n++] = c;
    }
    out[n++] = '"';
    out[n] = 0;
}

/* Convert model values to comparable text first. Path quoting is applied only when writing. */
static int value_text(const PcUserConfig *config, Field field, char out[INI_LINE_MAX]) {
    const void *src = (const char *)config + field.offset;
    const char *value = src;
    size_t capacity;
    int n;

    switch (field.kind) {
        case NUMBER:
            n = *(const int *)src;
            if (n != field.fallback && (n < field.low || n > field.high)) return -1;
            snprintf(out, INI_LINE_MAX, "%d", n);
            return 0;
        case FULLSCREEN:
            n = *(const int *)src;
            if (n != 0 && n != 1) return -1;
            strcpy(out, n ? "true" : "false");
            return 0;
        case FILTER:
            n = *(const PcUserFilter *)src;
            if ((unsigned)n >= sizeof(filters) / sizeof(*filters)) return -1;
            strcpy(out, filters[n]);
            return 0;
        case FIT:
            n = *(const PcUserFit *)src;
            if ((unsigned)n >= sizeof(fits) / sizeof(*fits)) return -1;
            strcpy(out, fits[n]);
            return 0;
        case RENDERER:
            capacity = PC_USER_RENDERER_MAX;
            break;
        case PRESENTER:
            capacity = PC_USER_PRESENTER_MAX;
            break;
        case GPU_RENDERER:
            capacity = PC_USER_GPU_RENDERER_MAX;
            break;
        case UPSCALER:
            capacity = PC_USER_UPSCALER_MAX;
            break;
        case UPSCALE_QUALITY:
            capacity = PC_USER_UPSCALE_QUALITY_MAX;
            break;
        case FLICKER:
            capacity = PC_USER_FLICKER_MAX;
            break;
        case LAYOUT:
        case ROTARY_CAMERA:
        case MOTION_MODE:
        case MOTION_CAMERA_SOURCE:
        case MOTION_BUTTON:
            capacity = PC_USER_TOUCH_LAYOUT_MAX;
            break;
        case BINDING:
            capacity = PC_USER_BINDING_MAX;
            break;
        default:
            capacity = PC_USER_PATH_MAX;
            break;
    }
    if (memchr(value, 0, capacity) == NULL) return -1;
    if (field.kind == RENDERER && !pc_user_renderer_available(value)) return -1;
    if (field.kind == PRESENTER && choice(value, presenters, sizeof(presenters) / sizeof(*presenters)) < 0) return -1;
    if (field.kind == GPU_RENDERER && choice(value, gpu_renderers, sizeof(gpu_renderers) / sizeof(*gpu_renderers)) < 0) return -1;
    if (field.kind == UPSCALER && choice(value, upscalers, sizeof(upscalers) / sizeof(*upscalers)) < 0) return -1;
    if (field.kind == UPSCALE_QUALITY && choice(value, upscale_qualities, sizeof(upscale_qualities) / sizeof(*upscale_qualities)) < 0) return -1;
    if (field.kind == FLICKER && choice(value, flicker_modes, sizeof(flicker_modes) / sizeof(*flicker_modes)) < 0) return -1;
    if (field.kind == LAYOUT && choice(value, touch_layouts, sizeof(touch_layouts) / sizeof(*touch_layouts)) < 0) return -1;
    if (field.kind == ROTARY_CAMERA && choice(value, touch_camera_modes, sizeof(touch_camera_modes) / sizeof(*touch_camera_modes)) < 0) return -1;
    if (field.kind == MOTION_MODE && choice(value, motion_modes, sizeof(motion_modes) / sizeof(*motion_modes)) < 0) return -1;
    if (field.kind == MOTION_CAMERA_SOURCE && choice(value, motion_camera_sources, sizeof(motion_camera_sources) / sizeof(*motion_camera_sources)) < 0) return -1;
    if (field.kind == MOTION_BUTTON && choice(value, motion_buttons, sizeof(motion_buttons) / sizeof(*motion_buttons)) < 0) return -1;
    if (field.kind == BINDING && path_needs_quotes(value)) return -1;
    strcpy(out, field.kind == BINDING && !*value ? "default" : value);
    return 0;
}

static int find_option(const char *section_name, const char *key) {
    int section, i;

    if (section_name == NULL || key == NULL) return -1;
    section = choice(section_name, sections, SECTION_COUNT);
    if (section < 0) return -1;
    for (i = 0; i < FIELD_COUNT; i++) {
        Field field = field_at(i);
        if (field.section == (Section)section && strcmp(field.name, key) == 0) return i;
    }
    return -1;
}

int pc_user_config_get_option(const PcUserConfig *config, const char *section, const char *key, char *out, size_t size) {
    int index = find_option(section, key);
    char text[INI_LINE_MAX];
    int n;

    if (config == NULL || index < 0 || out == NULL || size == 0) return -1;
    if (value_text(config, field_at(index), text) != 0) return -1;
    n = snprintf(out, size, "%s", text);
    return n < 0 || (size_t)n >= size ? -1 : 0;
}

int pc_user_config_set_option(PcUserConfig *config, const char *section, const char *key, const char *value) {
    int index = find_option(section, key);
    PcUserConfig next;
    Field field;

    if (config == NULL || value == NULL || index < 0) return -1;
    field = field_at(index);
    /* DISC/PATH need a config directory to resolve relative paths; the settings registry does not expose them. */
    if (field.kind == DISC || field.kind == PATH) return -1;
    next = *config;
    if (!apply_value(&next, field, "", value, 0)) return -1;
    if (value_text(&next, field, (char[INI_LINE_MAX]){0}) != 0) return -1;
    *config = next;
    return 0;
}

int pc_user_config_reset_option(PcUserConfig *config, const char *section, const char *key) {
    PcUserConfig defaults;
    char text[INI_LINE_MAX];
    int index = find_option(section, key);

    if (config == NULL || index < 0) return -1;
    pc_user_config_init(&defaults);
    if (value_text(&defaults, field_at(index), text) != 0) return -1;
    return pc_user_config_set_option(config, section, key, text);
}

typedef struct {
    char *values[FIELD_COUNT];
    FILE *file;
    const char *eol;
    int at_line_start;
} ConfigWrite;

static void begin_line(ConfigWrite *out) {
    if (!out->at_line_start) fputs(out->eol, out->file);
    out->at_line_start = 1;
}

static void write_value(ConfigWrite *out, const char *value, int quoted) {
    if (quoted) {
        char quoted[INI_LINE_MAX];
        quote_path(quoted, value);
        fputs(quoted, out->file);
    } else {
        fputs(value, out->file);
    }
}

static int quote_value(ConfigWrite *out, Field field, const char *value, int marked) {
    if (field.kind == PATH) return path_needs_quotes(value) || *value == '"';
    if (field.kind != DISC) return 0;
    if (marked) return 1;
    if (path_needs_quotes(value) || *value == 0) {
        begin_line(out);
        fprintf(out->file, "%s%s", QUOTED_DISC, out->eol);
        return 1;
    }
    return 0;
}

static void append_keys(ConfigWrite *out, const ConfigFile *source, Section section, int header) {
    for (int i = 0; i < FIELD_COUNT; i++) {
        Field field = field_at(i);
        if (field.section != section || source->keys[i] != NULL || out->values[i] == NULL) continue;

        begin_line(out);
        if (header) {
            fprintf(out->file, "# %s%s[%s]%s", section_comments[section], out->eol, sections[section], out->eol);
            header = 0;
        }
        int quoted = quote_value(out, field, out->values[i], 0);
        fprintf(out->file, "%s=", field.name);
        write_value(out, out->values[i], quoted);
        fputs(out->eol, out->file);
    }
}

static void write_config(const ConfigFile *source, ConfigWrite *out) {
    for (ConfigLine *line = source->first; line != NULL; line = line->next) {
        int key = line->key;
        if (key >= 0 && source->keys[key] == line && out->values[key] != NULL) {
            Field field = field_at(key);
            int quoted = quote_value(out, field, out->values[key], line->quoted_disc);
            fwrite(line->text, 1, line->start, out->file);
            write_value(out, out->values[key], quoted);
            fwrite(line->text + line->end, 1, line->length - line->end, out->file);
        } else {
            fwrite(line->text, 1, line->length, out->file);
        }
        out->at_line_start = line->text[line->length - 1] == '\n';
        for (int s = 0; s < SECTION_COUNT; s++) {
            if (source->sections[s] == line) append_keys(out, source, (Section)s, 0);
        }
    }
    for (int s = 0; s < SECTION_COUNT; s++) {
        if (source->sections[s] == NULL) append_keys(out, source, (Section)s, 1);
    }
}

static int replace_config(const char *path, const ConfigFile *source, ConfigWrite *out, mode_t mode, int use_template) {
    char tmp[PC_USER_PATH_MAX];
    const char *slash = strrchr(path, '/');
    int prefix = slash == NULL ? 0 : (int)(slash - path);
    if (slash != NULL) ++prefix;
    int n = snprintf(tmp, sizeof(tmp), "%.*s.mml-config.XXXXXX", prefix, path);
    if (n < 0 || (size_t)n >= sizeof(tmp)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    int fd = mkstemp(tmp);
    if (fd < 0) return -1;

    int saved = 0;
    out->file = fdopen(fd, "wb");
    if (out->file == NULL) {
        saved = errno;
        close(fd);
    } else {
        if (use_template) fputs(config_template, out->file);
        else write_config(source, out);
        if (ferror(out->file) || fflush(out->file) != 0 || fchmod(fd, mode) != 0 || fsync(fd) != 0) {
            saved = errno ? errno : EIO;
        }
        if (fclose(out->file) != 0 && saved == 0) saved = errno;
    }
    if (saved == 0 && rename(tmp, path) == 0) return 0;

    if (saved == 0) saved = errno;
    unlink(tmp);
    errno = saved;
    return -1;
}

int pc_user_config_save(const char *path, const PcUserConfig *config, char *err, size_t size) {
    PcUserConfig before;
    ConfigFile source = {0};
    ConfigWrite out = {.at_line_start = 1};
    struct stat link;
    char *target = NULL;
    if (lstat(path, &link) == 0 && S_ISLNK(link.st_mode)) {
        target = realpath(path, NULL);
        if (target == NULL) {
            snprintf(err, size, "cannot resolve config %s: %s", path, strerror(errno));
            return -1;
        }
    }
    const char *destination = target != NULL ? target : path;
    FILE *file = fopen(destination, "rb");
    int result = -1, changed = 0, exists = file != NULL;
    mode_t mode = 0600;

    pc_user_config_init(&before);
    if (exists) {
        struct stat st;
        int read_ok = fstat(fileno(file), &st) == 0 && read_config(file, path, &before, &source) == 0;
        if (fclose(file) != 0 || !read_ok) {
            snprintf(err, size, "cannot read config %s", path);
            goto done;
        }
        mode = st.st_mode & 0777;
    } else if (errno != ENOENT) {
        snprintf(err, size, "cannot open config %s: %s", path, strerror(errno));
        goto done;
    }
    for (int i = 0; i < FIELD_COUNT; i++) {
        Field field = field_at(i);
        char old[INI_LINE_MAX], value[INI_LINE_MAX];

        if (value_text(config, field, value) != 0 || value_text(&before, field, old) != 0) {
            snprintf(err, size, "invalid config value for %s.%s", sections[field.section], field.name);
            goto done;
        }
        if (strcmp(value, old) == 0) continue;
        out.values[i] = strdup(value);
        if (out.values[i] == NULL) {
            snprintf(err, size, "out of memory saving config");
            goto done;
        }
        changed = 1;
    }
    if (exists && !changed) {
        result = 0;
        goto done;
    }
    if (!exists && pc_user_ensure_parent(path, err, size) != 0) goto done;

    out.eol = source.eol != NULL ? source.eol : "\n";
    result = replace_config(destination, &source, &out, mode, !changed);
    if (result != 0) snprintf(err, size, "cannot save config %s: %s", path, strerror(errno));

done:
    free(target);
    for (int i = 0; i < FIELD_COUNT; i++) free(out.values[i]);
    while (source.first != NULL) {
        ConfigLine *line = source.first;
        source.first = line->next;
        free(line);
    }
    return result;
}
