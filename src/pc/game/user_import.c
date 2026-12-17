/* Disc image import into the player's sandbox (user_import.h, iOS issue #27). */
#define _XOPEN_SOURCE 700
#include "user_import.h"

#include "user_config.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifndef _WIN32
#include <dirent.h>
#include <sys/statvfs.h>
#else
#include <direct.h>
#include <io.h>
#endif

#define PC_IMPORT_COPY_CHUNK (1u << 20)
#define PC_IMPORT_SPACE_MARGIN (16ull << 20)

static void set_err(char *err, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

static void set_err(char *err, size_t size, const char *fmt, ...) {
    va_list ap;

    if (err == NULL || size == 0) {
        return;
    }
    va_start(ap, fmt);
    vsnprintf(err, size, fmt, ap);
    va_end(ap);
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');

    return slash != NULL ? slash + 1 : path;
}

static int ends_with_ci(const char *name, const char *suffix) {
    size_t n = strlen(name), m = strlen(suffix);

    if (n < m) {
        return 0;
    }
    for (size_t i = 0; i < m; i++) {
        if (tolower((unsigned char)name[n - m + i]) != tolower((unsigned char)suffix[i])) {
            return 0;
        }
    }
    return 1;
}

/* A file name safe for the CUE syntax and for a config value: printable, no path separator, quote, colon or
 * control characters, a normal file name length, and not hidden/dot-only. */
static int check_name(const char *name, char *err, size_t size) {
    size_t n = strlen(name);

    if (n == 0 || strcmp(name, ".") == 0 || strcmp(name, "..") == 0 || name[0] == '.') {
        set_err(err, size, "The file name \"%s\" is not usable; rename the file and try again.", name);
        return -1;
    }
    if (n >= PC_IMPORT_NAME_MAX) {
        set_err(err, size, "The file name is too long; rename the file to fewer than %d bytes and try again.",
                PC_IMPORT_NAME_MAX - 1);
        return -1;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)name[i];

        if (c < 0x20 || c == 0x7f || c == '/' || c == '\\' || c == '"' || c == ':') {
            set_err(err, size, "The file name \"%s\" contains a character the importer cannot use; rename the file and try again.",
                    name);
            return -1;
        }
    }
    return 0;
}

static int make_plan_clear(const char *const *sources, int count, PcImportPlan *plan, char *err, size_t size) {
    int chd = -1, cue = -1, bin = -1, nchd = 0, ncue = 0, nbin = 0, nother = 0;
    char other[PC_IMPORT_NAME_MAX] = "";

    memset(plan, 0, sizeof(*plan));
    if (count < 1 || count > PC_IMPORT_MAX_SOURCES) {
        set_err(err, size, "Choose one disc image at a time: a .chd, or a .cue together with its .bin (or a single .bin).");
        return -1;
    }
    for (int i = 0; i < count; i++) {
        const char *name;

        if (sources[i] == NULL || sources[i][0] == 0) {
            set_err(err, size, "The selected file has no path.");
            return -1;
        }
        if (strlen(sources[i]) >= PC_IMPORT_PATH_MAX) {
            set_err(err, size, "The selected file path is too long.");
            return -1;
        }
        name = base_name(sources[i]);
        if (check_name(name, err, size) != 0) {
            return -1;
        }
        if (ends_with_ci(name, ".chd")) {
            chd = i;
            nchd++;
        } else if (ends_with_ci(name, ".cue")) {
            cue = i;
            ncue++;
        } else if (ends_with_ci(name, ".bin")) {
            bin = i;
            nbin++;
        } else {
            snprintf(other, sizeof(other), "%s", name);
            nother++;
        }
    }
    if (nother != 0) {
        set_err(err, size, "Unsupported file \"%s\". Choose a .chd disc image, a .cue with its .bin, or a single .bin.",
                other);
        return -1;
    }
    if (nchd > 1 || ncue > 1 || nbin > 2) {
        set_err(err, size, "Choose one disc image at a time: a .chd, or a .cue together with its .bin (or a single .bin).");
        return -1;
    }
    if (nchd == 1) {
        if (count != 1) {
            set_err(err, size, "Choose one disc image at a time: a .chd, or a .cue together with its .bin (or a single .bin).");
            return -1;
        }
        plan->kind = PC_IMPORT_KIND_CHD;
        plan->source_count = 1;
        snprintf(plan->source[0], sizeof(plan->source[0]), "%s", sources[chd]);
        snprintf(plan->source_name[0], sizeof(plan->source_name[0]), "%s", base_name(sources[chd]));
        snprintf(plan->disc_name, sizeof(plan->disc_name), "%s", plan->source_name[0]);
    } else if (ncue == 1) {
        if (nbin != 1 || count != 2) {
            set_err(err, size, "Select the .cue file together with its .bin file (choose both in Files).");
            return -1;
        }
        plan->kind = PC_IMPORT_KIND_CUE_BIN;
        plan->source_count = 2;
        snprintf(plan->source[0], sizeof(plan->source[0]), "%s", sources[cue]);
        snprintf(plan->source_name[0], sizeof(plan->source_name[0]), "%s", base_name(sources[cue]));
        snprintf(plan->source[1], sizeof(plan->source[1]), "%s", sources[bin]);
        snprintf(plan->source_name[1], sizeof(plan->source_name[1]), "%s", base_name(sources[bin]));
        snprintf(plan->cue_name, sizeof(plan->cue_name), "%s", plan->source_name[0]);
        snprintf(plan->bin_name, sizeof(plan->bin_name), "%s", plan->source_name[1]);
        snprintf(plan->disc_name, sizeof(plan->disc_name), "%s", plan->cue_name);
    } else if (nbin == 1) {
        size_t n = strlen(base_name(sources[bin]));
        size_t stem = n - 4;

        if (stem == 0 || stem + 4 >= sizeof(plan->cue_name)) {
            set_err(err, size, "The file name \"%s\" cannot be used for a single .bin import; rename it and try again.",
                    base_name(sources[bin]));
            return -1;
        }
        plan->kind = PC_IMPORT_KIND_BIN;
        plan->source_count = 1;
        snprintf(plan->source[0], sizeof(plan->source[0]), "%s", sources[bin]);
        snprintf(plan->source_name[0], sizeof(plan->source_name[0]), "%s", base_name(sources[bin]));
        snprintf(plan->bin_name, sizeof(plan->bin_name), "%s", plan->source_name[0]);
        snprintf(plan->cue_name, sizeof(plan->cue_name), "%.*s.cue", (int)stem, plan->source_name[0]);
        snprintf(plan->disc_name, sizeof(plan->disc_name), "%s", plan->cue_name);
    } else {
        set_err(err, size, "Choose one disc image at a time: a .chd, or a .cue together with its .bin (or a single .bin).");
        return -1;
    }
    return 0;
}

int pc_import_make_plan(const char *const *sources, int count, PcImportPlan *plan, char *err, size_t err_size) {
    uint64_t total = 0;

    if (plan == NULL) {
        set_err(err, err_size, "No import destination.");
        return -1;
    }
    if (make_plan_clear(sources, count, plan, err, err_size) != 0) {
        return -1;
    }
    for (int i = 0; i < plan->source_count; i++) {
        struct stat st;

        if (stat(plan->source[i], &st) != 0) {
            set_err(err, err_size, "Cannot read \"%s\": %s.", plan->source_name[i], strerror(errno));
            return -1;
        }
        if (!S_ISREG(st.st_mode)) {
            set_err(err, err_size, "\"%s\" is not a regular file.", plan->source_name[i]);
            return -1;
        }
        if (st.st_size <= 0) {
            set_err(err, err_size, "\"%s\" is empty; choose the complete disc image.", plan->source_name[i]);
            return -1;
        }
        if ((uint64_t)st.st_size > UINT64_MAX - total) {
            set_err(err, err_size, "The selected files are too large to import.");
            return -1;
        }
        total += (uint64_t)st.st_size;
    }
    if (plan->kind == PC_IMPORT_KIND_BIN) {
        char cue[PC_IMPORT_NAME_MAX + 128];
        size_t len;

        if (pc_import_synthetic_cue(plan->bin_name, cue, sizeof(cue)) != 0) {
            set_err(err, err_size, "Cannot create the CUE sheet for this .bin file.");
            return -1;
        }
        len = strlen(cue);
        if (total > UINT64_MAX - len) {
            set_err(err, err_size, "The selected files are too large to import.");
            return -1;
        }
        total += len;
    }
    plan->total_bytes = total;
    return 0;
}

int pc_import_synthetic_cue(const char *bin_name, char *out, size_t size) {
    int n;

    if (bin_name == NULL || strpbrk(bin_name, "\"\\\r\n") != NULL) {
        return -1;
    }
    n = snprintf(out, size, "FILE \"%s\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n", bin_name);
    return n < 0 || (size_t)n >= size ? -1 : 0;
}

int pc_import_config_dir(const char *config_path, char *out, size_t size) {
    const char *slash;
    size_t prefix;
    int n;

    if (config_path == NULL || config_path[0] == 0) {
        return -1;
    }
    slash = strrchr(config_path, '/');
    if (slash == NULL) {
        return -1;
    }
    prefix = (size_t)(slash - config_path);
    if (prefix == 0) {
        n = snprintf(out, size, "/");
    } else {
        n = snprintf(out, size, "%.*s", (int)prefix, config_path);
    }
    return n < 0 || (size_t)n >= size ? -1 : 0;
}

static int import_subdir(const char *config_path, const char *leaf, char *out, size_t size) {
    char dir[PC_IMPORT_PATH_MAX];
    int n;

    if (pc_import_config_dir(config_path, dir, sizeof(dir)) != 0) {
        return -1;
    }
    n = snprintf(out, size, "%s/import/%s", dir, leaf);
    return n < 0 || (size_t)n >= size ? -1 : 0;
}

int pc_import_current_dir(const char *config_path, char *out, size_t size) {
    return import_subdir(config_path, "current", out, size);
}

int pc_import_staging_dir(const char *config_path, char *out, size_t size) {
    return import_subdir(config_path, "staging", out, size);
}

static int import_previous_dir(const char *config_path, char *out, size_t size) {
    return import_subdir(config_path, "previous", out, size);
}

int pc_import_relative_disc(const PcImportPlan *plan, char *out, size_t size) {
    int n;

    if (plan == NULL || plan->disc_name[0] == 0) {
        return -1;
    }
    n = snprintf(out, size, "import/current/%s", plan->disc_name);
    return n < 0 || (size_t)n >= size ? -1 : 0;
}

int pc_import_absolute_disc(const char *config_path, const PcImportPlan *plan, char *out, size_t size) {
    char dir[PC_IMPORT_PATH_MAX];
    int n;

    if (plan == NULL || plan->disc_name[0] == 0 || pc_import_current_dir(config_path, dir, sizeof(dir)) != 0) {
        return -1;
    }
    n = snprintf(out, size, "%s/%s", dir, plan->disc_name);
    return n < 0 || (size_t)n >= size ? -1 : 0;
}

void pc_import_format_size(uint64_t bytes, char *out, size_t size) {
    static const char *const units[] = {"B", "KB", "MB", "GB", "TB"};
    double value = (double)bytes;
    size_t unit = 0;

    while (value >= 1024.0 && unit + 1 < sizeof(units) / sizeof(*units)) {
        value /= 1024.0;
        unit++;
    }
    if (unit == 0) {
        snprintf(out, size, "%llu B", (unsigned long long)bytes);
    } else {
        snprintf(out, size, "%.1f %s", value, units[unit]);
    }
}

#ifdef _WIN32
int pc_import_free_bytes(const char *path, uint64_t *out) {
    (void)path;
    (void)out;
    return -1;
}

static int remove_tree(const char *path) {
    struct _stat st;

    if (_stat(path, &st) != 0) {
        return errno == ENOENT ? 0 : -1;
    }
    if ((st.st_mode & _S_IFDIR) == 0) {
        return _unlink(path);
    }
    /* The imported directory holds only the files written by this module (flat); remove them by name later. */
    return _rmdir(path);
}

static int sync_fd(int fd) {
    return _commit(fd);
}

static void set_file_mode(int fd) {
    (void)fd;
}
#else
static int remove_tree(const char *path) {
    struct stat st;

    if (lstat(path, &st) != 0) {
        return errno == ENOENT ? 0 : -1;
    }
    if (!S_ISDIR(st.st_mode)) {
        return unlink(path);
    }
    DIR *dir = opendir(path);
    if (dir == NULL) {
        return -1;
    }
    int rc = 0;
    struct dirent *entry;

    while ((entry = readdir(dir)) != NULL) {
        char child[PC_IMPORT_PATH_MAX];
        int n;

        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        n = snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        if (n < 0 || (size_t)n >= sizeof(child) || remove_tree(child) != 0) {
            rc = -1;
            break;
        }
    }
    closedir(dir);
    if (rc == 0 && rmdir(path) != 0) {
        rc = -1;
    }
    return rc;
}

static int sync_fd(int fd) {
    return fsync(fd);
}

static void set_file_mode(int fd) {
    (void)fchmod(fd, 0600);
}

static int free_bytes_at(const char *path, uint64_t *out) {
    char buf[PC_IMPORT_PATH_MAX];

    if (path == NULL || path[0] == 0 || strlen(path) >= sizeof(buf)) {
        return -1;
    }
    snprintf(buf, sizeof(buf), "%s", path);
    for (;;) {
        struct statvfs vfs;

        if (statvfs(buf, &vfs) == 0) {
            uint64_t block = vfs.f_frsize != 0 ? (uint64_t)vfs.f_frsize : (uint64_t)vfs.f_bsize;
            uint64_t blocks = (uint64_t)vfs.f_bavail;

            *out = block != 0 && blocks > UINT64_MAX / block ? UINT64_MAX : blocks * block;
            return 0;
        }
        char *slash = strrchr(buf, '/');
        if (slash == NULL) {
            return -1;
        }
        if (slash == buf) {
            buf[1] = 0;
        } else {
            *slash = 0;
        }
    }
}

int pc_import_free_bytes(const char *path, uint64_t *out) {
    return free_bytes_at(path, out);
}
#endif

static int ensure_dir(const char *dir, char *err, size_t size) {
    char probe[PC_IMPORT_PATH_MAX];
    int n = snprintf(probe, sizeof(probe), "%s/.keep", dir);

    if (n < 0 || (size_t)n >= sizeof(probe)) {
        set_err(err, size, "The imported disc path is too long.");
        return -1;
    }
    if (pc_user_ensure_parent(probe, err, size) != 0) {
        return -1;
    }
    return 0;
}

static int write_synthetic_cue(const char *dst, const char *bin_name, char *err, size_t size) {
    char cue[PC_IMPORT_NAME_MAX + 128];
    char tmp[PC_IMPORT_PATH_MAX];
    FILE *file;
    int n;

    if (pc_import_synthetic_cue(bin_name, cue, sizeof(cue)) != 0) {
        set_err(err, size, "Cannot create the CUE sheet for this .bin file.");
        return -1;
    }
    n = snprintf(tmp, sizeof(tmp), "%s.part", dst);
    if (n < 0 || (size_t)n >= sizeof(tmp)) {
        set_err(err, size, "The imported disc path is too long.");
        return -1;
    }
    file = fopen(tmp, "wb");
    if (file == NULL) {
        set_err(err, size, "Cannot create the imported CUE sheet: %s.", strerror(errno));
        return -1;
    }
    {
        int failed = 0;

        set_file_mode(fileno(file));
        if (fputs(cue, file) == EOF || fflush(file) != 0 || sync_fd(fileno(file)) != 0) {
            failed = 1;
        }
        if (fclose(file) != 0) {
            failed = 1;
        }
        if (failed) {
            set_err(err, size, "Cannot write the imported CUE sheet: %s.", strerror(errno));
            unlink(tmp);
            return -1;
        }
    }
    if (rename(tmp, dst) != 0) {
        set_err(err, size, "Cannot save the imported CUE sheet: %s.", strerror(errno));
        unlink(tmp);
        return -1;
    }
    return 0;
}

static int copy_one(const char *src, const char *name, const char *dst, uint64_t *done, uint64_t total,
                    PcImportProgressFn progress, void *user, char *err, size_t size) {
    char tmp[PC_IMPORT_PATH_MAX];
    char *buf = NULL;
    FILE *in = NULL, *out = NULL;
    int failed = 0;
    int n;

    n = snprintf(tmp, sizeof(tmp), "%s.part", dst);
    if (n < 0 || (size_t)n >= sizeof(tmp)) {
        set_err(err, size, "The imported disc path is too long.");
        return -1;
    }
    in = fopen(src, "rb");
    if (in == NULL) {
        set_err(err, size, "Cannot read \"%s\": %s.", name, strerror(errno));
        return -1;
    }
    out = fopen(tmp, "wb");
    if (out == NULL) {
        set_err(err, size, "Cannot create the imported file: %s.", strerror(errno));
        fclose(in);
        return -1;
    }
    set_file_mode(fileno(out));
    buf = (char *)malloc(PC_IMPORT_COPY_CHUNK);
    if (buf == NULL) {
        set_err(err, size, "Not enough memory to copy the disc image.");
        failed = 1;
    }
    while (!failed) {
        size_t got = fread(buf, 1, PC_IMPORT_COPY_CHUNK, in);
        if (got == 0) {
            if (ferror(in)) {
                set_err(err, size, "Cannot read \"%s\": %s.", name, strerror(errno));
                failed = 1;
            }
            break;
        }
        if (fwrite(buf, 1, got, out) != got) {
            set_err(err, size, "Cannot write the imported disc image (is the device out of space?): %s.", strerror(errno));
            failed = 1;
            break;
        }
        *done += (uint64_t)got;
        if (progress != NULL) {
            progress(*done, total, user);
        }
    }
    if (!failed && (fflush(out) != 0 || sync_fd(fileno(out)) != 0)) {
        set_err(err, size, "Cannot save the imported disc image: %s.", strerror(errno));
        failed = 1;
    }
    if (fclose(out) != 0 && !failed) {
        set_err(err, size, "Cannot save the imported disc image: %s.", strerror(errno));
        failed = 1;
    }
    if (fclose(in) != 0 && !failed) {
        set_err(err, size, "Cannot read \"%s\": %s.", name, strerror(errno));
        failed = 1;
    }
    free(buf);
    if (failed) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, dst) != 0) {
        set_err(err, size, "Cannot save the imported file: %s.", strerror(errno));
        unlink(tmp);
        return -1;
    }
    return 0;
}

PcImportDiscState pc_import_check_config(const char *config_path, char *disc_out, size_t disc_size,
                                         char *reason, size_t reason_size) {
    PcUserConfig config;
    char err[PC_IMPORT_ERR_MAX];
    char why[PC_IMPORT_ERR_MAX];

    if (disc_out != NULL && disc_size != 0) {
        disc_out[0] = 0;
    }
    if (reason != NULL && reason_size != 0) {
        reason[0] = 0;
    }
    if (config_path == NULL || config_path[0] == 0) {
        set_err(reason, reason_size, "The player settings file is not available.");
        return PC_IMPORT_DISC_INVALID;
    }
    if (pc_user_config_load(config_path, &config, NULL, err, sizeof(err)) != 0) {
        set_err(reason, reason_size, "Cannot read the player settings: %s.", err);
        return PC_IMPORT_DISC_INVALID;
    }
    if (config.disc[0] == 0) {
        return PC_IMPORT_DISC_MISSING;
    }
    if (disc_out != NULL && disc_size != 0) {
        snprintf(disc_out, disc_size, "%s", config.disc);
    }
    why[0] = 0;
    if (pc_user_disc_check(config.disc, why, sizeof(why)) != 0) {
        set_err(reason, reason_size, "%s", why[0] != 0 ? why : "This disc image is not usable.");
        return PC_IMPORT_DISC_INVALID;
    }
    return PC_IMPORT_DISC_OK;
}

static int restore_previous(const char *current, const char *previous, int had_previous) {
    (void)remove_tree(current);
    if (had_previous) {
        return rename(previous, current);
    }
    return 0;
}

int pc_import_run(const char *config_path, const PcImportPlan *plan, PcImportProgressFn progress, void *user,
                  char *disc_out, size_t disc_size, char *err, size_t err_size) {
    char config_dir[PC_IMPORT_PATH_MAX];
    char staging[PC_IMPORT_PATH_MAX], current[PC_IMPORT_PATH_MAX], previous[PC_IMPORT_PATH_MAX];
    char staging_disc[PC_IMPORT_PATH_MAX], current_disc[PC_IMPORT_PATH_MAX];
    char relative[PC_IMPORT_PATH_MAX];
    char why[PC_IMPORT_ERR_MAX];
    uint64_t done = 0;
    int had_previous = 0;
    struct stat st;

    if (err != NULL && err_size != 0) {
        err[0] = 0;
    }
    if (disc_out != NULL && disc_size != 0) {
        disc_out[0] = 0;
    }
    if (plan == NULL || plan->kind == PC_IMPORT_KIND_NONE || plan->source_count < 1) {
        set_err(err, err_size, "No disc image was selected.");
        return -1;
    }
    if (pc_import_config_dir(config_path, config_dir, sizeof(config_dir)) != 0 ||
        pc_import_staging_dir(config_path, staging, sizeof(staging)) != 0 ||
        pc_import_current_dir(config_path, current, sizeof(current)) != 0 ||
        import_previous_dir(config_path, previous, sizeof(previous)) != 0 ||
        pc_import_relative_disc(plan, relative, sizeof(relative)) != 0 ||
        snprintf(staging_disc, sizeof(staging_disc), "%s/%s", staging, plan->disc_name) >= (int)sizeof(staging_disc) ||
        snprintf(current_disc, sizeof(current_disc), "%s/%s", current, plan->disc_name) >= (int)sizeof(current_disc)) {
        set_err(err, err_size, "The imported disc path is too long.");
        return -1;
    }

    /* Clear leftovers from an interrupted import, recreate the staging folder, and check free space. */
    if (remove_tree(staging) != 0) {
        set_err(err, err_size, "Cannot clear the disc import staging folder: %s.", strerror(errno));
        return -1;
    }
    if (ensure_dir(staging, err, err_size) != 0) {
        return -1;
    }
    {
        uint64_t free_bytes;

        if (pc_import_free_bytes(config_dir, &free_bytes) == 0 &&
            plan->total_bytes <= UINT64_MAX - PC_IMPORT_SPACE_MARGIN &&
            free_bytes < plan->total_bytes + PC_IMPORT_SPACE_MARGIN) {
            char need_text[48], free_text[48];

            pc_import_format_size(plan->total_bytes + PC_IMPORT_SPACE_MARGIN, need_text, sizeof(need_text));
            pc_import_format_size(free_bytes, free_text, sizeof(free_text));
            set_err(err, err_size, "Not enough free space to import this disc image: need %s, %s available.", need_text,
                    free_text);
            (void)remove_tree(staging);
            return -1;
        }
    }

    if (plan->kind == PC_IMPORT_KIND_CUE_BIN) {
        char dst[PC_IMPORT_PATH_MAX];

        snprintf(dst, sizeof(dst), "%s/%s", staging, plan->cue_name);
        if (copy_one(plan->source[0], plan->source_name[0], dst, &done, plan->total_bytes, progress, user, err, err_size) != 0) {
            (void)remove_tree(staging);
            return -1;
        }
        snprintf(dst, sizeof(dst), "%s/%s", staging, plan->bin_name);
        if (copy_one(plan->source[1], plan->source_name[1], dst, &done, plan->total_bytes, progress, user, err, err_size) != 0) {
            (void)remove_tree(staging);
            return -1;
        }
    } else {
        const char *dest_name = plan->kind == PC_IMPORT_KIND_CHD ? plan->disc_name : plan->bin_name;
        char dst[PC_IMPORT_PATH_MAX];

        snprintf(dst, sizeof(dst), "%s/%s", staging, dest_name);
        if (copy_one(plan->source[0], plan->source_name[0], dst, &done, plan->total_bytes, progress, user, err, err_size) != 0) {
            (void)remove_tree(staging);
            return -1;
        }
        if (plan->kind == PC_IMPORT_KIND_BIN) {
            snprintf(dst, sizeof(dst), "%s/%s", staging, plan->cue_name);
            if (write_synthetic_cue(dst, plan->bin_name, err, err_size) != 0) {
                (void)remove_tree(staging);
                return -1;
            }
            if (progress != NULL) {
                progress(plan->total_bytes, plan->total_bytes, user);
            }
        }
    }

    why[0] = 0;
    if (pc_user_disc_check(staging_disc, why, sizeof(why)) != 0) {
        set_err(err, err_size, "%s", why[0] != 0 ? why : "This disc image is not Mega Man Legends (USA).");
        (void)remove_tree(staging);
        return -1;
    }

    /* Swap the validated staging folder into place, keeping the previous import until config.ini is saved. */
    if (ensure_dir(current, err, err_size) != 0) {
        (void)remove_tree(staging);
        return -1;
    }
    if (remove_tree(previous) != 0) {
        set_err(err, err_size, "Cannot clear the previous disc import: %s.", strerror(errno));
        (void)remove_tree(staging);
        return -1;
    }
    if (stat(current, &st) == 0 && S_ISDIR(st.st_mode)) {
        if (rename(current, previous) != 0) {
            set_err(err, err_size, "Cannot replace the previous disc import: %s.", strerror(errno));
            (void)remove_tree(staging);
            return -1;
        }
        had_previous = 1;
    }
    if (rename(staging, current) != 0) {
        set_err(err, err_size, "Cannot save the imported disc image: %s.", strerror(errno));
        (void)remove_tree(staging);
        (void)restore_previous(current, previous, had_previous);
        return -1;
    }
    {
        PcUserConfig config;
        char cerr[PC_IMPORT_ERR_MAX];
        int created = 0;

        if (pc_user_config_load(config_path, &config, &created, cerr, sizeof(cerr)) != 0) {
            set_err(err, err_size, "Cannot read the player settings: %s.", cerr);
            (void)restore_previous(current, previous, had_previous);
            return -1;
        }
        snprintf(config.disc, sizeof(config.disc), "%s", relative);
        pc_user_config_add_recent(&config, current_disc);
        if (pc_user_config_save(config_path, &config, cerr, sizeof(cerr)) != 0) {
            set_err(err, err_size, "Cannot save the player settings: %s.", cerr);
            (void)restore_previous(current, previous, had_previous);
            return -1;
        }
    }
    if (had_previous) {
        (void)remove_tree(previous);
    }
    if (disc_out != NULL && disc_size != 0) {
        snprintf(disc_out, disc_size, "%s", current_disc);
    }
    if (progress != NULL) {
        progress(plan->total_bytes, plan->total_bytes, user);
    }
    return 0;
}
