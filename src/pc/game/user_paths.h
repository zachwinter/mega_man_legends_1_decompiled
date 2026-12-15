#ifndef PC_USER_PATHS_H
#define PC_USER_PATHS_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PC_USER_PATH_MAX 4096

typedef struct {
    char config[PC_USER_PATH_MAX];
    char data[PC_USER_PATH_MAX];
    char card1[PC_USER_PATH_MAX];
    char card2[PC_USER_PATH_MAX];
    char documents[PC_USER_PATH_MAX];   /* iOS: $HOME/Documents; empty on desktop */
    char app_support[PC_USER_PATH_MAX]; /* iOS: $HOME/Library/Application Support/<app dir>; empty on desktop */
} PcUserPaths;

/* Path rules: XDG is Linux/Unix ($XDG_CONFIG_HOME/$XDG_DATA_HOME with mml-pc app folders, else
 * $HOME/.config/mml-pc and $HOME/.local/share/mml-pc) and Windows (%LOCALAPPDATA%/roaming when HOME
 * is unavailable). macOS is ~/Library/Application Support/Mega Man Legends PC for both config.ini and
 * the cards. On every desktop platform an absolute XDG_CONFIG_HOME or XDG_DATA_HOME overrides its own root.
 *
 * iOS (issue #26) ignores XDG_* and uses only the app container's HOME: config.ini and the cards live in
 * $HOME/Documents/Mega Man Legends PC (visible in Files/File Sharing, open-in-place friendly and backed up), and
 * `documents` / `app_support` expose $HOME/Documents and $HOME/Library/Application Support/Mega Man Legends PC for
 * disc-import cache/metadata and other app-support data. A missing/relative HOME falls back to NSHomeDirectory()
 * in the iOS build. */
typedef enum {
    PC_USER_PLATFORM_NATIVE = 0, /* this host's native rules */
    PC_USER_PLATFORM_XDG,        /* Linux/Unix XDG rules, also selectable by tests on any host */
    PC_USER_PLATFORM_MACOS,      /* macOS Application Support rules, also selectable by tests on any host */
    PC_USER_PLATFORM_IOS         /* iOS app-container Documents rules, also selectable by tests on any host */
} PcUserPlatform;

/* Resolves names only; makes nothing. */
int pc_user_paths(PcUserPaths *paths, char *err, size_t size);
/* The same with an explicit platform (PC_USER_PLATFORM_NATIVE uses pc_user_paths' platform). */
int pc_user_paths_for(PcUserPlatform platform, PcUserPaths *paths, char *err, size_t size);
/* Creates the parent directories of a file, including missing HOME/XDG parents. */
int pc_user_ensure_parent(const char *file, char *err, size_t size);
/* A config disc path is absolute, or relative to the config's directory. */
int pc_user_disc_path(const char *config, const char value[], char *out, size_t size);
/* Canonical absolute path for an existing file, or a normalized absolute name for a missing file. */
int pc_user_resolve_path(const char *path, char out[PC_USER_PATH_MAX]);

#ifdef __cplusplus
}
#endif

#endif
