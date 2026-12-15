#ifndef PC_USER_IMPORT_H
#define PC_USER_IMPORT_H

/* Disc image import into the player's sandbox (iOS issue #27).
 *
 * The game ships no disc image: the player copies their own NTSC-U image (a .chd, a .cue together with its .bin,
 * or a single .bin for which a single-track MODE2/2352 .cue is generated) into the player directory beside
 * config.ini (`import/current`), validates it with the same US executable fingerprint as the desktop launcher
 * (`pc_user_disc_check`), and records the relative `disc=import/current/...` path in config.ini. The old imported
 * image stays in place until the new one validates; a rejected file leaves config and the previous import untouched.
 *
 * Path/name/state/copy functions are plain C (unit-tested in tests/test_pc_ios.py); the UIKit picker/onboarding
 * bridge lives in src/pc/gpu/metal/ios_runtime.mm. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PC_IMPORT_NAME_MAX 201
#define PC_IMPORT_PATH_MAX 4096
#define PC_IMPORT_ERR_MAX 512
#define PC_IMPORT_MAX_SOURCES 2

typedef enum {
    PC_IMPORT_KIND_NONE = 0,
    PC_IMPORT_KIND_CHD,     /* one .chd file */
    PC_IMPORT_KIND_CUE_BIN, /* a .cue and its .bin selected together */
    PC_IMPORT_KIND_BIN      /* one .bin; a single-track MODE2/2352 .cue is generated */
} PcImportKind;

typedef struct {
    PcImportKind kind;
    int source_count;
    char source[PC_IMPORT_MAX_SOURCES][PC_IMPORT_PATH_MAX];
    char source_name[PC_IMPORT_MAX_SOURCES][PC_IMPORT_NAME_MAX];
    char disc_name[PC_IMPORT_NAME_MAX]; /* the file config.ini points to: .chd or .cue */
    char cue_name[PC_IMPORT_NAME_MAX];  /* .cue name for CUE_BIN/BIN, empty for CHD */
    char bin_name[PC_IMPORT_NAME_MAX];  /* .bin name for CUE_BIN/BIN, empty for CHD */
    uint64_t total_bytes;               /* source bytes plus a generated cue */
} PcImportPlan;

typedef enum {
    PC_IMPORT_DISC_OK = 0,
    PC_IMPORT_DISC_MISSING, /* no disc configured yet */
    PC_IMPORT_DISC_INVALID  /* configured path is missing, unreadable or not the US disc */
} PcImportDiscState;

/* Progress callback (runs on the caller's copy thread): copied bytes so far and the plan total. */
typedef void (*PcImportProgressFn)(uint64_t copied, uint64_t total, void *user);

/* Plans an import from one selected file (.chd or .bin) or two (.cue and .bin, either order). Does not copy or
 * validate the disc; stats the sources for their sizes. 0 on success, -1 with a user-facing reason in err. */
int pc_import_make_plan(const char *const *sources, int count, PcImportPlan *plan, char *err, size_t err_size);

/* Paths from the config file path: its directory, import/current and import/staging, the relative config disc
 * value (`import/current/<name>`) and the absolute current path. 0 or -1. */
int pc_import_config_dir(const char *config_path, char *out, size_t size);
int pc_import_current_dir(const char *config_path, char *out, size_t size);
int pc_import_staging_dir(const char *config_path, char *out, size_t size);
int pc_import_relative_disc(const PcImportPlan *plan, char *out, size_t size);
int pc_import_absolute_disc(const char *config_path, const PcImportPlan *plan, char *out, size_t size);

/* The CUE text a single .bin import writes (quotes the BIN file name; the one supported track shape). */
int pc_import_synthetic_cue(const char *bin_name, char *out, size_t size);

/* Human-readable byte size ("512 B", "623.4 MB") and free space of the filesystem holding path (walking up to an
 * existing ancestor when path does not exist). pc_import_free_bytes returns -1 when the platform has no answer. */
void pc_import_format_size(uint64_t bytes, char *out, size_t size);
int pc_import_free_bytes(const char *path, uint64_t *out);

/* Checks the disc configured in config.ini (without creating the file): OK, MISSING, or INVALID with the reason
 * (and the resolved configured path in disc_out when one is set). */
PcImportDiscState pc_import_check_config(const char *config_path, char *disc_out, size_t disc_size,
                                         char *reason, size_t reason_size);

/* Copies and validates plan into import/staging, atomically moves it to import/current, and writes the relative
 * disc and recent entry into config.ini. Validation uses pc_user_disc_check (US disc fingerprint). On any failure
 * the previous import and config remain, the staging directory is removed, and err holds the reason. */
int pc_import_run(const char *config_path, const PcImportPlan *plan, PcImportProgressFn progress, void *user,
                  char *disc_out, size_t disc_size, char *err, size_t err_size);

#ifdef __cplusplus
}
#endif

#endif
