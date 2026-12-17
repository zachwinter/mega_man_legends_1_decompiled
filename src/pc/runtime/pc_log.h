#ifndef PC_RUNTIME_PC_LOG_H
#define PC_RUNTIME_PC_LOG_H

#include <stddef.h>

/* Structured runtime logging (docs/pc-port.md, docs/building-ios.md): one line per event, levels and tags, optional
 * filtering through MML_LOG. Defaults to INFO on iOS and WARN elsewhere; legacy diagnostic fprintf lines stay as they
 * were. Output goes to stderr, which the iOS runtime tees to Documents/Mega Man Legends PC/logs/ios-last.log. */

typedef enum {
    PC_LOG_TRACE = 0,
    PC_LOG_DEBUG = 1,
    PC_LOG_INFO = 2,
    PC_LOG_WARN = 3,
    PC_LOG_ERROR = 4,
    PC_LOG_OFF = 5
} PcLogLevel;

/* Reads MML_LOG once (idempotent). Filter syntax: a level name (trace/debug/info/warn/error/off) for every tag,
 * or comma/space-separated tag=level pairs plus an optional default level, e.g. "info,cd=debug,metal=trace". */
void pc_log_init(void);
void pc_log_set_level(PcLogLevel level);
void pc_log_set_tag_level(const char *tag, PcLogLevel level);
PcLogLevel pc_log_level_for(const char *tag);
PcLogLevel pc_log_parse_level(const char *name);
const char *pc_log_level_name(PcLogLevel level);
/* Parse a filter string into the logger (returns 0, or -1 on a malformed token; earlier tokens stay applied). */
int pc_log_parse_filter(const char *spec);

void pc_log_write(PcLogLevel level, const char *tag, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

#define PC_LOG_TRACE(tag, ...) pc_log_write(PC_LOG_TRACE, (tag), __VA_ARGS__)
#define PC_LOG_DEBUG(tag, ...) pc_log_write(PC_LOG_DEBUG, (tag), __VA_ARGS__)
#define PC_LOG_INFO(tag, ...) pc_log_write(PC_LOG_INFO, (tag), __VA_ARGS__)
#define PC_LOG_WARN(tag, ...) pc_log_write(PC_LOG_WARN, (tag), __VA_ARGS__)
#define PC_LOG_ERROR(tag, ...) pc_log_write(PC_LOG_ERROR, (tag), __VA_ARGS__)

#endif /* PC_RUNTIME_PC_LOG_H */
