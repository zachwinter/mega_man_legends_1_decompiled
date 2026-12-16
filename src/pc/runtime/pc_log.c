/* Structured runtime logging: see pc_log.h. */
#include "pc_log.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#include <windows.h>
#define strcasecmp _stricmp
#else
#include <strings.h>
#endif

#define PC_LOG_MAX_TAGS 48
#define PC_LOG_TAG_LEN 24
#define PC_LOG_LINE_MAX 2048

typedef struct {
    char tag[PC_LOG_TAG_LEN];
    PcLogLevel level;
} TagLevel;

static PcLogLevel default_level = PC_LOG_WARN;
static TagLevel tag_levels[PC_LOG_MAX_TAGS];
static int tag_count;
static int initialized;

static double now_seconds(void) {
#if defined(_WIN32)
    return (double)GetTickCount64() / 1000.0;
#else
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return (double)ts.tv_sec + (double)ts.tv_nsec / 1000000000.0;
    }
    return (double)clock() / (double)CLOCKS_PER_SEC;
#endif
}

PcLogLevel pc_log_parse_level(const char *name) {
    if (name == NULL) return PC_LOG_OFF;
    if (strcasecmp(name, "trace") == 0) return PC_LOG_TRACE;
    if (strcasecmp(name, "debug") == 0) return PC_LOG_DEBUG;
    if (strcasecmp(name, "info") == 0) return PC_LOG_INFO;
    if (strcasecmp(name, "warn") == 0 || strcasecmp(name, "warning") == 0) return PC_LOG_WARN;
    if (strcasecmp(name, "error") == 0 || strcasecmp(name, "err") == 0) return PC_LOG_ERROR;
    if (strcasecmp(name, "off") == 0 || strcasecmp(name, "none") == 0) return PC_LOG_OFF;
    return PC_LOG_OFF;
}

static int parse_level_strict(const char *name, PcLogLevel *out) {
    if (name == NULL) return -1;
    if (strcasecmp(name, "trace") == 0) { *out = PC_LOG_TRACE; return 0; }
    if (strcasecmp(name, "debug") == 0) { *out = PC_LOG_DEBUG; return 0; }
    if (strcasecmp(name, "info") == 0) { *out = PC_LOG_INFO; return 0; }
    if (strcasecmp(name, "warn") == 0 || strcasecmp(name, "warning") == 0) { *out = PC_LOG_WARN; return 0; }
    if (strcasecmp(name, "error") == 0 || strcasecmp(name, "err") == 0) { *out = PC_LOG_ERROR; return 0; }
    if (strcasecmp(name, "off") == 0 || strcasecmp(name, "none") == 0) { *out = PC_LOG_OFF; return 0; }
    return -1;
}

const char *pc_log_level_name(PcLogLevel level) {
    switch (level) {
    case PC_LOG_TRACE: return "TRACE";
    case PC_LOG_DEBUG: return "DEBUG";
    case PC_LOG_INFO: return "INFO";
    case PC_LOG_WARN: return "WARN";
    case PC_LOG_ERROR: return "ERROR";
    default: return "OFF";
    }
}

void pc_log_set_level(PcLogLevel level) {
    default_level = level;
}

void pc_log_set_tag_level(const char *tag, PcLogLevel level) {
    int i;

    if (tag == NULL || tag[0] == 0 || strcmp(tag, "*") == 0) {
        default_level = level;
        return;
    }
    for (i = 0; i < tag_count; i++) {
        if (strcmp(tag_levels[i].tag, tag) == 0) {
            tag_levels[i].level = level;
            return;
        }
    }
    if (tag_count < PC_LOG_MAX_TAGS) {
        snprintf(tag_levels[tag_count].tag, sizeof(tag_levels[tag_count].tag), "%s", tag);
        tag_levels[tag_count].level = level;
        tag_count++;
    }
}

PcLogLevel pc_log_level_for(const char *tag) {
    int i;

    if (!initialized) pc_log_init();
    if (tag != NULL) {
        for (i = 0; i < tag_count; i++) {
            if (strcmp(tag_levels[i].tag, tag) == 0) return tag_levels[i].level;
        }
    }
    return default_level;
}

int pc_log_parse_filter(const char *spec) {
    char copy[512];
    char *save = NULL;
    char *tok;
    int rc = 0;

    if (spec == NULL) return 0;
    if (strlen(spec) >= sizeof(copy)) return -1;
    strcpy(copy, spec);
    for (tok = strtok_r(copy, ", \t", &save); tok != NULL; tok = strtok_r(NULL, ", \t", &save)) {
        char *eq = strchr(tok, '=');
        PcLogLevel level;

        if (eq == NULL) {
            if (parse_level_strict(tok, &level) != 0) {
                rc = -1;
                continue;
            }
            default_level = level;
        } else {
            *eq = 0;
            if (tok[0] == 0 || parse_level_strict(eq + 1, &level) != 0) {
                rc = -1;
                continue;
            }
            pc_log_set_tag_level(tok, level);
        }
    }
    return rc;
}

void pc_log_init(void) {
    const char *env;
    int i;

    if (initialized) return;
    initialized = 1;
    tag_count = 0;
#ifdef PC_IOS
    default_level = PC_LOG_INFO;
#else
    default_level = PC_LOG_WARN;
#endif
    env = getenv("MML_LOG");
    if (env != NULL && env[0] != 0) {
        (void)pc_log_parse_filter(env);
    }
    /* CD/loader tracing is useful at INFO/DEBUG on iOS without drowning everything: allow cd=debug default? Keep the
     * default at INFO; users/tests can set MML_LOG=cd=debug. */
    (void)i;
}

void pc_log_write(PcLogLevel level, const char *tag, const char *fmt, ...) {
    char msg[PC_LOG_LINE_MAX];
    va_list ap;
    double t;

    if (!initialized) pc_log_init();
    if (tag == NULL) tag = "general";
    if (level < pc_log_level_for(tag)) return;
    if (fmt == NULL) return;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    t = now_seconds();
    fprintf(stderr, "pc_game: %9.3f %-5s %-9s %s\n", t, pc_log_level_name(level), tag, msg);
}
