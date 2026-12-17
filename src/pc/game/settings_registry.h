#ifndef PC_SETTINGS_REGISTRY_H
#define PC_SETTINGS_REGISTRY_H

/* Generic settings/option registry (issue #34): pure C metadata, defaults, validation and live-apply dispatch over
 * the player config.ini fields. The native iOS settings panel and the desktop ImGui launcher both render their
 * controls from this table, so labels, ranges, choices, defaults and live/restart classification cannot drift between
 * them. Validation and saving remain authoritative in user_config.c (and the touch/motion config APIs for those
 * sections); this layer only describes and dispatches them. No SDL, UIKit or ImGui headers. */

#include "user_config.h"
#include "../runtime/touch_pad.h"
#include "../runtime/motion_pad.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PC_SETTING_KIND_BOOL = 0,
    PC_SETTING_KIND_INT,
    PC_SETTING_KIND_FLOAT,   /* reserved for future float options; renderers support it generically */
    PC_SETTING_KIND_ENUM,
    PC_SETTING_KIND_ACTION,
    PC_SETTING_KIND_TEXT
} PcSettingKind;

typedef enum {
    PC_SETTING_APPLY_LIVE = 0, /* safe to apply while the game runs (touch/motion/audio gain) */
    PC_SETTING_APPLY_RESTART   /* takes effect on the next launch (renderer/upscaler/scale/fit/disc) */
} PcSettingApply;

typedef enum {
    PC_SETTING_SECTION_TOUCH = 0,
    PC_SETTING_SECTION_MOTION,
    PC_SETTING_SECTION_DISPLAY,
    PC_SETTING_SECTION_AUDIO,
    PC_SETTING_SECTION_SYSTEM,
    PC_SETTING_SECTION_COUNT
} PcSettingSectionId;

typedef enum {
    PC_SETTING_ACTION_NONE = 0,
    PC_SETTING_ACTION_RECENTER_MOTION,
    PC_SETTING_ACTION_REPLACE_DISC
} PcSettingAction;

typedef struct {
    int section;              /* PcSettingSectionId */
    const char *id;           /* stable short id: "touch", "motion", "display", "audio", "system" */
    const char *title;        /* "Controls / Touch", ... */
    const char *subtitle;     /* one-line description */
} PcSettingSectionDescriptor;

typedef struct {
    int section;              /* PcSettingSectionId */
    const char *ini_section;  /* config.ini section name, or "" for an action */
    const char *key;          /* config.ini key name, or a stable action key */
    const char *label;        /* human label for the UIs */
    const char *group;        /* visual group header inside a section ("" for none) */
    PcSettingKind kind;
    PcSettingApply apply;
    int min, max, step;       /* integer/float range; 0/0/0 when unbounded or not numeric */
    const char *default_value;
    const char *const *choices; /* enum choice labels/values, NULL when not an enum */
    int choice_count;
    const char *unit;         /* suffix shown beside a numeric value (e.g. "%", "ms", "deg"); may be "" */
    PcSettingAction action;   /* PC_SETTING_ACTION_* for ACTION descriptors */
    const char *help;         /* one-line explanation/accessibility hint */
} PcSettingDescriptor;

int pc_settings_section_count(void);
const PcSettingSectionDescriptor *pc_settings_section(int section);
int pc_settings_count(void);
const PcSettingDescriptor *pc_settings_at(int index);
/* Find a descriptor by config.ini section/key, or by action key when ini_section is "system"/""; -1 if unknown. */
int pc_settings_find(const char *ini_section, const char *key);
const PcSettingDescriptor *pc_settings_find_action(int action);
int pc_settings_action_index(int action);

/* Current value as canonical text (0), or -1 for an unknown/non-value descriptor or invalid stored value. */
int pc_settings_get(const PcUserConfig *config, int index, char *out, size_t size);
/* Validate and set one option; returns 0 on success, -1 on unknown/invalid value with config unchanged. */
int pc_settings_set(PcUserConfig *config, int index, const char *value);
/* Reset one option (or one whole section) to its user_config.c default; 0 or -1. */
int pc_settings_reset(PcUserConfig *config, int index);
int pc_settings_reset_section(PcUserConfig *config, int section);
/* Reset every registry option to its default, preserving disc/card paths, recents and input bindings. */
void pc_settings_reset_all(PcUserConfig *config);
/* Check every registry option's current value against the validators; 0 valid, -1 with a message. */
int pc_settings_valid(const PcUserConfig *config, char *err, size_t size);
/* Load from config.ini (missing file -> defaults, does not create) and save atomically through user_config.c. */
int pc_settings_load(const char *path, PcUserConfig *config, char *err, size_t size);
int pc_settings_save(const char *path, const PcUserConfig *config, char *err, size_t size);

int pc_settings_is_live(int index);
int pc_settings_is_restart(int index);

/* Convert [touch]/[motion] options into the pure-C runtime configs (same validation defaults as video.c). */
PcTouchConfig pc_settings_touch_config(const PcUserConfig *config);
PcMotionConfig pc_settings_motion_config(const PcUserConfig *config);

/* Optional callbacks for live apply. A NULL callback is a successful no-op for that domain. */
typedef struct {
    void *user;
    int (*apply_touch)(void *user, const PcTouchConfig *config);
    int (*apply_motion)(void *user, const PcMotionConfig *config);
    int (*apply_audio)(void *user, int volume, int mute);
} PcSettingsApplyOps;

typedef struct {
    int applied;          /* 1 if a live callback was called successfully */
    int restart_required; /* 1 when the changed option only takes effect on the next launch */
    int section;
    int index;
} PcSettingsApplyResult;

/* Apply one changed option (or all live domains when index < 0); 0 or -1 if a callback failed. */
int pc_settings_apply(const PcUserConfig *config, int index, const PcSettingsApplyOps *ops,
                      PcSettingsApplyResult *result);
int pc_settings_apply_all(const PcUserConfig *config, const PcSettingsApplyOps *ops,
                          PcSettingsApplyResult *result);

#ifdef __cplusplus
}
#endif

#endif /* PC_SETTINGS_REGISTRY_H */
