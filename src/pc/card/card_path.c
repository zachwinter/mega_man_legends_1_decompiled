/* Default memory-card file path rules (card_path.h). */
#include "card_path.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* PC_APP_NAME without SDL: app_identity.h's pixel-only mode declares no SDL types. */
#define PC_APP_ICON_PIXELS_ONLY
#include "../sdl/app_identity.h"

#define PC_CARD_IOS_DIR PC_APP_NAME " PC"

static void set_err(char *err, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

static void set_err(char *err, size_t n, const char *fmt, ...) {
    va_list ap;

    if (err != NULL && n != 0) {
        va_start(ap, fmt);
        vsnprintf(err, n, fmt, ap);
        va_end(ap);
    }
}

int pc_card_default_path(int ios, const char *home, const char *xdg, char *out, size_t size, char *err, size_t err_size) {
    int n;

    if (ios) {
        if (home == NULL || home[0] != '/') {
            set_err(err, err_size, "no default card file: HOME is not an absolute path inside the app container (give the card with "
                                   "--card1 PATH, or run without a card with --no-card1)");
            return -1;
        }
        n = snprintf(out, size, "%s/Documents/%s/card1.mcd", home, PC_CARD_IOS_DIR);
    } else if (xdg != NULL && xdg[0] == '/') {
        n = snprintf(out, size, "%s/mml-port/cards/card1.mcd", xdg);
    } else if (home != NULL && home[0] == '/') {
        n = snprintf(out, size, "%s/.local/share/mml-port/cards/card1.mcd", home);
    } else {
        set_err(err, err_size, "no default card file: XDG_DATA_HOME and HOME are not set to absolute paths (give the card with --card1 PATH, "
                               "or run without a card with --no-card1)");
        return -1;
    }
    if (n < 0 || (size_t)n >= size) {
        set_err(err, err_size, "the default card path is too long");
        return -1;
    }
    return 0;
}
