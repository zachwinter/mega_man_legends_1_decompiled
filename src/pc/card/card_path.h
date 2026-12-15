#ifndef PC_CARD_CARD_PATH_H
#define PC_CARD_CARD_PATH_H

/* The default memory-card file path rules (src/pc/card/card_path.c): pure C, no platform headers, so the desktop XDG
 * fallback and the iOS container Documents path can be tested directly on any host. */

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Copies the default card 1 path into out. ios != 0: $home/Documents/<app name> PC/card1.mcd, ignoring xdg.
 * ios == 0: $xdg/mml-port/cards/card1.mcd when xdg is an absolute path, else
 * $home/.local/share/mml-port/cards/card1.mcd when home is absolute. Returns 0, or -1 with a one-line message in err
 * (no prefix, no newline). */
int pc_card_default_path(int ios, const char *home, const char *xdg, char *out, size_t size, char *err, size_t err_size);

#ifdef __cplusplus
}
#endif

#endif /* PC_CARD_CARD_PATH_H */
