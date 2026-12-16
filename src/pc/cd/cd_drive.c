/* The CD drive model (docs/pc-port.md, "CD layer"). The drive's behaviour is psx-spx's ("CDROM Controller": the
 * status byte, the command and response tables, the interrupts INT1..INT5, Setmode, Setfilter, "CDROM Sector
 * Encoding"); what psx-spx does not give is a cd_model.h number or an [A] note here. No other implementation was
 * read.
 *
 * Model: one command in flight at a time, and the read stream beside it. Each is a due time on one tick clock that only
 * pc_cd_advance() moves. A command has a first response (INT3) and, for some, a second (INT2); the last response of
 * a command completes it and runs CdSyncCallback. A running read delivers a sector every 60 or 120 ticks: a data
 * sector sets the data buffer and runs CdReadyCallback (INT1); an XA audio sector goes to the XA sink instead.
 * Timing, the library's blocking and its callback arguments are what the original library did in PCSX-Redux ([R],
 * cd_model.h; docs/pc-port.md, "Measured record"), except where psx-spx is definite and Redux contradicts it (the seek
 * state, GetlocP's index, the read rules: each says so at its place). The model is re-entrant: a callback may call the
 * library, and what falls due while that call waits (a nested callback included) is delivered inside it, as it was in
 * Redux (Q12). */
#include "cd_drive.h"
#include "cd_model.h"
#include "runtime.h"
#include "pc_log.h"

#include <stdint.h>
#include <string.h>

typedef struct {
    PcCdImage *image;
    uint64_t now;
    unsigned depth;                /* callbacks running, one inside another */
    unsigned poll_streak;          /* busy polls since something last succeeded */

    int inited;                    /* CdInit has run: the motor is on */
    u8 mode;                       /* Setmode */
    u8 filter_file, filter_channel;/* Setfilter */
    s32 loc_lba;                   /* Setloc */
    int loc_pending;               /* Setloc given and not yet used by a seek or read */
    s32 head_lba;                  /* the sector last read or sought to (GetlocP) */
    int head_valid;                /* ... and there is one (none since Init until a read or a seek) */
    s32 next_lba;                  /* the next sector a read delivers */
    int read_active;               /* a ReadN/ReadS is running */
    int read_seeking;              /* ... and still in its implicit seek (a Setloc was pending): until the first sector */
    int seeking;                   /* SeekP's first response is out and its second is not */
    int read_stall;                /* a reposition happened: the sector after the next one comes late */
    uint64_t read_due;             /* the next sector */

    int cmd_active;                /* a command whose last response has not been delivered */
    u8 cmd;
    int cmd_phase;                 /* 1: the first response is next, 2: the second */
    uint64_t cmd_due;
    u8 cmd_param[3];
    int cmd_has_pos;               /* SeekP, ReadN or ReadS was given a position (the game passes one: the Setloc is implied; Q14) */
    u8 *cmd_result;                /* where the first response of the command in flight goes (the caller's `result`; cleared once written) */
    int cmd_acked;                 /* the first response has been delivered */

    s32 last_intr;                 /* what CdSync reports: 2 for a completed command, 5 for an error */
    u8 last_resp[8];
    u32 last_len;

    CdlCB sync_cb, ready_cb;

    u8 raw[PC_CD_SECTOR_SIZE];     /* scratch: the sector being read from the image (never what CdGetSector sees) */
    u8 sector[PC_CD_SECTOR_SIZE];  /* the CPU data buffer: the last sector delivered with INT1; a window into it is read */
    int buf_valid;
    u32 buf_off, buf_len, buf_pos;

    CdlATV mix;
    PcCdXaSink sink;
    void *sink_user;
    PcCdStats stats;
} Drive;

static Drive g;

/* The time hook (pc_cd_set_time_hook): where the drive's own waits and polls move time. Not part of Drive: a new image or a
 * power-on does not remove it. */
static PcCdTimeHook time_hook;
static int seek_bit_hidden;   /* pc_cd_set_seek_bit(0): no Seek bit (m7-cdlag3); not part of Drive, like the hook */

/* ---- the host's side ---- */

static void drive_power_on_state(void);

void pc_cd_attach_image(PcCdImage *image) {
    if (g.image != NULL && g.image != image) {
        pc_cd_image_close(g.image);
    }
    g.image = image;
    g.inited = 0;
    drive_power_on_state();
    PC_LOG_INFO("cd", "image attached: %s sectors=%u tracks=%u",
                image != NULL ? "open" : "none", image != NULL ? pc_cd_image_sector_count(image) : 0u,
                image != NULL ? pc_cd_image_track_count(image) : 0u);
}

int pc_cd_open_image(const char *cue_path, char *err, size_t err_size) {
    PcCdImage *image;

    PC_LOG_INFO("cd", "pc_cd_open_image: %s", cue_path != NULL ? cue_path : "(null)");
    image = pc_cd_image_open(cue_path, err, err_size);
    if (image == NULL) {
        PC_LOG_ERROR("cd", "pc_cd_open_image failed: %s", err != NULL ? err : "");
        return -1;
    }
    pc_cd_attach_image(image);
    return 0;
}

PcCdImage *pc_cd_image(void) {
    return g.image;
}

uint64_t pc_cd_now(void) {
    return g.now;
}

int pc_cd_set_seek_bit(int shown) {
    int old = !seek_bit_hidden;

    seek_bit_hidden = !shown;
    return old;
}

PcCdTimeHook pc_cd_set_time_hook(PcCdTimeHook hook) {
    PcCdTimeHook old = time_hook;

    time_hook = hook;
    return old;
}

/* The time the drive's own calls spend (a wait, a busy poll, the library's Getstat and Demute): the hook when one is installed
 * (the virtual clock, which moves the model itself and also counts vblanks), else the model alone. */
static void step_ticks(uint32_t ticks) {
    if (time_hook != NULL) {
        time_hook(ticks);
    } else {
        pc_cd_advance(ticks);
    }
}

PcCdXaSink pc_cd_set_xa_sink(PcCdXaSink sink, void *user) {
    PcCdXaSink old = g.sink;

    g.sink = sink;
    g.sink_user = user;
    return old;
}

void pc_cd_get_xa_sink(PcCdXaSink *sink, void **user) {
    *sink = g.sink;
    *user = g.sink_user;
}

void pc_cd_get_stats(PcCdStats *out) {
    *out = g.stats;
}

void pc_cd_get_mix(CdlATV *out) {
    *out = g.mix;
}

void pc_cd_drive_set_mix(const CdlATV *volumes) {
    if (volumes == NULL) {
        ps1_fatal("CdMix: NULL volume block");
    }
    g.mix = *volumes;
}

/* ---- responses ---- */

/* psx-spx, "CDROM Controller", status code: bit1 motor on, bit5 read, bit6 seek; "only ONE of these bits can be set at a
 * time (ie. Read/Play won't get set until after Seek completion)". So the seek bit is set from the first response of SeekP
 * until its second, and during the implicit seek at the start of a ReadN/ReadS (until its first sector); the read bit from the
 * end of that seek. [R] Redux never shows the seek bit (not in SeekP's responses, not in a read's, and the library holds a
 * Getstat back until a SeekP is over, so the window cannot be looked at); psx-spx is definite, so the model keeps the state
 * and the bit, and the difference is a recorded deviation (Q3, Q5). */
static u8 stat_byte(void) {
    u8 s = 0;

    if (g.inited) {
        s |= PC_CD_STAT_MOTOR;
    }
    if (seek_bit_hidden) {        /* pc_cd_set_seek_bit(0): Redux's status, no Seek bit and Read from a read's first response */
        if (g.read_active) {
            s |= PC_CD_STAT_READ;
        }
        return s;
    }
    if (g.read_active && !g.read_seeking) {
        s |= PC_CD_STAT_READ;
    }
    if (g.seeking || (g.read_active && g.read_seeking)) {
        s |= PC_CD_STAT_SEEK;
    }
    return s;
}

static void run_callback(CdlCB cb, u8 intr, u8 *resp) {
    PC_LOG_DEBUG("cd", "callback intr=%u cb=%s resp=%02X %02X", (unsigned)intr, cb != NULL ? "set" : "null",
                 resp != NULL ? resp[0] : 0, resp != NULL ? resp[1] : 0);
    if (cb != NULL) {
        if (g.depth >= PC_CD_NEST_LIMIT) {
            ps1_fatal("CD callbacks nested %u deep: a callback keeps starting what calls the next one", g.depth);
        }
        g.depth++;
        cb(intr, resp);
        g.depth--;
    }
}

/* A response of the command in flight. `last` completes the command: CdSync reports it and CdSyncCallback runs. [R] The
 * library passes the callback (and CdSync returns) CdlComplete, 2, for every command that ends well, also for those whose
 * last response is the INT3, with that response's bytes; an INT5 is passed as 5 (Q6). */
static void respond(u8 intr, const u8 *bytes, u32 len, int last) {
    u8 resp[8] = {0};
    CdlCB cb = g.sync_cb;

    memcpy(resp, bytes, len);
    if (g.cmd_result != NULL) {
        /* [R] Q13: only the command's first response goes through the `result` pointer given to CdControl (a marker left in the
         * buffer survived Pause's and SeekP's INT2, whose bytes reached the sync callback and CdSync only), so the buffer has to
         * outlive the call and no longer. */
        memcpy(g.cmd_result, resp, len);
        g.cmd_result = NULL;
    }
    if (!last) {
        return;
    }
    if (intr == PC_CD_INT_ACK) {
        intr = PC_CD_INT_COMPLETE;
    }
    g.cmd_active = 0;
    g.cmd_result = NULL;
    g.last_intr = intr;
    g.last_len = len;
    memcpy(g.last_resp, resp, sizeof(resp));
    run_callback(cb, intr, resp);
}

static void respond_stat(u8 intr, int last) {
    u8 s = stat_byte();

    respond(intr, &s, 1, last);
}

static void respond_error(u8 code) {
    u8 e[2];

    e[0] = (u8)(stat_byte() | PC_CD_STAT_ERROR);
    e[1] = code;
    respond(PC_CD_INT_ERROR, e, 2, 1);
}

static uint64_t sector_ticks(void) {
    return (g.mode & PC_CD_MODE_DOUBLE_SPEED) ? PC_CD_SECTOR_TICKS_2X : PC_CD_SECTOR_TICKS_1X;
}

/* psx-spx: Setloc's parameters are BCD minutes, seconds, sector. Invalid values give INT5 (error 10h, [A]). */
static int setloc_valid(const u8 *p) {
    return pc_cd_bcd_valid(p[0]) && pc_cd_bcd_valid(p[1]) && pc_cd_bcd_valid(p[2]) && pc_cd_from_bcd(p[1]) <= 59 &&
           pc_cd_from_bcd(p[2]) <= 74;
}

/* GetlocP (psx-spx): track, index, relative MM SS FF, absolute MM SS FF, all BCD. [R] Redux answers all zeros until a read
 * or a seek has given the head a position (a Setloc alone does not), then track 01 and the relative time of the one data
 * track, which starts at LBA 0, and the absolute time, 2 s later (Q8). The index is the subchannel Q index of the disc
 * position (psx-spx, "Subchannel Q": index 01 inside the track's data), so 01 whenever there is a position; [R] Redux says 00
 * when no read is running, which is a recorded deviation. The position is the sector last read or sought to. */
static void getlocp_response(u8 *out) {
    u8 mm, ss, ff;
    s32 lba = g.head_lba;

    memset(out, 0, 8);
    if (!g.head_valid) {
        return;
    }
    out[0] = pc_cd_to_bcd(1);
    out[1] = pc_cd_to_bcd(1);
    if (lba >= 0 && pc_cd_lba_to_msf(lba - PC_CD_PREGAP, &mm, &ss, &ff) == 0) {
        out[2] = pc_cd_to_bcd(mm);
        out[3] = pc_cd_to_bcd(ss);
        out[4] = pc_cd_to_bcd(ff);
    }
    if (pc_cd_lba_to_msf(lba, &mm, &ss, &ff) == 0) {
        out[5] = pc_cd_to_bcd(mm);
        out[6] = pc_cd_to_bcd(ss);
        out[7] = pc_cd_to_bcd(ff);
    }
}

/* The first or second response of the command in flight falls due. */
static void deliver_command(void) {
    u8 cmd = g.cmd;

    PC_LOG_DEBUG("cd", "deliver command 0x%02X phase=%d now=%llu", cmd, g.cmd_phase, (unsigned long long)g.now);
    if (g.cmd_phase == 1) {
        g.cmd_acked = 1;
    }
    if (g.cmd_phase == 2) {
        /* the second response (INT2) of Pause, SeekP and Init */
        if (cmd == PC_CD_CMD_SEEKP) {
            g.seeking = 0;
        }
        respond_stat(PC_CD_INT_COMPLETE, 1);
        return;
    }
    switch (cmd) {
    case PC_CD_CMD_GETSTAT:
    case PC_CD_CMD_SETFILTER:
    case PC_CD_CMD_SETMODE:
    case PC_CD_CMD_SETLOC:
    case PC_CD_CMD_READN:
    case PC_CD_CMD_READS:
    case PC_CD_CMD_GETLOCP:
        if (cmd == PC_CD_CMD_SETFILTER) {
            g.filter_file = g.cmd_param[0];
            g.filter_channel = g.cmd_param[1];
        } else if (cmd == PC_CD_CMD_SETMODE) {
            g.mode = g.cmd_param[0];
        } else if (cmd == PC_CD_CMD_SETLOC) {
            if (!setloc_valid(g.cmd_param)) {
                respond_error(PC_CD_ERR_INVALID_ARG);
                return;
            }
            g.loc_lba = pc_cd_msf_to_lba((u8)pc_cd_from_bcd(g.cmd_param[0]), (u8)pc_cd_from_bcd(g.cmd_param[1]),
                                         (u8)pc_cd_from_bcd(g.cmd_param[2]));
            g.loc_pending = 1;
        } else if (cmd == PC_CD_CMD_READN || cmd == PC_CD_CMD_READS) {
            /* A position given to ReadN/ReadS stands for a Setloc first, as SeekP's does. [R] measured in Redux (`redux_libcd.py` case
             * `readpos`, `docs/pc-port.md` Q14): CdControl(ReadN|ReadS, pos) and CdControlB write Setloc (the three bytes) then the
             * read command, give two first responses (INT3 stat 02, 1.4 ticks later INT3 stat 22: the same pair as SeekP's, which the model rounds to 2 ticks) and the first
             * sector delivered is the one asked for, at every position tried, with a read already running too; the ring loader's
             * ReadN (Cd_ring_read_start) relies on it. Redux accepts an invalid position (Q7: plain INT3, the read goes on from where it
             * was); the model keeps psx-spx's INT5 for it, as for Setloc [P] (Q7), and no read starts. Play and SeekL are not
             * supported (`param_count()` rejects them). */
            if (g.cmd_has_pos) {
                if (!setloc_valid(g.cmd_param)) {
                    respond_error(PC_CD_ERR_INVALID_ARG);
                    return;
                }
                g.loc_lba = pc_cd_msf_to_lba((u8)pc_cd_from_bcd(g.cmd_param[0]), (u8)pc_cd_from_bcd(g.cmd_param[1]),
                                             (u8)pc_cd_from_bcd(g.cmd_param[2]));
                g.loc_pending = 1;
            }
            /* psx-spx, "Setloc, Read, Pause": with an unprocessed Setloc the drive seeks there first (and the Setloc is
             * processed), and the status shows Seek, not Read, until the seek is over; without one, a read in progress just
             * continues (its deadline stays), and a paused one resumes at the most recently received sector, which is
             * returned once more. [R] Redux contradicts those three (no Seek state; a read in progress restarts; a resumed
             * one goes on with the next sector, Q5); psx-spx is definite, so they stay. [R] timing: the first sector comes
             * PC_CD_READ_FIRST_PERIODS sector periods after the first response, with or without a Setloc, and that is what
             * the implicit seek lasts here (the Seek bit shows until the first sector); a Setloc also starts the
             * reposition stall (the second sector is PC_CD_REPOSITION_PERIODS periods after the first). */
            if (g.loc_pending) {
                g.next_lba = g.head_lba = g.loc_lba;
                g.head_valid = 1;
                g.loc_pending = 0;
                g.read_active = 1;
                g.read_seeking = 1;
                g.read_stall = 1;
                g.read_due = g.now + PC_CD_READ_FIRST_PERIODS * sector_ticks();
            } else if (!g.read_active) {
                g.next_lba = g.head_lba;
                g.read_active = 1;
                g.read_seeking = 0;
                g.read_due = g.now + PC_CD_READ_FIRST_PERIODS * sector_ticks();
            }
        } else if (cmd == PC_CD_CMD_GETLOCP) {
            u8 r[8];

            getlocp_response(r);
            respond(PC_CD_INT_ACK, r, 8, 1);
            return;
        }
        respond_stat(PC_CD_INT_ACK, 1);
        return;
    case PC_CD_CMD_PAUSE: {
        u8 s = stat_byte();    /* psx-spx, Pause: the first response still shows the read in progress */

        /* [A] a Pause during the implicit seek of a read cancels the read (psx-spx: it may fail with INT5 80h "during certain
         * phases of a seek operation"; which phases is not given; Redux has no seek phase to try it in, Q5). Whatever the
         * read's age, no further sector comes; the head stays where it is (at the target, once a seek has started). */
        g.read_active = g.read_seeking = 0;
        g.cmd_due = g.now + PC_CD_PAUSE_SECOND_TICKS;
        g.cmd_phase = 2;
        respond(PC_CD_INT_ACK, &s, 1, 0);
        return;
    }
    case PC_CD_CMD_SEEKP: {
        s32 target;
        int near_;
        u8 st;

        /* psx-spx, SeekP (16h): INT3(stat), INT2(stat); seeks to Setloc's position by the subchannel Q position, "will stop
         * any current or pending ReadN or ReadS", the head stays there. [A] the game passes SeekP the position to seek to
         * (Cd_state_seek); psx-spx's SeekP has no parameters, so a given position stands for a Setloc first (an invalid
         * one is INT5 as Setloc's is). [R] the library sends the Setloc and the SeekP as two commands, the SeekP's first
         * response one more PC_CD_ACK_TICKS later (Q3, in issue()). The model has no subchannel, so SeekP and SeekL (15h,
         * not modelled: nobody sends it) would not differ. */
        if (g.cmd_has_pos) {
            if (!setloc_valid(g.cmd_param)) {
                respond_error(PC_CD_ERR_INVALID_ARG);
                return;
            }
            g.loc_lba = pc_cd_msf_to_lba((u8)pc_cd_from_bcd(g.cmd_param[0]), (u8)pc_cd_from_bcd(g.cmd_param[1]),
                                         (u8)pc_cd_from_bcd(g.cmd_param[2]));
            g.loc_pending = 1;
        }
        g.read_active = g.read_seeking = 0;
        target = g.loc_pending ? g.loc_lba : g.head_lba;
        near_ = (target > g.head_lba ? target - g.head_lba : g.head_lba - target) <= PC_CD_SEEK_NEAR_SECTORS;
        if (g.loc_pending) {
            g.next_lba = g.head_lba = g.loc_lba;
            g.head_valid = 1;
            g.loc_pending = 0;
        }
        g.read_stall = 1;
        g.seeking = 1;    /* psx-spx: Seek from the first response to the second ([R] Redux never shows it) */
        g.cmd_due = g.now + (near_ ? PC_CD_SEEK_NEAR_TICKS : PC_CD_SEEK_SECOND_TICKS);
        g.cmd_phase = 2;
        st = stat_byte();
        respond(PC_CD_INT_ACK, &st, 1, 0);
        return;
    }
    case PC_CD_CMD_INIT:
        g.cmd_due = g.now + PC_CD_INIT_SECOND_TICKS;
        g.cmd_phase = 2;
        {
            u8 s = stat_byte();

            respond(PC_CD_INT_ACK, &s, 1, 0);
        }
        return;
    default:
        ps1_fatal("CD drive: command 0x%02X reached delivery without being modelled", cmd);
    }
}

/* psx-spx, "Data/ADPCM Sector Filtering/Delivery": an audio+real-time sector is a Mode 2 sector (header mode byte 2) whose
 * submode has the audio (bit 2) and real-time (bit 6) bits, both; nothing about Form 2 (bit 5) is required. */
static int is_xa_audio(const u8 *raw) {
    return raw[PC_CD_OFF_HEADER + 3] == 2 && (raw[PC_CD_OFF_SUBHEADER + 2] & 0x44) == 0x44;
}

/* The next sector of the read falls due. */
static void deliver_sector(void) {
    char err[PC_CD_ERR_SIZE];
    s32 lba = g.next_lba;
    u8 resp[8] = {0};

    if (g.image == NULL || pc_cd_image_read(g.image, lba, g.raw, err, sizeof(err)) != 0) {
        PC_LOG_ERROR("cd", "sector read fatal: lba=%d: %s", (int)lba, g.image == NULL ? "no image" : err);
        ps1_fatal("CD read: %s", g.image == NULL ? "no image" : err);
    }
    if (g.stats.sectors_read < 8u) {
        PC_LOG_INFO("cd", "sector delivered: n=%u lba=%d mode=0x%02X", g.stats.sectors_read + 1u, (int)lba, g.mode);
    } else {
        PC_LOG_DEBUG("cd", "sector delivered: n=%u lba=%d mode=0x%02X", g.stats.sectors_read + 1u, (int)lba, g.mode);
    }
    g.head_lba = lba;
    g.head_valid = 1;      /* a read with no Setloc and no seek before it (a drive nothing has positioned) gives the head a position too */
    g.next_lba = lba + 1;
    g.read_seeking = 0;    /* the implicit seek is over: this is the first sector */
    g.read_due += sector_ticks() * (g.read_stall ? PC_CD_REPOSITION_PERIODS : 1u);
    g.read_stall = 0;
    g.stats.sectors_read++;
    /* psx-spx, "Data/ADPCM Sector Filtering/Delivery", in its order: the ADPCM decoder takes an audio+real-time sector when
     * Setmode bit 6 is set and, with the filter (bit 3) on, file and channel match Setfilter's. Otherwise the data path
     * rejects it whenever the filter is on, whatever its file and channel. With the filter off and bit 6 clear it is an
     * ordinary data sector (below). [R] Redux raises INT1 for an audio+real-time sector when bit 6 is clear, filter on
     * or off (Q9); psx-spx's rule above is definite, so it stays. [R] neither a sector the decoder takes nor one that is dropped raises INT1. Such a
     * sector never reaches the CPU data buffer: g.sector, buf_pos and buf_len stay as the last INT1 left them (psx-spx
     * keeps ADPCM delivery apart from the data FIFO), so a CdGetSector still to come reads the sector it was announced for. */
    if (is_xa_audio(g.raw) && ((g.mode & PC_CD_MODE_XA_ADPCM) || (g.mode & PC_CD_MODE_XA_FILTER))) {
        const u8 *sub = g.raw + PC_CD_OFF_SUBHEADER;
        int adpcm = (g.mode & PC_CD_MODE_XA_ADPCM) != 0;
        int filter = (g.mode & PC_CD_MODE_XA_FILTER) != 0;

        if (filter && (!adpcm || sub[0] != g.filter_file || sub[1] != g.filter_channel)) {
            g.stats.xa_filtered_out++;
        } else {
            PcCdXaSector s;

            s.lba = lba;
            s.file = sub[0];
            s.channel = sub[1];
            s.submode = sub[2];
            s.coding = sub[3];
            s.raw = g.raw;
            g.stats.xa_to_sink++;
            if (g.sink != NULL) {
                g.sink(&s, g.sink_user);
            } else {
                g.stats.xa_default_drops++;
            }
        }
        return;
    }
    /* psx-spx, "Data/ADPCM Sector Filtering/Delivery": the data path's first attempt sends INT1 + data whatever the file
     * and channel (its second attempt, which does check them, is not modelled: one INT1 per sector). Setmode bit 5: 0x924
     * bytes from the header, or 0x800 bytes of user data from +24. Only here is the raw sector copied into the CPU data
     * buffer, and its read cursor reset. */
    memcpy(g.sector, g.raw, sizeof(g.sector));
    if (g.mode & PC_CD_MODE_WHOLE_SECTOR) {
        g.buf_off = PC_CD_OFF_HEADER;
        g.buf_len = 0x924;
    } else {
        g.buf_off = PC_CD_OFF_DATA;
        g.buf_len = 0x800;
    }
    g.buf_pos = 0;
    g.buf_valid = 1;
    g.stats.data_sectors++;
    resp[0] = stat_byte();
    run_callback(g.ready_cb, PC_CD_INT_DATA_READY, resp);
}

void pc_cd_advance(uint32_t ticks) {
    uint64_t target = g.now + ticks;

    for (;;) {
        int cmd_due = g.cmd_active && g.cmd_due <= target;
        int read_due = g.read_active && g.read_due <= target;
        int take_cmd;
        uint64_t due;

        if (!cmd_due && !read_due) {
            break;
        }
        take_cmd = cmd_due && (!read_due || g.cmd_due <= g.read_due);
        due = take_cmd ? g.cmd_due : g.read_due;
        if (due > g.now) {
            g.now = due;
        }
        if (take_cmd) {
            deliver_command();
        } else {
            deliver_sector();
        }
    }
    if (target > g.now) {
        g.now = target;
    }
}

/* ---- waiting and polling ---- */

/* How many ticks until the next thing falls due (0 if it already has); -1 if nothing is pending. */
static int64_t ticks_to_next_event(void) {
    int64_t best = -1;

    if (g.cmd_active) {
        best = g.cmd_due > g.now ? (int64_t)(g.cmd_due - g.now) : 0;
    }
    if (g.read_active) {
        int64_t d = g.read_due > g.now ? (int64_t)(g.read_due - g.now) : 0;

        if (best < 0 || d < best) {
            best = d;
        }
    }
    return best;
}

/* Moves the model until `*flag` is non-zero. Loud failure when it cannot be, or does not happen in
 * PC_CD_WAIT_LIMIT_TICKS. Also inside a callback ([R] Q12). */
static void wait_until(const int *flag, int expect, const char *what) {
    uint64_t start = g.now;

    while ((*flag != 0) != expect) {
        int64_t step = ticks_to_next_event();

        if (step < 0) {
            PC_LOG_ERROR("cd", "%s: nothing is pending that could complete it", what);
            ps1_fatal("%s: nothing is pending that could complete it", what);
        }
        if (g.now - start + (uint64_t)step > PC_CD_WAIT_LIMIT_TICKS) {
            PC_LOG_ERROR("cd", "%s: not complete after %u ticks of model time", what, (unsigned)PC_CD_WAIT_LIMIT_TICKS);
            ps1_fatal("%s: not complete after %u ticks of model time", what, (unsigned)PC_CD_WAIT_LIMIT_TICKS);
        }
        step_ticks((uint32_t)step);
    }
}

/* a busy poll: stands for the time a spin loop takes (cd_model.h) */
static void busy_poll(const char *what) {
    if (++g.poll_streak > PC_CD_POLL_LIMIT) {
        ps1_fatal("%s: the drive stayed busy for %u polls in a row (model time %llu ticks)", what, PC_CD_POLL_LIMIT,
                  (unsigned long long)g.now);
    }
    step_ticks(PC_CD_POLL_TICKS);
}

/* ---- the Psy-Q layer's side ---- */

static void require_inited(const char *what) {
    if (!g.inited) {
        ps1_fatal("%s: the drive is not initialised (CdInit first)", what);
    }
}

/* A drive nothing has happened to: what a freshly attached image has, before the first CdInit. */
static void drive_power_on_state(void) {
    g.depth = 0;
    g.poll_streak = 0;
    g.mode = PC_CD_MODE_AFTER_INIT;
    g.filter_file = g.filter_channel = 0;
    g.loc_lba = g.head_lba = g.next_lba = 0;
    g.head_valid = 0;
    g.loc_pending = 0;
    g.read_active = g.read_seeking = g.seeking = g.read_stall = 0;
    g.cmd_active = 0;
    g.cmd_result = NULL;
    g.buf_valid = 0;
    g.sync_cb = g.ready_cb = NULL;
    g.last_intr = PC_CD_INT_COMPLETE;
    g.last_len = 1;
    memset(g.last_resp, 0, sizeof(g.last_resp));
}

/* What Init (and so CdInit and both CdReset) does to a drive that already has a state. psx-spx, "Init - Command 0Ah": "Sets
 * mode=20h, activates drive motor, Standby, abort all commands": the mode, a read in progress and the command in flight.
 * [R] the head's position and a Setloc still waiting survive it (Q4: GetlocP after CdReset(0), CdReset(1) and CdInit still
 * answers the sector sought to before, and a ReadS with no Setloc of its own reads from the pending one); the library drops
 * its callbacks (the model's NULL). [A] the Setfilter values are left alone (psx-spx names only the mode). */
static void drive_init_state(void) {
    g.depth = 0;
    g.poll_streak = 0;
    g.mode = PC_CD_MODE_AFTER_INIT;
    g.read_active = g.read_seeking = g.seeking = g.read_stall = 0;
    g.cmd_active = 0;
    g.cmd_result = NULL;
    g.buf_valid = 0;
    g.sync_cb = g.ready_cb = NULL;
    g.last_intr = PC_CD_INT_COMPLETE;
    g.last_len = 1;
    memset(g.last_resp, 0, sizeof(g.last_resp));
}

static void issue(u8 cmd, const u8 *param, u32 nparam, u8 *result) {
    PC_LOG_DEBUG("cd", "issue command 0x%02X nparam=%u now=%llu", cmd, nparam, (unsigned long long)g.now);
    memset(g.cmd_param, 0, sizeof(g.cmd_param));
    if (nparam != 0) {
        memcpy(g.cmd_param, param, nparam);
    }
    g.cmd_has_pos = 0;
    g.cmd_active = 1;
    g.cmd = cmd;
    g.cmd_phase = 1;
    g.cmd_due = g.now + PC_CD_ACK_TICKS;
    g.cmd_result = result;
    g.cmd_acked = 0;
    g.poll_streak = 0;
}

/* The library's CdInit and CdReset: Getstat, Init, Demute (psx-spx, "CDROM Controller Command Summary", Init: INT3(stat),
 * INT2(stat); "Sets mode=20h, activates drive motor, Standby, abort all commands", so the mode is PC_CD_MODE_AFTER_INIT).
 * [R] Q4: that sequence, INT3 / INT3 / INT2 / INT3, returns when the Demute's response is in, with no callback set. */
static void run_init_sequence(const char *what) {
    drive_init_state();
    g.inited = 1;
    step_ticks(PC_CD_ACK_TICKS);    /* Getstat */
    issue(PC_CD_CMD_INIT, NULL, 0, NULL);
    wait_until(&g.cmd_active, 0, what);
    step_ticks(PC_CD_ACK_TICKS);    /* Demute: the model has no mute */
}

/* [R] Q4/Q10: CdInit, and CdReset(1), store the volumes 0x80 0 0x80 0 (a normal stereo mix: CD-DA left to left and right to
 * right at full level, the cross volumes off) and apply them, CdReset(0) does the same without the volume stores. A
 * library after CdInit has its own default callbacks; the model has none (NULL) and CdSyncCallback and CdReadyCallback
 * return the previous value, NULL, the first time. */
void pc_cd_drive_init(void) {
    if (g.image == NULL) {
        PC_LOG_ERROR("cd", "CdInit: no disc image is open");
        ps1_fatal("CdInit: no disc image is open (the host calls pc_cd_open_image first)");
    }
    PC_LOG_INFO("cd", "CdInit: start sectors=%u", pc_cd_image_sector_count(g.image));
    g.stats = (PcCdStats){0};
    run_init_sequence("CdInit");
    PC_LOG_INFO("cd", "CdInit: complete now=%llu", (unsigned long long)g.now);
    g.mix.val0 = 0x80;
    g.mix.val1 = 0;
    g.mix.val2 = 0x80;
    g.mix.val3 = 0;
}

void pc_cd_drive_reset(s32 mode) {
    PC_LOG_INFO("cd", "CdReset: mode=%d", (int)mode);
    if (mode != 0) {
        pc_cd_drive_init();
        return;
    }
    /* [R] CdReset(0) runs the same Getstat / Init / Demute and so resets the drive's mode and the library's callbacks
     * (CdSyncCallback and CdReadyCallback then return 0), but not the head's position or a pending Setloc, and leaves the
     * volumes (Q4, Q10). */
    if (g.image == NULL) {
        ps1_fatal("CdReset: no disc image is open (the host calls pc_cd_open_image first)");
    }
    run_init_sequence("CdReset");
}

static u32 param_count(u8 cmd) {
    switch (cmd) {
    case PC_CD_CMD_SETLOC:
        return 3;
    case PC_CD_CMD_SETFILTER:
        return 2;
    case PC_CD_CMD_SETMODE:
        return 1;
    case PC_CD_CMD_GETSTAT:
    case PC_CD_CMD_READN:
    case PC_CD_CMD_READS:
    case PC_CD_CMD_PAUSE:
    case PC_CD_CMD_GETLOCP:
    case PC_CD_CMD_SEEKP:
        return 0;
    default:
        ps1_fatal("CdControl: command 0x%02X is not modelled (the game uses 01 02 06 09 0D 0E 11 16 1B)", cmd);
    }
}

/* [R] Q6: the library's CdControl and CdControlB block. A command issued while another is in flight waits first for that
 * one's last response and its callback; CdControl then returns 1 after the command's first response (a callback of a
 * command that ends there ran inside the call), CdControlB after its last. A response due at the same tick as the one
 * waited for (a near SeekP's INT2) arrives inside the call too. It never returns 0. [R] Q12: the same inside a callback (the
 * game's ready callbacks issue Pause that way): the first response comes while the callback is still running, a sync callback
 * it completes runs inside the call, and CdControl's later responses come after the callback returns. */
int pc_cd_drive_command(u8 cmd, const u8 *param, u8 *result, int blocking) {
    const char *what = blocking ? "CdControlB" : "CdControl";
    u32 n = param_count(cmd);
    int has_pos = (cmd == PC_CD_CMD_SEEKP || cmd == PC_CD_CMD_READN || cmd == PC_CD_CMD_READS) && param != NULL;

    PC_LOG_INFO("cd", "%s command=0x%02X blocking=%d has_pos=%d now=%llu", what, cmd, blocking, has_pos,
                (unsigned long long)g.now);
    require_inited(what);
    if (n != 0 && param == NULL) {
        ps1_fatal("%s: command 0x%02X takes %u parameter byte(s), the parameter pointer is NULL", what, cmd, n);
    }
    if (cmd == PC_CD_CMD_SETMODE) {
        u8 unsupported = param[0] & (PC_CD_MODE_CDDA | PC_CD_MODE_AUTOPAUSE | PC_CD_MODE_REPORT | PC_CD_MODE_IGNORE);

        if (unsupported != 0) {
            ps1_fatal("%s: Setmode 0x%02X: bits 0x%02X (CDDA, AutoPause, Report, Ignore) are not modelled", what, param[0],
                      unsupported);
        }
    }
    if (g.cmd_active) {
        wait_until(&g.cmd_active, 0, what);
    }
    issue(cmd, param, has_pos ? 3 : n, result);
    g.cmd_has_pos = has_pos;
    if (has_pos) {
        g.cmd_due += PC_CD_ACK_TICKS;    /* the library's Setloc comes first, its response, then SeekP's */
    }
    if (blocking) {
        wait_until(&g.cmd_active, 0, what);
    } else {
        wait_until(&g.cmd_acked, 1, what);
        step_ticks(0);
    }
    PC_LOG_INFO("cd", "%s command=0x%02X complete now=%llu", what, cmd, (unsigned long long)g.now);
    return 1;
}

s32 pc_cd_drive_sync(s32 mode, u8 *result) {
    require_inited("CdSync");
    if (mode == 0) {
        wait_until(&g.cmd_active, 0, "CdSync(0)");
    } else if (mode == 1) {
        if (g.cmd_active) {
            busy_poll("CdSync(1)");
            if (g.cmd_active) {
                return PC_CD_INT_NONE;
            }
        }
    } else {
        ps1_fatal("CdSync: mode %d (the game uses 1; 0 waits, 1 polls)", (int)mode);
    }
    g.poll_streak = 0;
    if (result != NULL) {
        memcpy(result, g.last_resp, g.last_len);
    }
    return g.last_intr;
}

CdlCB pc_cd_drive_set_sync_cb(CdlCB func) {
    CdlCB old = g.sync_cb;

    g.sync_cb = func;
    return old;
}

CdlCB pc_cd_drive_set_ready_cb(CdlCB func) {
    CdlCB old = g.ready_cb;

    g.ready_cb = func;
    return old;
}

/* The data buffer is read through one pointer that moves on (psx-spx: the data FIFO): CdGetSector takes the next
 * `words` 32-bit words of the sector the last INT1 announced, from the header on when Setmode bit 5 is set. */
void pc_cd_drive_get_sector(void *dst, s32 words) {
    uint64_t bytes;

    if (words < 0 || words > 0x10000) {
        ps1_fatal("CdGetSector: %d words", (int)words);
    }
    if (!g.buf_valid) {
        ps1_fatal("CdGetSector: no sector in the data buffer (no INT1 has delivered one)");
    }
    bytes = (uint64_t)words * 4;
    if (g.buf_pos + bytes > g.buf_len) {
        ps1_fatal("CdGetSector: %d words at offset %u run past the %u-byte data buffer", (int)words, (unsigned)g.buf_pos,
                  (unsigned)g.buf_len);
    }
    memcpy(dst, g.sector + g.buf_off + g.buf_pos, (size_t)bytes);
    g.buf_pos += (u32)bytes;
}
