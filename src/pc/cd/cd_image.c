/* CUE/BIN and CHD sectors (docs/pc-port.md, "CD layer"). The CUE reader follows psx-spx,
 * "CDROM File Formats" and "CDROM Sector Encoding". The CHD backend uses libchdr; CD track padding,
 * pregaps and audio byte order follow the CHD format in MAME's src/lib/util/cdrom.cpp. */
#define _FILE_OFFSET_BITS 64
#include "cd_image.h"
#include "pc_log.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <libchdr/chd.h>

#define CHD_FRAME_SIZE 2448  /* raw sector followed by 96 subcode bytes */
#define CHD_MAX_TRACKS 99

typedef struct {
    u32 start, frames, stored_start, pregap, postgap;
    int audio;
} ChdTrack;

struct PcCdImage {
    FILE *bin;
    u32 sectors;
    chd_file *chd;
    u8 *hunk;
    u32 hunkbytes, cached_hunk, tracks;
    ChdTrack track[CHD_MAX_TRACKS];
};

static void set_err(char *err, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

static void set_err(char *err, size_t n, const char *fmt, ...) {
    va_list ap;

    if (err == NULL || n == 0) {
        return;
    }
    va_start(ap, fmt);
    vsnprintf(err, n, fmt, ap);
    va_end(ap);
}

/* ---- the CUE sheet ---- */

/* the next whitespace-separated token of `*s` (a "..." token keeps its inner spaces, the quotes are removed);
 * 0 when the line has no more, -1 for an unterminated quote */
static int next_token(const char **s, char *tok, size_t size) {
    const char *p = *s;
    size_t n = 0;

    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p == 0) {
        return 0;
    }
    if (*p == '"') {
        p++;
        while (*p != '"') {
            if (*p == 0) {
                return -1;
            }
            if (n + 1 >= size) {
                return -2;
            }
            tok[n++] = *p++;
        }
        p++;
    } else {
        while (*p != 0 && *p != ' ' && *p != '\t') {
            if (n + 1 >= size) {
                return -2;
            }
            tok[n++] = *p++;
        }
    }
    tok[n] = 0;
    *s = p;
    return 1;
}

/* mm:ss:ff all-digit, two digits each; 0 if it is, -1 if not; the values in `v` */
static int parse_msf(const char *t, u32 v[3]) {
    int i;

    if (strlen(t) != 8 || t[2] != ':' || t[5] != ':') {
        return -1;
    }
    for (i = 0; i < 3; i++) {
        const char *d = t + 3 * i;

        if (!isdigit((unsigned char)d[0]) || !isdigit((unsigned char)d[1])) {
            return -1;
        }
        v[i] = (u32)((d[0] - '0') * 10 + (d[1] - '0'));
    }
    return 0;
}

int pc_cd_cue_parse(const char *text, PcCdCue *out, char *err, size_t err_size) {
    int have_file = 0, have_track = 0, have_index = 0;
    int line_no = 0;
    const char *p = text;

    memset(out, 0, sizeof(*out));
    while (*p != 0) {
        char line[1024];
        char tok[512], arg[512], arg2[512], extra[512];
        const char *s;
        size_t len = 0;
        int r;

        while (p[len] != 0 && p[len] != '\n') {
            len++;
        }
        line_no++;
        if (len >= sizeof(line)) {
            set_err(err, err_size, "cue line %d: longer than %zu characters", line_no, sizeof(line) - 1);
            return -1;
        }
        memcpy(line, p, len);
        line[len] = 0;
        p += len;
        if (*p == '\n') {
            p++;
        }
        while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == ' ' || line[len - 1] == '\t')) {
            line[--len] = 0;
        }
        s = line;
        r = next_token(&s, tok, sizeof(tok));
        if (r == 0) {
            continue;    /* a blank line */
        }
        if (r < 0) {
            set_err(err, err_size, "cue line %d: unterminated quote or a token that is too long", line_no);
            return -1;
        }
        if (strcasecmp(tok, "REM") == 0) {
            continue;
        }
        if (strcasecmp(tok, "FILE") == 0) {
            if (have_file) {
                set_err(err, err_size, "cue line %d: a second FILE (only a single-file image is supported)", line_no);
                return -1;
            }
            if (next_token(&s, arg, sizeof(arg)) != 1 || next_token(&s, arg2, sizeof(arg2)) != 1 ||
                next_token(&s, extra, sizeof(extra)) != 0) {
                set_err(err, err_size, "cue line %d: expected FILE \"name\" BINARY", line_no);
                return -1;
            }
            if (strcasecmp(arg2, "BINARY") != 0) {
                set_err(err, err_size, "cue line %d: FILE type \"%s\" is not supported (only BINARY)", line_no, arg2);
                return -1;
            }
            if (arg[0] == 0) {
                set_err(err, err_size, "cue line %d: FILE with an empty name", line_no);
                return -1;
            }
            snprintf(out->file, sizeof(out->file), "%s", arg);
            have_file = 1;
        } else if (strcasecmp(tok, "TRACK") == 0) {
            if (!have_file) {
                set_err(err, err_size, "cue line %d: TRACK before FILE", line_no);
                return -1;
            }
            if (have_track) {
                set_err(err, err_size, "cue line %d: a second TRACK (only a single-track image is supported)", line_no);
                return -1;
            }
            if (next_token(&s, arg, sizeof(arg)) != 1 || next_token(&s, arg2, sizeof(arg2)) != 1 ||
                next_token(&s, extra, sizeof(extra)) != 0) {
                set_err(err, err_size, "cue line %d: expected TRACK 01 MODE2/2352", line_no);
                return -1;
            }
            if (strcmp(arg, "01") != 0 && strcmp(arg, "1") != 0) {
                set_err(err, err_size, "cue line %d: TRACK number \"%s\" (only track 1 is supported)", line_no, arg);
                return -1;
            }
            if (strcasecmp(arg2, "MODE2/2352") != 0) {
                set_err(err, err_size, "cue line %d: track type \"%s\" is not supported (only MODE2/2352)", line_no,
                        arg2);
                return -1;
            }
            have_track = 1;
        } else if (strcasecmp(tok, "INDEX") == 0) {
            u32 msf[3];

            if (!have_track) {
                set_err(err, err_size, "cue line %d: INDEX before TRACK", line_no);
                return -1;
            }
            if (have_index) {
                set_err(err, err_size, "cue line %d: a second INDEX (only INDEX 01 is supported)", line_no);
                return -1;
            }
            if (next_token(&s, arg, sizeof(arg)) != 1 || next_token(&s, arg2, sizeof(arg2)) != 1 ||
                next_token(&s, extra, sizeof(extra)) != 0 || parse_msf(arg2, msf) != 0) {
                set_err(err, err_size, "cue line %d: expected INDEX 01 mm:ss:ff", line_no);
                return -1;
            }
            if (strcmp(arg, "01") != 0 && strcmp(arg, "1") != 0) {
                set_err(err, err_size, "cue line %d: INDEX \"%s\" is not supported (only INDEX 01)", line_no, arg);
                return -1;
            }
            if (msf[0] != 0 || msf[1] != 0 || msf[2] != 0) {
                set_err(err, err_size, "cue line %d: INDEX 01 at %s is not supported (the track starts at the first "
                        "sector of the file: 00:00:00)", line_no, arg2);
                return -1;
            }
            have_index = 1;
        } else {
            set_err(err, err_size, "cue line %d: unsupported command \"%s\"", line_no, tok);
            return -1;
        }
    }
    if (!have_file || !have_track || !have_index) {
        set_err(err, err_size, "cue: missing %s", !have_file ? "FILE" : !have_track ? "TRACK" : "INDEX 01");
        return -1;
    }
    return 0;
}

/* ---- the image ---- */

#define CUE_MAX_SIZE (64 * 1024)

/* the whole cue file as a NUL-terminated string; a cue sheet of this shape is a few lines, so a big file is not one */
static char *read_cue_file(const char *path, char *err, size_t err_size) {
    FILE *f = fopen(path, "rb");
    char *buf;
    size_t n;

    if (f == NULL) {
        set_err(err, err_size, "cannot open cue \"%s\": %s", path, strerror(errno));
        return NULL;
    }
    buf = malloc(CUE_MAX_SIZE + 1);
    if (buf == NULL) {
        fclose(f);
        set_err(err, err_size, "out of memory");
        return NULL;
    }
    n = fread(buf, 1, CUE_MAX_SIZE + 1, f);
    if (ferror(f) || n > CUE_MAX_SIZE) {
        set_err(err, err_size, "cue \"%s\": %s", path, ferror(f) ? "read error" : "larger than 64 KiB, not a cue sheet");
        fclose(f);
        free(buf);
        return NULL;
    }
    fclose(f);
    buf[n] = 0;
    if (memchr(buf, 0, n) != NULL) {
        set_err(err, err_size, "cue \"%s\": contains a NUL byte, not a text file", path);
        free(buf);
        return NULL;
    }
    return buf;
}

/* `name` relative to the directory of `cue_path`; an absolute name is used as it is */
static int join_path(const char *cue_path, const char *name, char *out, size_t size) {
    const char *slash = strrchr(cue_path, '/');
    int n;

    if (name[0] == '/' || slash == NULL) {
        n = snprintf(out, size, "%s", name);
    } else {
        n = snprintf(out, size, "%.*s/%s", (int)(slash - cue_path), cue_path, name);
    }
    return (n < 0 || (size_t)n >= size) ? -1 : 0;
}

/* Bounded decimal metadata fields; unlike scanf integer conversions, overflow is an ordinary error. */
static int chd_uint(const char *text, unsigned *value) {
    char *end;
    unsigned long n;

    errno = 0;
    n = strtoul(text, &end, 10);
    if (errno || *text == 0 || *end != 0 || n > UINT32_MAX) {
        return -1;
    }
    *value = (unsigned)n;
    return 0;
}

/* CHTR/CHT2 formats are declared by libchdr's public chd.h. Each stored track is rounded up to four
 * frames; that padding is not a disc sector. Keep subcode in the hunk, pass only the raw 2352 bytes on.
 * Raw MODE1/MODE2 and AUDIO tracks are accepted; cooked tracks would need sector reconstruction. */
static PcCdImage *open_chd(const char *path, char *err, size_t err_size) {
    PcCdImage *image = calloc(1, sizeof(*image));
    const chd_header *header;
    chd_error result;
    uint64_t stored = 0, sectors = 0;
    u32 i;

    if (image == NULL) {
        set_err(err, err_size, "out of memory");
        return NULL;
    }
    result = chd_open(path, CHD_OPEN_READ, NULL, &image->chd);
    if (result != CHDERR_NONE) {
        set_err(err, err_size, "CHD: %s: %s", path, chd_error_string(result));
        free(image);
        return NULL;
    }
    header = chd_get_header(image->chd);
    if (header->unitbytes != CHD_FRAME_SIZE || header->hunkbytes == 0 ||
        header->hunkbytes % CHD_FRAME_SIZE != 0 || header->hunkbytes > 64 * 1024 * 1024 ||
        header->logicalbytes % CHD_FRAME_SIZE != 0) {
        set_err(err, err_size, "CHD: expected 2448-byte CD frames and whole-frame hunks (at most 64 MiB)");
        goto fail;
    }
    for (i = 0; i <= CHD_MAX_TRACKS; i++) {
        char text[256], type[32], subtype[32], pgtype[32], pgsub[32];
        char num[32], count[32], pre[32] = "0", post[32] = "0";
        unsigned number, frames, pregap = 0, postgap = 0;
        uint32_t length;
        int fields, used = 0, modern = 1;
        ChdTrack *track;

        result = chd_get_metadata(image->chd, CDROM_TRACK_METADATA2_TAG, i, text, sizeof(text), &length, NULL, NULL);
        if (result == CHDERR_METADATA_NOT_FOUND) {
            modern = 0;
            result = chd_get_metadata(image->chd, CDROM_TRACK_METADATA_TAG, i, text, sizeof(text), &length, NULL, NULL);
        }
        if (result == CHDERR_METADATA_NOT_FOUND) {
            break;
        }
        if (result != CHDERR_NONE || length == 0 || length >= sizeof(text) || i == CHD_MAX_TRACKS) {
            set_err(err, err_size, "CHD: invalid CD track metadata");
            goto fail;
        }
        text[length] = 0;
        if (modern) {
            fields = sscanf(text, "TRACK:%31[0-9] TYPE:%31s SUBTYPE:%31s FRAMES:%31[0-9] PREGAP:%31[0-9] PGTYPE:%31s PGSUB:%31s POSTGAP:%31[0-9]%n",
                            num, type, subtype, count, pre, pgtype, pgsub, post, &used);
        } else {
            fields = sscanf(text, "TRACK:%31[0-9] TYPE:%31s SUBTYPE:%31s FRAMES:%31[0-9]%n", num, type, subtype, count, &used);
        }
        if (fields != (modern ? 8 : 4) || text[used] != 0 || chd_uint(num, &number) || chd_uint(count, &frames) ||
            chd_uint(pre, &pregap) || chd_uint(post, &postgap) || number != i + 1 || frames == 0 ||
            (modern && pgtype[0] == 'V' && pregap > frames) || (strcmp(type, "MODE2_RAW") && strcmp(type, "MODE1_RAW") && strcmp(type, "AUDIO")) ||
            (strcmp(subtype, "NONE") && strcmp(subtype, "RW") && strcmp(subtype, "RW_RAW"))) {
            set_err(err, err_size, "CHD: track %u: expected sequential raw CD tracks", i + 1);
            goto fail;
        }
        /* A V-prefixed PGTYPE means the pregap's frames are stored in the CHD. Otherwise it is a
         * generated gap before the stored frames. POSTGAP is generated after them. */
        track = &image->track[i];
        track->start = (u32)sectors;
        track->stored_start = (u32)stored;
        track->pregap = modern && pgtype[0] != 'V' ? pregap : 0;
        track->postgap = postgap;
        track->audio = strcmp(type, "AUDIO") == 0;
        sectors += (uint64_t)frames + track->pregap + postgap;
        stored += ((uint64_t)frames + 3) & ~(uint64_t)3;
        if (sectors > 0x7FFFFFFF - PC_CD_PREGAP || stored > header->logicalbytes / CHD_FRAME_SIZE) {
            set_err(err, err_size, "CHD: track extents exceed the image or LBA range");
            goto fail;
        }
        track->frames = frames + track->pregap + postgap;
        image->tracks++;
    }
    if (image->tracks == 0 || stored != header->logicalbytes / CHD_FRAME_SIZE) {
        set_err(err, err_size, "CHD: missing CD metadata or inconsistent track storage size");
        goto fail;
    }
    image->sectors = (u32)sectors;
    image->hunkbytes = header->hunkbytes;
    image->cached_hunk = (u32)-1;
    image->hunk = malloc(image->hunkbytes);
    if (image->hunk == NULL) {
        set_err(err, err_size, "CHD: out of memory for hunk");
        goto fail;
    }
    return image;
fail:
    pc_cd_image_close(image);
    return NULL;
}

PcCdImage *pc_cd_image_open(const char *cue_path, char *err, size_t err_size) {
    char path[1024];
    PcCdCue cue;
    char *text;
    FILE *bin;
    PcCdImage *image;
    long long size;
    int r;

    /* Detect by magic as well as suffix, so renamed CHDs work and a damaged .chd fails as a CHD. */
    unsigned char magic[8];
    size_t len = strlen(cue_path);
    FILE *probe = fopen(cue_path, "rb");
    int is_chd = len >= 4 && strcasecmp(cue_path + len - 4, ".chd") == 0;
    if (probe != NULL) {
        if (fread(magic, 1, sizeof(magic), probe) == sizeof(magic) && memcmp(magic, "MComprHD", 8) == 0) {
            is_chd = 1;
        }
        fclose(probe);
    }
    PC_LOG_INFO("cd", "image open: path=%s", cue_path);
    if (is_chd) {
        PcCdImage *chd = open_chd(cue_path, err, err_size);
        if (chd != NULL) {
            PC_LOG_INFO("cd", "CHD image open: path=%s sectors=%u tracks=%u", cue_path, chd->sectors, chd->tracks);
        } else {
            PC_LOG_ERROR("cd", "CHD image open failed: %s: %s", cue_path, err != NULL ? err : "");
        }
        return chd;
    }

    text = read_cue_file(cue_path, err, err_size);
    if (text == NULL) {
        PC_LOG_ERROR("cd", "cue read failed: %s: %s", cue_path, err != NULL ? err : "");
        return NULL;
    }
    r = pc_cd_cue_parse(text, &cue, err, err_size);
    free(text);
    if (r != 0) {
        PC_LOG_ERROR("cd", "cue parse failed: %s: %s", cue_path, err != NULL ? err : "");
        return NULL;
    }
    if (join_path(cue_path, cue.file, path, sizeof(path)) != 0) {
        set_err(err, err_size, "the FILE path of \"%s\" is too long", cue_path);
        PC_LOG_ERROR("cd", "cue path too long: %s", cue_path);
        return NULL;
    }
    bin = fopen(path, "rb");
    if (bin == NULL) {
        set_err(err, err_size, "cannot open the image \"%s\" named by \"%s\": %s", path, cue_path, strerror(errno));
        PC_LOG_ERROR("cd", "bin open failed: %s (from %s): %s", path, cue_path, strerror(errno));
        return NULL;
    }
    if (fseeko(bin, 0, SEEK_END) != 0 || (size = (long long)ftello(bin)) < 0) {
        set_err(err, err_size, "cannot get the size of \"%s\": %s", path, strerror(errno));
        PC_LOG_ERROR("cd", "bin size failed: %s: %s", path, strerror(errno));
        fclose(bin);
        return NULL;
    }
    if (size == 0 || size % PC_CD_SECTOR_SIZE != 0 || size / PC_CD_SECTOR_SIZE > 0x7FFFFFFF - PC_CD_PREGAP) {
        set_err(err, err_size, "\"%s\" is %lld bytes: not a whole number (at least one) of %d-byte sectors", path, size,
                PC_CD_SECTOR_SIZE);
        PC_LOG_ERROR("cd", "bin size invalid: %s: %lld bytes", path, size);
        fclose(bin);
        return NULL;
    }
    image = calloc(1, sizeof(*image));
    if (image == NULL) {
        set_err(err, err_size, "out of memory");
        fclose(bin);
        return NULL;
    }
    image->bin = bin;
    image->sectors = (u32)(size / PC_CD_SECTOR_SIZE);
    image->tracks = 1;
    image->track[0].frames = image->sectors;
    PC_LOG_INFO("cd", "CUE/BIN image open: cue=%s bin=%s bytes=%lld sectors=%u", cue_path, path, size, image->sectors);
    return image;
}

void pc_cd_image_close(PcCdImage *image) {
    if (image != NULL) {
        if (image->bin != NULL) {
            fclose(image->bin);
        }
        if (image->chd != NULL) {
            chd_close(image->chd);
        }
        free(image->hunk);
        free(image);
    }
}

u32 pc_cd_image_sector_count(const PcCdImage *image) {
    return image->sectors;
}

u32 pc_cd_image_track_count(const PcCdImage *image) {
    return image->tracks;
}

int pc_cd_image_track(const PcCdImage *image, u32 track, u32 *start, u32 *frames) {
    if (track >= image->tracks) {
        return -1;
    }
    *start = image->track[track].start;
    *frames = image->track[track].frames;
    return 0;
}

int pc_cd_image_read(PcCdImage *image, s32 lba, u8 *out, char *err, size_t err_size) {
    if (lba < 0) {
        set_err(err, err_size, "sector %d is in the pregap, which the image does not hold", (int)lba);
        return -1;
    }
    if ((u32)lba >= image->sectors) {
        set_err(err, err_size, "sector %d is past the end of the image (%u sectors)", (int)lba, (unsigned)image->sectors);
        return -1;
    }
    if (image->chd != NULL) {
        u32 i, relative, hunk;
        uint64_t offset;
        const ChdTrack *track = NULL;
        chd_error result;

        for (i = 0; i < image->tracks; i++) {
            if ((u32)lba - image->track[i].start < image->track[i].frames) {
                track = &image->track[i];
                break;
            }
        }
        if (track == NULL) {
            set_err(err, err_size, "CHD: sector %d has no track", (int)lba);
            return -1;
        }
        relative = (u32)lba - track->start;
        if (relative < track->pregap || relative >= track->frames - track->postgap) {
            memset(out, 0, PC_CD_SECTOR_SIZE);
            return 0;
        }
        offset = ((uint64_t)track->stored_start + relative - track->pregap) * CHD_FRAME_SIZE;
        hunk = (u32)(offset / image->hunkbytes);
        if (hunk != image->cached_hunk) {
            image->cached_hunk = (u32)-1;
            result = chd_read(image->chd, hunk, image->hunk);
            if (result != CHDERR_NONE) {
                set_err(err, err_size, "CHD: reading sector %d: %s", (int)lba, chd_error_string(result));
                return -1;
            }
            image->cached_hunk = hunk;
        }
        memcpy(out, image->hunk + offset % image->hunkbytes, PC_CD_SECTOR_SIZE);
        /* CHD's CD audio samples are big endian; BINARY CUE sectors use little endian samples. */
        if (track->audio) {
            for (i = 0; i < PC_CD_SECTOR_SIZE; i += 2) {
                u8 byte = out[i];
                out[i] = out[i + 1];
                out[i + 1] = byte;
            }
        }
        return 0;
    }
    if (fseeko(image->bin, (off_t)lba * PC_CD_SECTOR_SIZE, SEEK_SET) != 0 ||
        fread(out, 1, PC_CD_SECTOR_SIZE, image->bin) != PC_CD_SECTOR_SIZE) {
        set_err(err, err_size, "reading sector %d of the image failed: %s", (int)lba,
                ferror(image->bin) ? strerror(errno) : "short read");
        PC_LOG_ERROR("cd", "sector read failed: lba=%d: %s", (int)lba, err != NULL ? err : "short read");
        return -1;
    }
    PC_LOG_TRACE("cd", "sector read ok: lba=%d", (int)lba);
    return 0;
}

/* ---- BCD and MSF ---- */

int pc_cd_bcd_valid(u8 b) {
    return (b & 0x0F) <= 9 && (b >> 4) <= 9;
}

u8 pc_cd_to_bcd(u32 n) {
    return (u8)(((n / 10) << 4) | (n % 10));
}

s32 pc_cd_from_bcd(u8 b) {
    return (s32)((b >> 4) * 10 + (b & 0x0F));
}

s32 pc_cd_msf_to_lba(u8 mm, u8 ss, u8 ff) {
    return ((s32)mm * 60 + (s32)ss) * 75 + (s32)ff - PC_CD_PREGAP;
}

int pc_cd_lba_to_msf(s32 lba, u8 *mm, u8 *ss, u8 *ff) {
    s32 n = lba + PC_CD_PREGAP;

    if (n < 0 || n >= 100 * 60 * 75) {
        return -1;
    }
    *mm = (u8)(n / (60 * 75));
    *ss = (u8)(n / 75 % 60);
    *ff = (u8)(n % 75);
    return 0;
}
