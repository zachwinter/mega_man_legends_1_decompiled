#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
/* The memory cards' host side (docs/pc-card.md, "Memory card", "T4: host side"; the contract is in card_host.h). */
#include "card_host.h"
#include "card_path.h"

#include "finalizer.h"
#include "pc_card.h"
#if defined(PC_IOS)
#include "ios_runtime.h"
#endif

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#define PATH_ROOM (PATH_MAX + 16)

typedef struct {
    int planned;                   /* resolved and validated, not attached yet (pc_cardhost_plan) */
    int pinned;                    /* a new card in a directory reached from a root without a link (pc_cardhost_plan_new): never resolved by name */
    int used;
    int scratch;
    int exists;                    /* the card file existed when it was planned ... */
    int seeded;                    /* a new card whose first image is a copy of another card (pc_cardhost_seed_new), not blank */
    dev_t dev;                     /* ... and was this file */
    ino_t ino;
    int lock_fd;                   /* -1 without a lock */
    int dirty;                     /* the image has changes the file does not */
    int warned;                    /* the current outage of write-backs was reported */
    uint32_t last_gen;             /* CardSlot.generation as of the last poll */
    uint32_t writes;
    uint32_t discarded;
    int dirfd;                     /* the pinned directory (see below), -1 for a scratch card and before a plan */
    dev_t ddev;                    /* its identity */
    ino_t dino;
    char name[PATH_ROOM];          /* the resolved file name, a scratch card's too (its reservation); "" for a scratch card with no name */
    char path[PATH_ROOM];          /* the file the image is written to; "" for a scratch card without a file */
    char dir[PATH_ROOM];           /* the card's directory as resolved at plan time (it may still have to be made) */
    char tmp[PATH_ROOM];
    char lock[PATH_ROOM];
    char anc[PATH_ROOM];           /* the directory dirfd is open on: the card's own, or the deepest existing ancestor of it (a path with no symbolic link) */
    char rest[PATH_ROOM];          /* the components of `dir` below `anc`, "a/b" (made at commit), "" once dirfd is the card's directory */
    char base[NAME_MAX + 1];       /* the names inside that directory: the image, its temporary file and its lock */
    char tmpbase[NAME_MAX + 8];
    char lockbase[NAME_MAX + 8];
    uint8_t img[MCD_SIZE];
} Host;

_Static_assert(PC_CARDHOST_SLOTS == 2, "the initialiser below names both slots");
static Host hosts[PC_CARDHOST_SLOTS] = {{.lock_fd = -1, .dirfd = -1}, {.lock_fd = -1, .dirfd = -1}};
static void (*step_hook)(int);
static void (*point_hook)(const char *);
static int installed;
static int finalized;
static int in_call;                        /* inside a BIOS card call */
static volatile sig_atomic_t guard;        /* > 0: a card call, a poll or a write-back of normal control flow is running: a signal waits */
static volatile sig_atomic_t pending_signal;
static volatile sig_atomic_t in_handler;   /* inside on_signal's own work (tests look: no strerror or stdio may run there) */
static sigset_t guard_set, guard_saved;

static void set_err(char *err, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

static void set_err(char *err, size_t n, const char *fmt, ...) {
    va_list ap;

    if (err != NULL && n != 0) {
        va_start(ap, fmt);
        vsnprintf(err, n, fmt, ap);
        va_end(ap);
    }
}

static int has_ext(const char *path, const char *ext) {
    size_t lp = strlen(path), le = strlen(ext);

    return lp >= le && strcasecmp(path + lp - le, ext) == 0;
}

/* snprintf(dst, n, "%s", src) for names inside one array of Hosts (the compiler cannot tell the fields apart) */
static void copy_str(char *dst, size_t n, const char *src) {
    size_t l = strlen(src);

    if (l >= n) {
        l = n - 1;
    }
    memmove(dst, src, l);
    dst[l] = 0;
}

static void point(const char *name) {
    if (point_hook != NULL) {
        point_hook(name);
    }
}

/* ---- paths ---- */

int pc_cardhost_default_path(char *out, size_t size, char *err, size_t err_size) {
    const char *home = getenv("HOME"), *xdg = getenv("XDG_DATA_HOME");
#if defined(PC_IOS)
    char container[PATH_MAX];

    if ((home == NULL || home[0] != '/') && pc_ios_runtime_home(container, sizeof(container)) == 0) {
        home = container;
    }
#endif
    return pc_card_default_path(
#if defined(PC_IOS)
            1,
#else
            0,
#endif
            home, xdg, out, size, err, err_size);
}

/* Opens the directory `path` (absolute, a name with no symbolic link: realpath made it) one component at a time, each opened without
 * following a link, so no link anywhere on the way is ever crossed. The descriptor is the directory itself from then on: what is done through
 * it cannot be redirected by a change of the name. -1 with errno. */
static int open_dir_nofollow(const char *path) {
#if defined(PC_IOS)
    if (path[0] != '/' || strlen(path) >= PATH_MAX) {
        errno = EINVAL;
        return -1;
    }
    /* The iOS app sandbox denies opening `/` for traversal (EPERM), even though directories inside the app's own
     * container are accessible. resolve_name() already canonicalised the ancestor through realpath(); open that
     * resolved directory directly without following a final symlink. */
    return open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
#else
    char buf[PATH_ROOM], *tok, *save = NULL;
    int fd, next;

    if (path[0] != '/' || strlen(path) >= sizeof(buf)) {
        errno = EINVAL;
        return -1;
    }
    memcpy(buf, path, strlen(path) + 1);
    fd = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    for (tok = strtok_r(buf, "/", &save); fd >= 0 && tok != NULL; tok = strtok_r(NULL, "/", &save)) {
        next = openat(fd, tok, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(fd);
        fd = next;
    }
    return fd;
#endif
}

/* The directories of `h->rest` below the pinned one, made (mode 0755) and each opened through its parent, without following a link; the
 * pinned descriptor becomes the card's own directory. 0, or -1 with errno. */
static int make_rest(Host *h) {
    char buf[PATH_ROOM], *tok, *save = NULL;

    memcpy(buf, h->rest, strlen(h->rest) + 1);
    for (tok = strtok_r(buf, "/", &save); tok != NULL; tok = strtok_r(NULL, "/", &save)) {
        struct stat st;
        int next;

        if (mkdirat(h->dirfd, tok, 0755) != 0 && errno != EEXIST) {
            return -1;
        }
        next = openat(h->dirfd, tok, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (next < 0) {
            return -1;
        }
        close(h->dirfd);
        h->dirfd = next;
        if (fstat(next, &st) == 0) {
            h->ddev = st.st_dev;
            h->dino = st.st_ino;
        }
    }
    h->rest[0] = 0;
    copy_str(h->anc, sizeof(h->anc), h->dir);
    return 0;
}

static void release_pin(Host *h) {
    if (h->dirfd >= 0) {
        close(h->dirfd);
    }
    h->dirfd = -1;
}

/* The resolved name of `path` (an absolute name behind every symbolic link that exists), whether or not the file exists: the deepest existing
 * ancestor through realpath(), then the components below it as written (no ".." there: nothing says where it would lead). `*exists` is set when
 * the file itself exists; `*anc` receives the deepest existing directory of the name. 0, or -1 with a message. */
static int resolve_name(const char *path, char *out, size_t out_size, int *exists, char *anc, size_t anc_size, char *err, size_t err_size) {
    char abs[PATH_ROOM], head[PATH_ROOM], rest[PATH_ROOM];
    struct stat st;
    char *slash;
    size_t n;

    *exists = 0;
    if (strlen(path) >= PATH_MAX) {
        set_err(err, err_size, "the card path is too long");
        return -1;
    }
    if (path[0] == '/') {
        snprintf(abs, sizeof(abs), "%s", path);
    } else {
        char cwd[PATH_MAX];

        if (getcwd(cwd, sizeof(cwd)) == NULL) {
            set_err(err, err_size, "%s: cannot find the current directory: %s", path, strerror(errno));
            return -1;
        }
        if (snprintf(abs, sizeof(abs), "%s/%s", cwd, path) >= (int)sizeof(abs)) {
            set_err(err, err_size, "the card path is too long");
            return -1;
        }
    }
    if (realpath(abs, out) != NULL) {
        *exists = 1;
        snprintf(anc, anc_size, "%s", out);
        return 0;
    }
    if (errno != ENOENT) {
        set_err(err, err_size, "%s: %s", path, strerror(errno));
        return -1;
    }
    if (lstat(abs, &st) == 0) {
        set_err(err, err_size, "%s: a dangling symbolic link", path);
        return -1;
    }
    /* strip trailing components until the rest exists */
    snprintf(head, sizeof(head), "%s", abs);
    rest[0] = 0;
    for (;;) {
        char comp[PATH_ROOM];

        slash = strrchr(head, '/');
        if (slash == NULL) {
            set_err(err, err_size, "%s: not an absolute path after all", path);
            return -1;
        }
        snprintf(comp, sizeof(comp), "%s%s%s", slash + 1, rest[0] != 0 ? "/" : "", rest);
        snprintf(rest, sizeof(rest), "%s", comp);
        if (slash == head) {
            slash[1] = 0;
        } else {
            *slash = 0;
        }
        if (realpath(head, out) != NULL) {
            break;
        }
        if (errno != ENOENT) {
            set_err(err, err_size, "%s: %s: %s", path, head, strerror(errno));
            return -1;
        }
        if (lstat(head, &st) == 0) {
            set_err(err, err_size, "%s: %s is a dangling symbolic link", path, head);
            return -1;
        }
    }
    if (stat(out, &st) != 0 || !S_ISDIR(st.st_mode)) {
        set_err(err, err_size, "%s: %s is not a directory", path, out);
        return -1;
    }
    snprintf(anc, anc_size, "%s", out);
    /* the components below it, "." and empty ones dropped, ".." refused */
    {
        char *tok, *save = NULL;

        for (tok = strtok_r(rest, "/", &save); tok != NULL; tok = strtok_r(NULL, "/", &save)) {
            if (strcmp(tok, ".") == 0) {
                continue;
            }
            if (strcmp(tok, "..") == 0) {
                set_err(err, err_size, "%s: \"..\" below a directory that does not exist yet", path);
                return -1;
            }
            n = strlen(out);
            if (n + strlen(tok) + 2 > out_size) {
                set_err(err, err_size, "the card path is too long");
                return -1;
            }
            snprintf(out + n, out_size - n, "%s%s", n > 1 ? "/" : "", tok);
        }
    }
    return 0;
}

/* ---- the image file ---- */

static void step(int n) {
    if (step_hook != NULL) {
        step_hook(n);
    }
}

static int write_all(int fd, const uint8_t *p, size_t n) {
    while (n != 0) {
        ssize_t w = write(fd, p, n);

        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

/* Writes the image as the card's file: temporary file, fsync, rename, fsync of the directory, all through the pinned directory (openat,
 * unlinkat, renameat, fsync of the descriptor: a change of the directory's name after the plan cannot send any of it elsewhere). A signal
 * handler runs it too, so it uses system calls only, and converts the error to text (strerror, formatting) only when `err` is given, which
 * normal control flow alone does. The temporary name is removed first (unlink takes the name, never the inode it names: a stale file, a hard
 * link to the card or to another card stays whole) and created exclusively, so nothing that was there is ever opened or truncated.
 * 0 or -1 with errno and, with `err`, the message. */
static int write_image(Host *h, char *err, size_t err_size) {
    struct stat st;
    mode_t mode = 0644;
    const char *what = "creating the temporary file";
    int fd, e;

    if (fstatat(h->dirfd, h->base, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(st.st_mode)) {
        mode = st.st_mode & 07777;
    }
    (void)unlinkat(h->dirfd, h->tmpbase, 0);
    fd = openat(h->dirfd, h->tmpbase, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        e = errno;
        goto fail_nofd;
    }
    step(0);
    what = "writing the temporary file";
    if (write_all(fd, h->img, MCD_SIZE / 2) != 0) {
        goto fail;
    }
    step(1);
    if (write_all(fd, h->img + MCD_SIZE / 2, MCD_SIZE - MCD_SIZE / 2) != 0) {
        goto fail;
    }
    step(2);
    (void)fchmod(fd, mode);
    what = "syncing the temporary file";
    if (fsync(fd) != 0) {
        goto fail;
    }
    step(3);
    what = "closing the temporary file";
    if (close(fd) != 0) {
        fd = -1;
        goto fail;
    }
    fd = -1;
    what = "renaming the temporary file over the card";
    if (renameat(h->dirfd, h->tmpbase, h->dirfd, h->base) != 0) {
        goto fail;
    }
    step(4);
    what = "syncing the directory";
    if (fsync(h->dirfd) != 0) {
        e = errno;
        goto fail_nofd;
    }
    step(5);
    return 0;
fail:
    e = errno;
    if (fd >= 0) {
        close(fd);
    }
fail_nofd:
    (void)unlinkat(h->dirfd, h->tmpbase, 0);
    if (err != NULL) {
        set_err(err, err_size, "%s: %s: %s", h->path, what, strerror(e));
    }
    errno = e;
    return -1;
}

/* the first bytes of a file that is not a raw card: what it looks like (psx-spx and the emulators' own formats), or NULL */
static const char *foreign_format(const uint8_t *head, size_t n) {
    if (n >= 11 && memcmp(head, "123-456-STD", 11) == 0) {
        return "a DexDrive .gme";
    }
    if (n >= 4 && memcmp(head, "\0PMV", 4) == 0) {
        return "a PSP/PS Vita .vmp";
    }
    if (n >= 4 && memcmp(head, "\0VSP", 4) == 0) {
        return "a PS3 .psv";
    }
    return NULL;
}

static const char *foreign_ext(const char *path) {
    if (has_ext(path, ".gme")) {
        return "a DexDrive .gme";
    }
    if (has_ext(path, ".vmp")) {
        return "a PSP/PS Vita .vmp";
    }
    if (has_ext(path, ".psv")) {
        return "a PS3 .psv";
    }
    return NULL;
}

/* Reads the card file `name` (of the directory `dfd`; AT_FDCWD for a full path) into h->img; with `check_id` it must be the file that was
 * planned. 0; -1 with a message naming `path`. */
static int load_image(Host *h, int dfd, const char *name, const char *path, int check_id, char *err, size_t err_size) {
    struct stat st;
    uint8_t head[16];
    size_t got = 0;
    ssize_t r;
    int fd = openat(dfd, name, O_RDONLY | O_CLOEXEC | (dfd != AT_FDCWD ? O_NOFOLLOW : 0));

    if (fd < 0) {
        set_err(err, err_size, "%s: cannot open the card file: %s", path, strerror(errno));
        return -1;
    }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        set_err(err, err_size, "%s: not a regular file", path);
        close(fd);
        return -1;
    }
    if (check_id && (st.st_dev != h->dev || st.st_ino != h->ino)) {
        set_err(err, err_size, "%s: the card file was replaced while the program started", path);
        close(fd);
        return -1;
    }
    if (!mcd_size_ok((size_t)st.st_size)) {
        const char *what;

        r = read(fd, head, sizeof(head));
        what = r > 0 ? foreign_format(head, (size_t)r) : NULL;
        set_err(err, err_size, "%s: %lld bytes, a memory card image is exactly %u bytes (a raw .mcd/.mcr file)%s%s%s", path,
                (long long)st.st_size, (unsigned)MCD_SIZE, what != NULL ? "; this looks like " : "", what != NULL ? what : "",
                what != NULL ? " file, which is not supported (convert it to a raw image first)" : "");
        close(fd);
        return -1;
    }
    while (got < MCD_SIZE) {
        r = read(fd, h->img + got, MCD_SIZE - got);
        if (r < 0 && errno == EINTR) {
            continue;
        }
        if (r <= 0) {
            set_err(err, err_size, "%s: cannot read the card file: %s", path, r < 0 ? strerror(errno) : "it got shorter while it was read");
            close(fd);
            return -1;
        }
        got += (size_t)r;
    }
    close(fd);
    return 0;
}

/* ---- planning: everything that can refuse a card, looking only ---- */

static const char *cardname(uint32_t slot) {
    return slot == 0 ? "--card1" : "--card2";
}

static const char *scratch_hint(uint32_t slot) {
    return slot == 0 ? "use --card1-scratch to play it from memory without saving" : "use --card2-scratch to play it from memory without saving";
}

static int slot_holds(const Host *h) {
    return h->planned || h->used;
}

/* The file names `h` will create, truncate or rename over (a scratch card only reads its file: that name alone), as `names[3]`. */
static int reserved_names(const Host *h, const char *names[3]) {
    int n = 0;

    if (!h->scratch) {
        names[n++] = h->path;
        names[n++] = h->tmp;
        names[n++] = h->lock;
    } else if (h->name[0] != 0) {
        names[n++] = h->name;
    }
    return n;
}

static const char *base_of(const char *name) {
    const char *slash = strrchr(name, '/');

    return slash != NULL ? slash + 1 : name;
}

/* 1 if the directory of `h` is open and is the card's own (so it has an identity) */
static int dir_known(const Host *h) {
    return h->dirfd >= 0 && h->rest[0] == 0;
}

/* 1 if the name `a` of card `h` and the name `b` of card `o` are one file: the same resolved name, or the same name in the same directory
 * (by device and inode: the spelling of the directory does not matter) */
static int same_file_name(const Host *h, const char *a, const Host *o, const char *b) {
    if (strcmp(a, b) == 0) {
        return 1;
    }
    return dir_known(h) && dir_known(o) && h->ddev == o->ddev && h->dino == o->dino && strcmp(base_of(a), base_of(b)) == 0;
}

/* 1 if `a` is a directory on the way to `b` (a whole component of it: "x/y" is one of "x/y/z", not of "x/yz") */
static int is_ancestor(const char *a, const char *b) {
    size_t la = strlen(a);

    return la > 0 && strncmp(a, b, la) == 0 && b[la] == '/';
}

/* every name and the file of this card against those of the other slot's card: the same file, or one card's name a directory of the other's
 * names (it would have to be a file for the one card and a directory for the other); 0, or -1 with a message */
static int check_overlap(uint32_t slot, char *err, size_t err_size) {
    const Host *h = &hosts[slot];
    uint32_t other;

    for (other = 0; other < PC_CARDHOST_SLOTS; other++) {
        const Host *o = &hosts[other];
        const char *mine[3], *theirs[3];
        int nm, nt, i, j;

        if (other == slot || !slot_holds(o)) {
            continue;
        }
        if (h->exists && o->exists && h->dev == o->dev && h->ino == o->ino) {
            set_err(err, err_size, "%s: %s and %s are the same card file (one is a link to the other)", h->name, cardname(other), cardname(slot));
            return -1;
        }
        nm = reserved_names(h, mine);
        nt = reserved_names(o, theirs);
        for (i = 0; i < nm; i++) {
            for (j = 0; j < nt; j++) {
                if (same_file_name(h, mine[i], o, theirs[j])) {
                    if (i == 0 && j == 0) {
                        set_err(err, err_size, "%s: %s and %s name the same card file", mine[i], cardname(other), cardname(slot));
                    } else {
                        set_err(err, err_size, "%s: a file of %s's card (its image, temporary file or lock) is a file of %s's card", mine[i],
                                cardname(slot), cardname(other));
                    }
                    return -1;
                }
                if (is_ancestor(mine[i], theirs[j]) || is_ancestor(theirs[j], mine[i])) {
                    set_err(err, err_size, "%s: a file of %s's card (its image, temporary file or lock) is a directory on the way to %s's card "
                                           "(%s)", is_ancestor(mine[i], theirs[j]) ? mine[i] : theirs[j],
                            is_ancestor(mine[i], theirs[j]) ? cardname(slot) : cardname(other),
                            is_ancestor(mine[i], theirs[j]) ? cardname(other) : cardname(slot),
                            is_ancestor(mine[i], theirs[j]) ? theirs[j] : mine[i]);
                    return -1;
                }
            }
        }
    }
    return 0;
}

/* What the plan looks at again at commit, for one file card whose directory is pinned (`locked`: its lock is held, and the lock file is the
 * one this process made): the directory is writable, the image is what was planned (absent stays absent, a present one is read again and is
 * the same file), the temporary name is not a directory, the lock name is a plain file (a lock another instance holds, when not `locked`).
 * 0, or -1 with a message. */
static int check_card_files(uint32_t slot, int locked, char *err, size_t err_size) {
    Host *h = &hosts[slot];
    struct stat st;

    if (faccessat(h->dirfd, ".", W_OK | X_OK, 0) != 0) {
        set_err(err, err_size, "%s: the directory %s is not writable (%s); %s", h->path, h->anc, strerror(errno), scratch_hint(slot));
        return -1;
    }
    if (h->rest[0] != 0) {
        return 0;                       /* the directories are still to be made: nothing can be in them */
    }
    if (fstatat(h->dirfd, h->base, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!h->exists) {
            set_err(err, err_size, "%s: the card file appeared while the program started", h->path);
            return -1;
        }
        if (faccessat(h->dirfd, h->base, R_OK | W_OK, 0) != 0) {
            set_err(err, err_size, "%s: the card file is not readable and writable (%s); %s", h->path, strerror(errno), scratch_hint(slot));
            return -1;
        }
        if (load_image(h, h->dirfd, h->base, h->path, 1, err, err_size) != 0) {
            return -1;
        }
    } else if (h->exists) {
        set_err(err, err_size, "%s: the card file disappeared while the program started", h->path);
        return -1;
    }
    if (fstatat(h->dirfd, h->tmpbase, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(st.st_mode)) {
        set_err(err, err_size, "%s: %s is a directory (the temporary file of the card)", h->path, h->tmp);
        return -1;
    }
    if (locked) {
        struct stat mine;

        if (fstatat(h->dirfd, h->lockbase, &st, AT_SYMLINK_NOFOLLOW) != 0 || fstat(h->lock_fd, &mine) != 0 || st.st_dev != mine.st_dev ||
            st.st_ino != mine.st_ino) {
            set_err(err, err_size, "%s: the lock file %s was replaced or removed while the program started", h->path, h->lock);
            return -1;
        }
    } else if (fstatat(h->dirfd, h->lockbase, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        int fd;

        if (!S_ISREG(st.st_mode)) {
            set_err(err, err_size, "%s: %s is not a plain file (the lock of the card)", h->path, h->lock);
            return -1;
        }
        fd = openat(h->dirfd, h->lockbase, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (fd >= 0) {
            int busy = flock(fd, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK;

            close(fd);                      /* the probe's lock goes with it */
            if (busy) {
                set_err(err, err_size, "%s: the card is in use by another instance (it holds the lock on the card's .lock file)", h->path);
                return -1;
            }
        }
    }
    return 0;
}

/* the directories, as names inside `h`: where the card's file lies, its pinned directory, and what is still to be made below it */
static int plan_dirs(Host *h, int exists, const char *anc, char *err, size_t err_size) {
    const char *rel;
    char *slash;
    char buf[PATH_ROOM], *tok, *save = NULL;

    copy_str(h->dir, sizeof(h->dir), h->name);
    slash = strrchr(h->dir, '/');
    if (slash == h->dir) {
        slash[1] = 0;
    } else if (slash != NULL) {
        *slash = 0;
    }
    if (exists) {
        copy_str(h->anc, sizeof(h->anc), h->dir);
        h->rest[0] = 0;
        copy_str(h->base, sizeof(h->base), base_of(h->name));
    } else {
        copy_str(h->anc, sizeof(h->anc), anc);
        rel = h->name + strlen(anc);
        while (*rel == '/') {
            rel++;
        }
        slash = strrchr(rel, '/');
        if (slash != NULL) {
            memcpy(h->rest, rel, (size_t)(slash - rel));
            h->rest[slash - rel] = 0;
            copy_str(h->base, sizeof(h->base), slash + 1);
        } else {
            h->rest[0] = 0;
            copy_str(h->base, sizeof(h->base), rel);
        }
    }
    if (h->base[0] == 0 || strlen(h->base) + sizeof(".lock") > NAME_MAX + 1) {
        set_err(err, err_size, "%s: the card file name is empty or too long", h->name);
        return -1;
    }
    copy_str(buf, sizeof(buf), h->rest);
    for (tok = strtok_r(buf, "/", &save); tok != NULL; tok = strtok_r(NULL, "/", &save)) {
        if (strlen(tok) > NAME_MAX) {
            set_err(err, err_size, "%s: a directory name is too long", h->name);
            return -1;
        }
    }
    {
        size_t lb = strlen(h->base);

        copy_str(h->tmpbase, sizeof(h->tmpbase), h->base);
        memcpy(h->tmpbase + lb, ".tmp", sizeof(".tmp"));
        copy_str(h->lockbase, sizeof(h->lockbase), h->base);
        memcpy(h->lockbase + lb, ".lock", sizeof(".lock"));
    }
    return 0;
}

static int plan_inner(uint32_t slot, const char *path, int scratch, char *err, size_t err_size) {
    Host *h;
    struct stat st;
    char anc[PATH_ROOM];
    int exists = 0;
    const char *fmt;

    if (slot >= PC_CARDHOST_SLOTS) {
        set_err(err, err_size, "no card slot %u", slot);
        return -1;
    }
    h = &hosts[slot];
    if (slot_holds(h)) {
        set_err(err, err_size, "card %u is already open", slot + 1);
        return -1;
    }
    if (path == NULL && !scratch) {
        set_err(err, err_size, "no card file");
        return -1;
    }
    memset(h, 0, sizeof(*h));
    h->lock_fd = -1;
    h->dirfd = -1;
    h->scratch = scratch;
    anc[0] = 0;

    if (path != NULL) {
        fmt = foreign_ext(path);
        if (fmt != NULL) {
            set_err(err, err_size, "%s: %s file, which is not supported (convert it to a raw 131,072-byte image first)", path, fmt);
            return -1;
        }
        if (resolve_name(path, h->name, sizeof(h->name), &exists, anc, sizeof(anc), err, err_size) != 0) {
            h->name[0] = 0;
            if (!scratch && err != NULL && strlen(err) + 80 < err_size) {
                strcat(err, "; ");
                strcat(err, scratch_hint(slot));
            }
            return -1;
        }
        if (strlen(h->name) + 6 >= PATH_MAX + 8) {          /* room in a PcOutName for the name and ".lock" */
            set_err(err, err_size, "the card path is too long");
            h->name[0] = 0;
            return -1;
        }
        h->exists = exists;
        if (exists) {
            if (stat(h->name, &st) != 0 || !S_ISREG(st.st_mode)) {
                set_err(err, err_size, "%s: not a regular file", h->name);
                h->name[0] = 0;
                return -1;
            }
            h->dev = st.st_dev;
            h->ino = st.st_ino;
        }
    }
    if (!scratch && path != NULL) {
        const char *nm = h->name;
        size_t len = strlen(nm);

        if (len + sizeof(".lock") > sizeof(h->path) || len + sizeof(".lock") > sizeof(h->tmp) || len + sizeof(".lock") > sizeof(h->lock)) {
            set_err(err, err_size, "the card path is too long");
            return -1;
        }
        copy_str(h->path, sizeof(h->path), nm);
        copy_str(h->tmp, sizeof(h->tmp), nm);
        memcpy(h->tmp + len, ".tmp", sizeof(".tmp"));
        copy_str(h->lock, sizeof(h->lock), nm);
        memcpy(h->lock + len, ".lock", sizeof(".lock"));
        if (plan_dirs(h, exists, anc, err, err_size) != 0) {
            return -1;
        }
        /* the directory is pinned now: every later look and write goes through this descriptor, and its identity is part of the names */
        h->dirfd = open_dir_nofollow(h->anc);
        if (h->dirfd < 0) {
            set_err(err, err_size, "%s: cannot open the directory %s: %s; %s", h->path, h->anc, strerror(errno), scratch_hint(slot));
            return -1;
        }
        if (fstat(h->dirfd, &st) != 0 || !S_ISDIR(st.st_mode)) {
            set_err(err, err_size, "%s: %s is not a directory", h->path, h->anc);
            return -1;
        }
        h->ddev = st.st_dev;
        h->dino = st.st_ino;
    }
    /* the names are known: against the other slot's card before anything else is looked at (a lock held in this very process would
     * otherwise be reported as another instance) */
    h->planned = 1;
    if (check_overlap(slot, err, err_size) != 0) {
        return -1;
    }
    if (scratch) {
        /* a copy of the file if there is one, else a blank card; nothing is created, locked or written */
        if (exists) {
            if (load_image(h, AT_FDCWD, h->name, h->name, 0, err, err_size) != 0) {
                return -1;
            }
            copy_str(h->path, sizeof(h->path), h->name);
        } else {
            mcd_make_fresh(h->img);
        }
    } else {
        /* unwritable: refused here, not at the first save (a directory still to be made: its deepest existing ancestor) */
        if (check_card_files(slot, 0, err, err_size) != 0) {
            return -1;
        }
        if (!exists) {
            mcd_make_fresh(h->img);
        }
    }
    return 0;
}

int pc_cardhost_plan(uint32_t slot, const char *path, int scratch, char *err, size_t err_size) {
    int rc = plan_inner(slot, path, scratch, err, err_size);

    if (rc != 0 && slot < PC_CARDHOST_SLOTS && !hosts[slot].used) {
        hosts[slot].planned = 0;                    /* a refused card holds no names */
        release_pin(&hosts[slot]);
    }
    return rc;
}

/* A new card file `name` in the directory `subdir` ("a/b/c", relative) of `root`, planned without ever resolving a name: `root` is opened, then
 * each component of `subdir` through the descriptor of the one before it, with O_NOFOLLOW|O_DIRECTORY, so nothing on the way is a link and the
 * descriptor of the deepest existing one is the directory from then on (a component that does not exist yet is kept in `rest`, made at commit
 * through that descriptor and reopened no-follow). realpath() and every path open are absent from this card's life: the plan's look at `name`
 * (fstatat, no follow), the lock, the temporary file, the creation and the write-backs all go through the descriptor. `name` is one plain file
 * name (no "/", not "." or "..", not the temporary prefix or a foreign format) and must not exist: a card that is there is refused. */
static int plan_new_inner(uint32_t slot, const char *root, const char *subdir, const char *name, char *err, size_t err_size) {
    Host *h;
    struct stat st;
    char buf[PATH_ROOM], *tok, *save = NULL;
    size_t lb, len;
    int fd;

    if (slot >= PC_CARDHOST_SLOTS) {
        set_err(err, err_size, "no card slot %u", slot);
        return -1;
    }
    h = &hosts[slot];
    if (slot_holds(h)) {
        set_err(err, err_size, "card %u is already open", slot + 1);
        return -1;
    }
    lb = strlen(name);
    if (lb == 0 || strchr(name, '/') != NULL || strcmp(name, ".") == 0 || strcmp(name, "..") == 0 || pc_out_name_reserved(name) ||
        lb + sizeof(".lock") > NAME_MAX + 1 || foreign_ext(name) != NULL || has_ext(name, ".tmp") || has_ext(name, ".lock")) {
        set_err(err, err_size, "%s: not a card file name (one plain name, no \"/\", not a temporary, lock or foreign-format name)", name);
        return -1;
    }
    len = strlen(root) + strlen(subdir) + lb + 8;
    if (len >= PATH_MAX || strlen(subdir) >= sizeof(buf)) {
        set_err(err, err_size, "the card path is too long");
        return -1;
    }
    memset(h, 0, sizeof(*h));
    h->lock_fd = -1;
    h->dirfd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (h->dirfd < 0) {
        set_err(err, err_size, "%s: cannot open the directory: %s", root, strerror(errno));
        return -1;
    }
    h->pinned = 1;
    snprintf(h->anc, sizeof(h->anc), "%s", root);
    memcpy(buf, subdir, strlen(subdir) + 1);
    for (tok = strtok_r(buf, "/", &save); tok != NULL; tok = strtok_r(NULL, "/", &save)) {
        if (h->rest[0] == 0) {
            fd = openat(h->dirfd, tok, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (fd >= 0) {
                close(h->dirfd);
                h->dirfd = fd;
                snprintf(h->anc + strlen(h->anc), sizeof(h->anc) - strlen(h->anc), "/%s", tok);
                continue;
            }
            if (errno != ENOENT) {
                set_err(err, err_size, "%s/%s: not a plain directory (%s): no link is followed", h->anc, tok, strerror(errno));
                return -1;
            }
        }
        if (strlen(tok) > NAME_MAX || strcmp(tok, ".") == 0 || strcmp(tok, "..") == 0) {
            set_err(err, err_size, "%s: not a plain directory name: %s", subdir, tok);
            return -1;
        }
        snprintf(h->rest + strlen(h->rest), sizeof(h->rest) - strlen(h->rest), "%s%s", h->rest[0] != 0 ? "/" : "", tok);
    }
    if (fstat(h->dirfd, &st) != 0 || !S_ISDIR(st.st_mode)) {
        set_err(err, err_size, "%s: not a directory", h->anc);
        return -1;
    }
    h->ddev = st.st_dev;
    h->dino = st.st_ino;
    snprintf(h->dir, sizeof(h->dir), "%s/%s", root, subdir);
    snprintf(h->name, sizeof(h->name), "%s/%s/%s", root, subdir, name);
    snprintf(h->path, sizeof(h->path), "%s/%s/%s", root, subdir, name);
    snprintf(h->tmp, sizeof(h->tmp), "%s/%s/%s.tmp", root, subdir, name);
    snprintf(h->lock, sizeof(h->lock), "%s/%s/%s.lock", root, subdir, name);
    copy_str(h->base, sizeof(h->base), name);
    snprintf(h->tmpbase, sizeof(h->tmpbase), "%s.tmp", name);
    snprintf(h->lockbase, sizeof(h->lockbase), "%s.lock", name);
    h->planned = 1;
    if (check_overlap(slot, err, err_size) != 0) {
        return -1;
    }
    if (h->rest[0] == 0 && fstatat(h->dirfd, h->base, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        set_err(err, err_size, "%s: the card file exists already (a generated card is never overwritten)", h->path);
        return -1;
    }
    if (check_card_files(slot, 0, err, err_size) != 0) {
        return -1;
    }
    mcd_make_fresh(h->img);
    return 0;
}

int pc_cardhost_plan_new(uint32_t slot, const char *root, const char *subdir, const char *name, char *err, size_t err_size) {
    int rc = plan_new_inner(slot, root, subdir, name, err, err_size);

    if (rc != 0 && slot < PC_CARDHOST_SLOTS && !hosts[slot].used) {
        hosts[slot].planned = 0;
        release_pin(&hosts[slot]);
    }
    return rc;
}

int pc_cardhost_seed_new(uint32_t slot, const char *path, char *err, size_t err_size) {
    Host *h;

    if (slot >= PC_CARDHOST_SLOTS || !hosts[slot].planned || !hosts[slot].pinned || hosts[slot].exists || hosts[slot].used) {
        set_err(err, err_size, "%s: a seed needs a new card planned for slot %u", path, (unsigned)slot + 1);
        return -1;
    }
    h = &hosts[slot];
    if (load_image(h, AT_FDCWD, path, path, 0, err, err_size) != 0) {
        return -1;
    }
    h->seeded = 1;
    return 0;
}

/* "<dir>/<name>" for a name `base` of the card's own directory, the directory as the kernel names the open descriptor now (what its path is
 * today, if it was moved), into `out`; 0, or -1 when that cannot be told */
static int pinned_name(const Host *h, const char *base, char *out, size_t size) {
#if defined(__APPLE__)
    struct stat st;
    char dir[PATH_MAX + 1];
    size_t n;

    if (!dir_known(h)) {
        return -1;
    }
    /* macOS has no /proc: F_GETPATH names the directory of an open descriptor. It keeps the old path for an unlinked directory, so
     * check that the name still leads to the pinned directory before using it. */
    if (fcntl(h->dirfd, F_GETPATH, dir) != 0 || dir[0] != '/' || stat(dir, &st) != 0 || st.st_dev != h->ddev || st.st_ino != h->dino) {
        return -1;
    }
    n = strlen(dir);
    if (n == 1) {
        n = 0;
    }
    return snprintf(out, size, "%.*s/%s", (int)n, dir, base) < (int)size ? 0 : -1;
#else
    char link[48], dir[PATH_MAX + 1];
    ssize_t r;
    size_t n;

    if (!dir_known(h)) {
        return -1;
    }
    snprintf(link, sizeof(link), "/proc/self/fd/%d", h->dirfd);
    r = readlink(link, dir, PATH_MAX);
    if (r <= 0) {
        return -1;
    }
    dir[r] = 0;
    n = (size_t)r;
    if (dir[0] != '/' || (n > 10 && strcmp(dir + n - 10, " (deleted)") == 0)) {
        return -1;
    }
    if (n == 1) {
        n = 0;
    }
    return snprintf(out, size, "%.*s/%s", (int)n, dir, base) < (int)size ? 0 : -1;
#endif
}

int pc_cardhost_reserved(PcOutName *out, int max) {
    int n = 0;
    uint32_t s;

    for (s = 0; s < PC_CARDHOST_SLOTS; s++) {
        const Host *h = &hosts[s];
        const char *names[3], *bases[3];
        int k, cnt;

        if (!slot_holds(h)) {
            continue;
        }
        cnt = reserved_names(h, names);
        bases[0] = h->base;
        bases[1] = h->tmpbase;
        bases[2] = h->lockbase;
        for (k = 0; k < cnt && n < max; k++) {
            /* `path`: the name as resolved at plan time; `real`: where the pinned directory is now (the same unless it was moved or replaced) */
            snprintf(out[n].path, sizeof(out[n].path), "%s", names[k]);
            if (h->scratch || pinned_name(h, bases[k], out[n].real, sizeof(out[n].real)) != 0) {
                snprintf(out[n].real, sizeof(out[n].real), "%s", names[k]);
            }
            n++;
        }
    }
    return n;
}

/* ---- committing: directories, locks, the files ---- */

/* The first file of a pinned card: created through the directory descriptor, exclusively and without following a link (a name planted since the
 * look is EEXIST, never a file of ours), the blank image written, synced, then the directory. The file is ours from the create on; a failure
 * removes it. 0, or -1 with the message. */
static int create_new(Host *h, char *err, size_t err_size) {
    int fd = openat(h->dirfd, h->base, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644), e;

    if (fd < 0) {
        set_err(err, err_size, "%s: creating the card file: %s", h->path, strerror(errno));
        return -1;
    }
    if (write_all(fd, h->img, MCD_SIZE) != 0 || fsync(fd) != 0) {
        e = errno;
        close(fd);
        (void)unlinkat(h->dirfd, h->base, 0);
        set_err(err, err_size, "%s: writing the card file: %s", h->path, strerror(e));
        return -1;
    }
    if (close(fd) != 0 || fsync(h->dirfd) != 0) {
        e = errno;
        (void)unlinkat(h->dirfd, h->base, 0);
        set_err(err, err_size, "%s: syncing the card file: %s", h->path, strerror(e));
        return -1;
    }
    return 0;
}


static void drop_plan(Host *h) {
    if (h->lock_fd >= 0) {
        close(h->lock_fd);
    }
    h->lock_fd = -1;
    release_pin(h);
    h->planned = 0;
}

/* the pinned directory is still what its name leads to: the same directory (device and inode), reached without a link */
static int pinned_dir_unchanged(const Host *h, char *err, size_t err_size) {
    struct stat st;
    int fd = open_dir_nofollow(h->anc);
    int ok = fd >= 0 && fstat(fd, &st) == 0 && st.st_dev == h->ddev && st.st_ino == h->dino;

    if (!ok) {
        set_err(err, err_size, "%s: the directory %s changed while the program started (it was replaced, moved or became a link)", h->path, h->anc);
    }
    if (fd >= 0) {
        close(fd);
    }
    return ok ? 0 : -1;
}

int pc_cardhost_commit(char *err, size_t err_size) {
    uint32_t s;
    int e = 0;

    /* 0. nothing is made yet: the directories are the ones planned, and the names still fit together (the pinned directories' identities, and
     * the other card's names, are what they are compared by) */
    point("commit-start");
    for (s = 0; s < PC_CARDHOST_SLOTS; s++) {
        Host *h = &hosts[s];

        if (!h->planned || h->used || h->scratch) {
            continue;
        }
        if ((!h->pinned && pinned_dir_unchanged(h, err, err_size) != 0) || check_overlap(s, err, err_size) != 0) {
            goto fail;
        }
    }
    point("revalidated");
    /* 1. the directories and the locks of every planned file card: a second instance is found out before anything is read or written */
    for (s = 0; s < PC_CARDHOST_SLOTS; s++) {
        Host *h = &hosts[s];
        struct stat st;
        int fd;

        if (!h->planned || h->used || h->scratch) {
            continue;
        }
        if (make_rest(h) != 0) {
            e = errno;
            set_err(err, err_size, "%s: cannot make the directory %s: %s; %s", h->path, h->dir, strerror(e), scratch_hint(s));
            goto fail;
        }
        point("dirs-made");
        fd = openat(h->dirfd, h->lockbase, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0644);
        if (fd < 0) {
            set_err(err, err_size, "%s: cannot create the lock file %s: %s; %s", h->path, h->lock, strerror(errno), scratch_hint(s));
            goto fail;
        }
        if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || (h->pinned && st.st_nlink != 1)) {
            set_err(err, err_size, "%s: %s is not a plain file with one name (the lock of the card)", h->path, h->lock);
            close(fd);
            goto fail;
        }
        if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
            int busy = errno == EWOULDBLOCK;

            set_err(err, err_size, "%s: %s", h->path,
                    busy ? "the card is in use by another instance (it holds the lock on the card's .lock file)" : "cannot lock the card");
            close(fd);
            goto fail;
        }
        h->lock_fd = fd;
    }
    /* 2. under the locks, look again at every card, every check of the plan repeated (names, directory and file writability, the temporary
     * and lock names, what was planned is what is there): only then is any card file created */
    point("locked");
    for (s = 0; s < PC_CARDHOST_SLOTS; s++) {
        Host *h = &hosts[s];

        if (!h->planned || h->used || h->scratch) {
            continue;
        }
        if (check_overlap(s, err, err_size) != 0 || check_card_files(s, 1, err, err_size) != 0) {
            goto fail;
        }
    }
    /* 3. the missing card files, blank */
    point("creating");
    for (s = 0; s < PC_CARDHOST_SLOTS; s++) {
        Host *h = &hosts[s];
        char msg[PATH_ROOM + 128];

        if (!h->planned || h->used || h->scratch || h->exists) {
            continue;
        }
        if (!h->seeded) {
            mcd_make_fresh(h->img);
        }
        if (h->pinned ? create_new(h, msg, sizeof(msg)) != 0 : write_image(h, msg, sizeof(msg)) != 0) {
            set_err(err, err_size, "cannot create the card file: %s; %s", msg, scratch_hint(s));
            goto fail;
        }
        h->writes++;
        h->exists = 1;
    }
    for (s = 0; s < PC_CARDHOST_SLOTS; s++) {
        Host *h = &hosts[s];

        if (!h->planned || h->used) {
            continue;
        }
        h->used = 1;
        pc_card_attach(s, h->img);
        h->last_gen = pc_card_model()->slot[s].generation;
    }
    return 0;
fail:
    for (s = 0; s < PC_CARDHOST_SLOTS; s++) {
        if (hosts[s].planned && !hosts[s].used) {
            drop_plan(&hosts[s]);
        }
    }
    return -1;
}

int pc_cardhost_open(uint32_t slot, const char *path, int scratch, char *err, size_t err_size) {
    if (pc_cardhost_plan(slot, path, scratch, err, err_size) != 0) {
        return -1;
    }
    if (pc_cardhost_commit(err, err_size) != 0) {
        return -1;
    }
    return 0;
}

/* ---- write-back, signals ---- */

/* From a card call's beginning to the end of its write-back, and in every flush of normal control flow, the termination signals are blocked in
 * this thread, and a handler that runs anyway (another thread's) only notes the signal. The end of the guard unblocks them: a signal that
 * came meanwhile is handled then, with nothing dirty any more (or what could not be written, which the handler tries once more). */
static void guard_enter(void) {
    if (guard++ == 0) {
        pthread_sigmask(SIG_BLOCK, &guard_set, &guard_saved);
    }
}

static void die_of(int sig) {
    pc_runtime_signal_finalize();      /* chained: the signal finalizers (the WAV's sizes) run before the default action ends the program */
    signal(sig, SIG_DFL);
    raise(sig);
}

static void guard_leave(void) {
    if (--guard == 0) {
        pthread_sigmask(SIG_SETMASK, &guard_saved, NULL);
        if (pending_signal != 0) {
            die_of((int)pending_signal);
        }
    }
}

static void poll_changes(void) {
    uint32_t s;

    for (s = 0; s < PC_CARDHOST_SLOTS; s++) {
        Host *h = &hosts[s];
        uint32_t g;

        if (!h->used) {
            continue;
        }
        g = pc_card_model()->slot[s].generation;
        if (g != h->last_gen) {
            h->last_gen = g;
            point("poll-generation");
            if (h->scratch) {
                h->discarded++;
            } else {
                h->dirty = 1;
            }
        }
    }
}

/* writes back every dirty card; `quiet`: a signal handler (system calls only, no text made from an error) */
static void flush_dirty(int quiet) {
    uint32_t s;

    for (s = 0; s < PC_CARDHOST_SLOTS; s++) {
        Host *h = &hosts[s];
        char err[PATH_ROOM + 128];

        if (!h->used || h->scratch || !h->dirty) {
            continue;
        }
        if (write_image(h, quiet ? NULL : err, sizeof(err)) == 0) {
            h->dirty = 0;
            h->warned = 0;
            h->writes++;
        } else if (quiet) {
            static const char msg[] = "pc_game: a card could not be saved while the program was ended by a signal\n";

            (void)!write(2, msg, sizeof(msg) - 1);
        } else if (!h->warned) {
            h->warned = 1;
            fprintf(stderr, "pc_game: card %u: NOT SAVED, %s (the card keeps its changes in memory and is written again at the next card call "
                            "and at exit)\n", s + 1, err);
        }
    }
}

void pc_cardhost_flush(void) {
    guard_enter();
    poll_changes();
    point("flush");
    flush_dirty(0);
    guard_leave();
}

static void on_call_begin(void) {
    guard_enter();
    in_call++;
}

static void on_call_end(void) {
    point("call-end");
    if (in_call == 1) {
        poll_changes();
        point("polled");
        flush_dirty(0);
    }
    in_call--;
    guard_leave();
}

static void on_signal(int sig) {
    if (guard > 0) {
        pending_signal = sig;          /* the call (or the write-back) in progress ends first: its changes must not be written half done */
        return;
    }
    in_handler = 1;
    flush_dirty(1);
    in_handler = 0;
    die_of(sig);
}

int pc_cardhost_in_signal_handler(void) {
    return in_handler;
}

/* what the program does before it ends: by exit() (atexit) and before a deliberate abort (pc_runtime_finalize); once */
void pc_cardhost_finalize(void) {
    uint32_t s;

    if (finalized) {
        return;
    }
    finalized = 1;
    if (in_call > 0) {
        fprintf(stderr, "pc_game: the program exits inside a card call: that call's changes are not saved\n");
    } else {
        pc_cardhost_flush();
    }
    for (s = 0; s < PC_CARDHOST_SLOTS; s++) {
        Host *h = &hosts[s];

        if (h->used && h->scratch && h->discarded != 0) {
            fprintf(stderr, "pc_game: card %u was a scratch card: %u card call(s) changed it and the changes were NOT saved\n", s + 1,
                    h->discarded);
        } else if (h->used && !h->scratch && h->dirty) {
            fprintf(stderr, "pc_game: card %u: the last changes are NOT saved (%s)\n", s + 1, h->path);
        }
    }
}

void pc_cardhost_install(void) {
    static const int sigs[] = {SIGINT, SIGTERM, SIGHUP};
    size_t i;

    sigemptyset(&guard_set);
    for (i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++) {
        sigaddset(&guard_set, sigs[i]);
    }
    pc_card_set_call_hooks(on_call_begin, on_call_end);
    pc_runtime_set_finalizer(pc_cardhost_finalize);
    if (!installed) {
        installed = 1;
        atexit(pc_cardhost_finalize);
    }
    finalized = 0;
    for (i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++) {
        struct sigaction old, sa;

        if (sigaction(sigs[i], NULL, &old) == 0 && (old.sa_handler == SIG_IGN || old.sa_handler == on_signal)) {
            continue;                  /* ignored (a background job): keep it so; ours already: nothing to do */
        }
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = on_signal;
        sigemptyset(&sa.sa_mask);
        sigaction(sigs[i], &sa, NULL);
    }
}

void pc_cardhost_close_all(void) {
    uint32_t s;

    for (s = 0; s < PC_CARDHOST_SLOTS; s++) {
        Host *h = &hosts[s];

        if (h->used) {
            pc_card_attach(s, NULL);
        }
        if (h->lock_fd >= 0) {
            close(h->lock_fd);          /* close, not LOCK_UN: a forked child shares the open file description */
        }
        release_pin(h);
        memset(h, 0, sizeof(*h));
        h->lock_fd = -1;
        h->dirfd = -1;
    }
    pc_card_set_call_hooks(NULL, NULL);
    pc_runtime_set_finalizer(NULL);
    if (guard > 0) {
        pthread_sigmask(SIG_SETMASK, &guard_saved, NULL);
    }
    guard = 0;
    in_call = 0;
    pending_signal = 0;
    finalized = 0;
}

/* ---- accessors ---- */

int pc_cardhost_is_open(uint32_t slot) {
    return slot < PC_CARDHOST_SLOTS && hosts[slot].used;
}

const uint8_t *pc_cardhost_image(uint32_t slot) {
    return slot < PC_CARDHOST_SLOTS && hosts[slot].used ? hosts[slot].img : NULL;
}

const char *pc_cardhost_path(uint32_t slot) {
    return slot < PC_CARDHOST_SLOTS ? hosts[slot].path : "";
}

int pc_cardhost_is_scratch(uint32_t slot) {
    return slot < PC_CARDHOST_SLOTS && hosts[slot].used && hosts[slot].scratch;
}

int pc_cardhost_is_dirty(uint32_t slot) {
    return slot < PC_CARDHOST_SLOTS && hosts[slot].used && hosts[slot].dirty;
}

uint32_t pc_cardhost_writes(uint32_t slot) {
    return slot < PC_CARDHOST_SLOTS ? hosts[slot].writes : 0;
}

uint32_t pc_cardhost_discarded(uint32_t slot) {
    return slot < PC_CARDHOST_SLOTS ? hosts[slot].discarded : 0;
}

void pc_cardhost_set_step_hook(void (*hook)(int step)) {
    step_hook = hook;
}

void pc_cardhost_set_point_hook(void (*hook)(const char *point)) {
    point_hook = hook;
}
