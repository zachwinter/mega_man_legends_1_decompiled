#ifndef PC_CARD_CARD_HOST_H
#define PC_CARD_CARD_HOST_H

/* The memory cards' host side (M7 task 19, T4; docs/pc-card.md, "Memory card", "T4: host side"): one raw 131,072-byte image file per card, the
 * card in memory while the game runs, written back to its file when a card call has changed it. Plain C and POSIX, no SDL: the program decides
 * the paths (an SDL front end may resolve a platform's preference directory and pass that; this layer takes explicit paths only, and the
 * default of pc_cardhost_default_path is the XDG one).
 *
 * What a card is: slot 0 is card 1, slot 1 card 2. `pc_cardhost_open` makes the image of a slot and attaches it to the card model
 * (pc_card_attach); the image is this layer's own buffer.
 *   - a file that does not exist is created, as a formatted blank card (mcd_make_fresh: what the measured fresh emulator card is), with its
 *     directories; an existing file must be exactly MCD_SIZE bytes and is loaded as it is (an unformatted card is the game's format screen's
 *     business); the foreign formats (.gme, .vmp, .psv: by name, and by their first bytes when the size is wrong) are refused with a message;
 *   - nothing is created before everything is known: `pc_cardhost_plan` resolves and validates a slot's card by looking only (no directory, file,
 *     lock or temporary is made, a lock that exists is only probed), `pc_cardhost_reserved` lists the file names the cards will create, truncate or
 *     rename over (so the program can refuse an output of its own on one of them), `pc_cardhost_commit` then makes the directories, takes the locks
 *     of every planned card, looks at the files again under them and only then creates the missing card files. Two cards must not share a file
 *     (image, `.tmp`, `.lock`, by name, by directory identity and name, or, for the images, by inode), and no name of one card may be a
 *     directory on the way to a name of the other (a whole path component: `a.mcd.tmp` against `a.mcd.tmp/b.mcd`): the names of one card are
 *     reserved against the other's, in the read-only plan;
 *   - the card's directory is pinned: the plan opens it (or the deepest existing ancestor, with the components still to be made kept apart) one
 *     component at a time without following a link, and records its device and inode; the commit checks that its name still leads to that very
 *     directory, makes what is missing through the descriptor and does every later lock, creation, unlink, rename and fsync through it
 *     (openat, unlinkat, renameat, fsync of the descriptor), so a change of a directory's name after the plan cannot send a write elsewhere.
 *     Under the locks the commit repeats every check of the plan for all cards (names, writability, the temporary and the lock name, the image)
 *     before it creates any card file;
 *   - write-back: at the end of each BIOS card call that changed the image (CardSlot.generation, polled from the call hook of libcard.c, so a
 *     `write` of any length is one write-back, not one per sector): a temporary file `<card>.tmp` in the same directory, fsync, rename over the
 *     card, fsync of the directory. A reader (or a crash, or kill -9) sees the old image or the new one, never a mixture. A failed write-back
 *     is reported once per outage, the card stays dirty and is tried again at the next call and at exit. The temporary name is unlinked and made
 *     again exclusively (never an existing inode opened or truncated: a stale file, a hard link to a card is left whole);
 *   - exit and signals: pc_cardhost_install registers an exit function that writes back what is still dirty, and handlers for SIGINT, SIGTERM
 *     and SIGHUP that do the same and then die of the signal. A card call, its poll and write-back, and every flush of normal control flow run
 *     guarded: the signals are blocked in the thread meanwhile (and a handler that runs in another thread only notes the signal), the end of the
 *     guard handles the pending one, after the change is saved. The handler's own path uses system calls only (no strerror, no stdio);
 *     `pc_cardhost_finalize` is the same final flush and the scratch notices in normal control flow, also run before the closure's stubs
 *     abort on purpose (finalizer.h);
 *   - one instance per card: an exclusive advisory flock on `<card>.lock` (a sidecar, because the rename replaces the card's inode); a second
 *     opener is refused with a message naming the card;
 *   - unwritable file or directory: refused at open, the message names the scratch option;
 *   - scratch: the card is played from memory (a copy of the file if it exists, else a blank card), nothing is created, locked or written, the
 *     changes are discarded and the exit function says so.
 * The functions return 0, or -1 with a one-line message in err (no prefix, no newline). */

#include <stddef.h>
#include <stdint.h>

#include "mcd.h"
#include "outpath.h"

#define PC_CARDHOST_SLOTS 2u

/* `${XDG_DATA_HOME:-$HOME/.local/share}/mml-port/cards/card1.mcd` (an XDG_DATA_HOME that is not absolute is ignored, as the XDG rules say).
 * On iOS (issue #26): `$HOME/Documents/Mega Man Legends PC/card1.mcd`, inside the app container's file-sharing Documents folder. */
int pc_cardhost_default_path(char *out, size_t size, char *err, size_t err_size);

/* The card of `slot` (0 or 1), looked at only: `path` is the file (NULL only with `scratch`: a blank card in memory); `scratch` as above. Opening
 * a slot twice, or two slots on one file (or one card's temporary or lock name being the other's file), is an error. Nothing is created, locked
 * or written. */
int pc_cardhost_plan(uint32_t slot, const char *path, int scratch, char *err, size_t err_size);

/* A NEW card for the card generator (docs/pc-card-t9.md, "T9a"), planned without any name resolution: `name` is one plain file name that must not exist
 * (a generated card is never overwritten), in the directory `subdir` ("build/pc/cards", relative, plain names) of `root`. `root` is opened, then every
 * component of `subdir` through the descriptor of the one before, O_DIRECTORY|O_NOFOLLOW (a link, a file or anything else on the way is a refusal; a
 * component that does not exist yet is made at commit through the descriptor and reopened no-follow). From then on the directory is the descriptor:
 * the plan's look at `name` (fstatat, no follow), the lock, the temporary file, the exclusive creation (O_CREAT|O_EXCL|O_NOFOLLOW; a name planted since
 * the look is a refusal, as is a lock file with more than one name) and every write-back are relative to it, and neither realpath() nor an open of a
 * path is ever made for this card, so a change of any name after the plan has nothing to redirect. Otherwise as pc_cardhost_plan. */
int pc_cardhost_plan_new(uint32_t slot, const char *root, const char *subdir, const char *name, char *err, size_t err_size);

/* The NEW card planned for `slot` by pc_cardhost_plan_new starts as a copy of the raw card image `path` (read now, never written) instead of a blank
 * card, so a route that Continues from a card can save on to a new one (pc_game --save-card-from). 0, or -1 with the message. */
int pc_cardhost_seed_new(uint32_t slot, const char *path, char *err, size_t err_size);

/* The file names of the planned/open cards (see above) as outpath.h names (both spellings the same: they are resolved), at most `max`
 * (PC_CARDHOST_NAMES fit); returns the count. */
#define PC_CARDHOST_NAMES 6
int pc_cardhost_reserved(PcOutName *out, int max);

/* Attaches every planned card: directories, locks, a second look, the missing files. On an error the planned cards are dropped (the locks
 * taken are released) and nothing is attached. */
int pc_cardhost_commit(char *err, size_t err_size);

/* plan + commit of one slot */
int pc_cardhost_open(uint32_t slot, const char *path, int scratch, char *err, size_t err_size);

/* The hooks into the BIOS calls, the exit function and the signal handlers (idempotent). Call after the cards are open. */
void pc_cardhost_install(void);

/* Writes back every card that is dirty now. */
void pc_cardhost_flush(void);

/* The exit function: the final write-back, then the notices (a scratch card whose changes were discarded, a card that could not be saved).
 * Once per install; registered with atexit and as the runtime's finalizer (finalizer.h), which the missing-function stubs run before they abort. */
void pc_cardhost_finalize(void);

/* Forgets every card: closes the lock files (the locks go with them), detaches the cards from the model. For tests; does not write back. */
void pc_cardhost_close_all(void);

/* what the program and the tests may look at */
int pc_cardhost_is_open(uint32_t slot);
const uint8_t *pc_cardhost_image(uint32_t slot);
const char *pc_cardhost_path(uint32_t slot);        /* the resolved path of a file card, "" for a scratch card without a file */
int pc_cardhost_is_scratch(uint32_t slot);
int pc_cardhost_is_dirty(uint32_t slot);
uint32_t pc_cardhost_writes(uint32_t slot);         /* write-backs that completed */
uint32_t pc_cardhost_discarded(uint32_t slot);      /* scratch: calls whose changes were discarded */

/* Test hook: called at the points of a write-back, step 0 after the temporary file was created, 1 in the middle of its data, 2 after the data,
 * 3 after the fsync, 4 after the rename, 5 after the directory's fsync. A test kills the process in it. NULL removes it. */
#define PC_CARDHOST_STEPS 6
void pc_cardhost_set_step_hook(void (*hook)(int step));

/* Test hook: called by name at "call-end" (the end hook of a card call, before the poll), "poll-generation" (the poll saw a changed card, before
 * it marks the card dirty), "polled" (after the poll, before the write-back) and "flush" (a flush of normal control flow, before the write); in
 * the commit at "commit-start" (before anything is looked at again), "revalidated" (the directories were found unchanged, before any is made),
 * "dirs-made" (after each card's directories, before its lock) and "locked" (every lock taken, before the second look) and "creating" (the second look done, before the missing card files are made). A test raises a signal
 * or changes the file system in it. NULL removes it. */
void pc_cardhost_set_point_hook(void (*hook)(const char *point));

/* 1 while the signal handler is writing back (a test's replacement of strerror checks it: nothing that is not async-signal-safe may run then) */
int pc_cardhost_in_signal_handler(void);

#endif /* PC_CARD_CARD_HOST_H */
