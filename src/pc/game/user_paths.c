/* Player paths and directory creation. Keep platform-specific filesystem calls here. */
#define _XOPEN_SOURCE 700
#include "user_paths.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif
#ifdef PC_IOS
#include "ios_runtime.h"
#endif

/* PC_APP_NAME without SDL: app_identity.h's pixel-only mode declares no SDL types. */
#define PC_APP_ICON_PIXELS_ONLY
#include "../sdl/app_identity.h"

/* The native macOS application-support folder under ~/Library/Application Support. The " PC" suffix
 * keeps the player data distinct from other applications with the game's name. */
#define PC_USER_MACOS_DIR PC_APP_NAME " PC"

static int absolute(const char path[]) {
    if (path == NULL) {
        return 0;
    }
#ifdef _WIN32
    if ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) {
        return path[1] == ':' && (path[2] == '/' || path[2] == '\\');
    }
    return path[0] == '/' || path[0] == '\\';
#else
    return path[0] == '/';
#endif
}

static PcUserPlatform native_platform(void) {
#if defined(PC_IOS)
    return PC_USER_PLATFORM_IOS;
#elif defined(__APPLE__) && !defined(_WIN32)
    return PC_USER_PLATFORM_MACOS;
#else
    return PC_USER_PLATFORM_XDG;
#endif
}

static const char *home_dir(void) {
    const char *home = getenv("HOME");
#if defined(PC_IOS)
    static char fallback[PC_USER_PATH_MAX];

    if (!absolute(home) && pc_ios_runtime_home(fallback, sizeof(fallback)) == 0 && absolute(fallback)) {
        return fallback;
    }
#endif
    return home;
}

static int path_for(PcUserPlatform platform, const char *variable, const char *fallback, const char *suffix,
                    char *out, size_t size) {
    const char *base = getenv(variable);
    int n;

    if (platform == PC_USER_PLATFORM_IOS) {
        /* The iOS sandbox: only the app container's HOME matters; XDG_* environment variables cannot point
         * outside it. Config and cards live in the file-sharing Documents folder. */
        base = home_dir();
        if (!absolute(base)) {
            return -1;
        }
        n = snprintf(out, size, "%s/Documents/%s%s", base, PC_USER_MACOS_DIR, suffix);
    } else if (absolute(getenv(variable))) {
        /* An absolute XDG root is an explicit override on every desktop platform, including macOS. */
        n = snprintf(out, size, "%s/mml-pc%s", getenv(variable), suffix);
    } else if (platform == PC_USER_PLATFORM_MACOS) {
        base = home_dir();
        if (!absolute(base)) {
            return -1;
        }
        n = snprintf(out, size, "%s/Library/Application Support/%s%s", base, PC_USER_MACOS_DIR, suffix);
    } else {
        base = home_dir();
        if (!absolute(base)) {
#ifdef _WIN32
            char roaming[PC_USER_PATH_MAX];
            if ((base == NULL || base[0] == 0) && pc_win_appdata(roaming, sizeof(roaming)) == 0) {
                n = snprintf(out, size, "%s/mml-pc%s", roaming, suffix);
                return n < 0 || (size_t)n >= size ? -1 : 0;
            }
#endif
            return -1;
        }
        n = snprintf(out, size, "%s/%s/mml-pc%s", base, fallback, suffix);
    }
    return n < 0 || (size_t)n >= size ? -1 : 0;
}

int pc_user_paths_for(PcUserPlatform platform, PcUserPaths *paths, char *err, size_t size) {
    if (platform == PC_USER_PLATFORM_NATIVE) {
        platform = native_platform();
    }
    paths->documents[0] = 0;
    paths->app_support[0] = 0;
    if (path_for(platform, "XDG_CONFIG_HOME", ".config", "/config.ini", paths->config, sizeof(paths->config)) != 0 ||
        path_for(platform, "XDG_DATA_HOME", ".local/share", "", paths->data, sizeof(paths->data)) != 0) {
        if (platform == PC_USER_PLATFORM_IOS) {
            snprintf(err, size,
                     "iOS player paths need absolute HOME (inside the app container, for Documents/%s) and paths shorter than %d bytes",
                     PC_USER_MACOS_DIR, PC_USER_PATH_MAX);
        } else if (platform == PC_USER_PLATFORM_MACOS) {
            snprintf(err, size,
                     "player paths need absolute HOME (for ~/Library/Application Support/%s) or absolute "
                     "XDG_CONFIG_HOME/XDG_DATA_HOME, and paths shorter than %d bytes",
                     PC_USER_MACOS_DIR, PC_USER_PATH_MAX);
        } else {
            snprintf(err, size,
                     "player paths need absolute HOME or XDG_CONFIG_HOME/XDG_DATA_HOME, and paths shorter than %d bytes",
                     PC_USER_PATH_MAX);
        }
        return -1;
    }
    if (platform == PC_USER_PLATFORM_IOS) {
        const char *home = home_dir();
        int n1 = snprintf(paths->documents, sizeof(paths->documents), "%s/Documents", home);
        int n2 = snprintf(paths->app_support, sizeof(paths->app_support), "%s/Library/Application Support/%s", home,
                          PC_USER_MACOS_DIR);

        if (n1 < 0 || (size_t)n1 >= sizeof(paths->documents) || n2 < 0 || (size_t)n2 >= sizeof(paths->app_support)) {
            snprintf(err, size, "the iOS player path is too long");
            return -1;
        }
    }
    if (snprintf(paths->card1, sizeof(paths->card1), "%s/card1.mcd", paths->data) >= (int)sizeof(paths->card1) ||
        snprintf(paths->card2, sizeof(paths->card2), "%s/card2.mcd", paths->data) >= (int)sizeof(paths->card2)) {
        snprintf(err, size, "the player card path is too long");
        return -1;
    }
    return 0;
}

int pc_user_paths(PcUserPaths *paths, char *err, size_t size) {
    return pc_user_paths_for(PC_USER_PLATFORM_NATIVE, paths, err, size);
}

int pc_user_ensure_parent(const char *file, char *err, size_t size) {
    char path[PC_USER_PATH_MAX];
    size_t i, length = strlen(file);

    if (length >= sizeof(path)) {
        snprintf(err, size, "the player path is too long");
        return -1;
    }
    memcpy(path, file, length + 1);
    for (i = 1; i < length; i++) {
        struct stat st;
        int made;

        if (path[i] != '/'
#ifdef _WIN32
            && path[i] != '\\'
#endif
        ) {
            continue;
        }
#ifdef _WIN32
        if (i == 2 && path[1] == ':') continue;
#endif
        path[i] = 0;
#ifdef _WIN32
        made = _mkdir(path);
#else
        made = mkdir(path, 0700);
#endif
        if ((made != 0 && errno != EEXIST) || stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) {
            snprintf(err, size, "cannot create player directory %s: %s", path, strerror(errno));
            return -1;
        }
        path[i] = '/';
    }
    return 0;
}

int pc_user_disc_path(const char *config, const char value[], char *out, size_t size) {
    const char *slash = strrchr(config, '/');
    int n;

    if (value[0] == 0) {
        return -1;
    }
    if (absolute(value)) {
        n = snprintf(out, size, "%s", value);
    } else if (slash != NULL) {
        n = snprintf(out, size, "%.*s/%s", (int)(slash - config), config, value);
    } else {
        return -1;
    }
    return n < 0 || (size_t)n >= size ? -1 : 0;
}

int pc_user_resolve_path(const char *path, char out[PC_USER_PATH_MAX]) {
    if (*path == 0) {
        return -1;
    }
#ifdef _WIN32
    return _fullpath(out, path, PC_USER_PATH_MAX) == NULL ? -1 : 0;
#else
    char *resolved = realpath(path, NULL);
    char input[PC_USER_PATH_MAX], cwd[PC_USER_PATH_MAX];
    char *part, *rest;
    size_t used = 0;
    int length;

    if (resolved != NULL) {
        length = snprintf(out, PC_USER_PATH_MAX, "%s", resolved);
        free(resolved);
        return length < 0 || length >= PC_USER_PATH_MAX ? -1 : 0;
    }
    if (absolute(path)) {
        length = snprintf(input, sizeof(input), "%s", path);
    } else {
        if (getcwd(cwd, sizeof(cwd)) == NULL) return -1;
        length = snprintf(input, sizeof(input), "%s/%s", cwd, path);
    }
    if (length < 0 || length >= PC_USER_PATH_MAX) return -1;

    for (part = strtok_r(input, "/", &rest); part != NULL; part = strtok_r(NULL, "/", &rest)) {
        if (strcmp(part, ".") == 0) continue;
        if (strcmp(part, "..") == 0) {
            while (used > 0 && out[--used] != '/') {}
            continue;
        }
        size_t n = strlen(part);
        out[used++] = '/';
        memcpy(out + used, part, n);
        used += n;
    }
    if (used == 0) out[used++] = '/';
    out[used] = 0;
    return 0;
#endif
}
