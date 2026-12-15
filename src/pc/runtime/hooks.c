/* The PC_HOOK dispatch (include/pc_hooks.h): a hook calls its handler when one is installed and returns. */
#include "hooks.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "clock.h"
#include "app_lifecycle.h"
#include "cpu_time.h"
#include "pc_hooks.h"
#include "memmap.h"
#include "ps1ptr.h"
#include "runtime.h"
#include "support.h"
#include "psyq/libgte.h"
#include "gte_state.h"
#include "flicker.h"
#include "tiledraw.h"

#include <math.h>

static PcHookFn checkpoint_fn;
static PcHookFn pads_update_fn;
static PcPassObserver pass_observer;
static PcPassObserver input_observer;
static u32 cd_finishes;                 /* entries of Cd_request_finish */
static u32 tops_since_finish;           /* loop tops reached since the latest one */

PcHookFn pc_hooks_set_checkpoint(PcHookFn fn) {
    PcHookFn old = checkpoint_fn;

    checkpoint_fn = fn;
    return old;
}

PcHookFn pc_hooks_set_pads_update(PcHookFn fn) {
    PcHookFn old = pads_update_fn;

    pads_update_fn = fn;
    return old;
}

void pc_hook_pads_update(void) {
    if (pads_update_fn != NULL) {
        pads_update_fn();
    }
}

void pc_hook_checkpoint(void) {
    cd_finishes++;
    tops_since_finish = 0;
    if (checkpoint_fn != NULL) {
        checkpoint_fn();
    }
}

/* The wait loop's pass: while the wait is open, time to the next boundary, so the vblank (and with it the callback that ends the wait)
 * happens inside this call; a wait already satisfied spends nothing. pc_clock_ticks_to_vblank() is 0 when a boundary is due and not
 * handled yet, and a span of 0 ticks handles it (clock.h). */
void pc_hook_idle(int waiting) {
    if (waiting) {
        /* A backgrounded/interrupted app stops advancing virtual time until it is active again; the front end's wait
         * callback pumps events and sleeps so the foreground/active event can resume it (issue #26). */
        if (pc_lifecycle_paused()) {
            pc_lifecycle_wait_if_paused();
            if (pc_lifecycle_paused()) {
                return;
            }
        }
        pc_clock_advance(pc_clock_ticks_to_vblank());
    }
}

/* The CPU-time model's charges (cpu_time.h): nothing while the model is off (`--cd-timing off`, the function tests). */
void pc_hook_cpu_copy_byte(void) {
    pc_cpu_time_charge(PC_CPU_COPY_BYTE_DECICYCLES);
}

/* The ring loop of Cd_state_read_chunks works on the sectors one at a time and looks at the ring again after each, so a sector that the drive delivers
 * while the loop copies is taken in the same pass, as on the PS1 (m7-inphase4, Main Gate's pass 5088). */
void pc_hook_cpu_sector_copy(void) {
    pc_cpu_time_charge(PC_CPU_SECTOR_COPY_DECICYCLES);
}

void pc_hook_cpu_vab_body(void) {
    pc_cpu_time_charge(PC_CPU_VAB_BODY_DECICYCLES);
}

void pc_hook_cpu_clear_word(void) {
    pc_cpu_time_charge(PC_CPU_CLEAR_WORD_DECICYCLES);
}

void pc_hook_cpu_idx_record(void) {
    if (pc_cpu_setup_charge_enabled()) {
        pc_cpu_time_charge(PC_CPU_IDX_RECORD_DECICYCLES);
    }
}

void pc_hook_cpu_idx_hed_step(void) {
    if (pc_cpu_setup_charge_enabled()) {
        pc_cpu_time_charge(PC_CPU_IDX_HED_STEP_DECICYCLES);
    }
}

void pc_hook_cpu_light_item(void) {
    if (pc_cpu_setup_charge_enabled()) {
        pc_cpu_time_charge(PC_CPU_LIGHT_ITEM_DECICYCLES);
    }
}

void pc_hook_cpu_light_skip(void) {
    if (pc_cpu_setup_charge_enabled()) {
        pc_cpu_time_charge(PC_CPU_LIGHT_SKIP_DECICYCLES);
    }
}

void pc_hook_cpu_light_prim(void) {
    if (pc_cpu_setup_charge_enabled()) {
        pc_cpu_time_charge(PC_CPU_LIGHT_PRIM_DECICYCLES);
    }
}

void pc_hook_cpu_mask_halfword(int set) {
    if (pc_cpu_setup_charge_enabled()) {
        pc_cpu_time_charge(set ? PC_CPU_MASK_SET_DECICYCLES : PC_CPU_MASK_ZERO_DECICYCLES);
    }
}

/* After Thread_slots_run: the threads' pass, the quiet base plus a cost per RTPT run since the previous pass (m7-inphase2: on the three routes
 * measured every RTPT of a pass ran inside Thread_slots_run). A play pass long enough to cross the second vblank then makes the next loop top
 * skip its wait, as on the PS1 (docs/pc-port.md, "The CPU-time switch"). The count is read even while the model is off, so switching it
 * on never charges a backlog. */
void pc_hook_cpu_threads(void) {
    static u32 rtpt_seen;
    u32 rtpt = pc_gte_rtpt_count();

    pc_cpu_time_charge(PC_CPU_THREADS_PASS_DECICYCLES);
    pc_cpu_time_charge_n(rtpt - rtpt_seen, PC_CPU_RTPT_DECICYCLES);
    rtpt_seen = rtpt;
}

/* libpcrt.a is linked by programs without the game; the hook is called only from game code, which defines Sound_queue_command (src/main/game_80017618.c), so the reference is weak:
 * the programs that never call the hook link without it. Same signature as the definition (include/actorhelpers.h). */
extern void Sound_queue_command(u16 arg0, s32 arg1, s32 arg2) __attribute__((weak));

/* Sound_queue_command(cmd, 0, 0) for a call that passes the command alone. The consumer of command 0x41 (kind 1 in Sound_command_records, Sound_command_start_sep) reads the queued word +4 only for
 * being nonzero (nonzero: skip the shortcut that, for a slot already playing this command, sets the volume 0x7F and returns) and never the word +8; 0 and 0 are the plain
 * choice, the same as the callers of other commands that pass (cmd, 0, 0). The reason is this command's: other callers pass nonzero payloads for their commands. */
void pc_hook_sound_request(int cmd) {
    Sound_queue_command((s16)cmd, 0, 0);
}

void pc_hook_break_trap(int hi, int lo) {
    ps1_fatal("break %d, %d: the game's break trap (PS1_BREAK: Cpu_break_1_6, or a PS1_DIV divide check) was reached", hi, lo);
}

void pc_hook_support_init(void) {
    PS1_FN(Support_init_fn, SUPPORT_INIT_FN)();
}

int pc_hook_support_frame(void) {
    return PS1_FN(Support_frame_fn, SUPPORT_FRAME_FN)();
}

/* Stg_particle_emitter_spawn_warmed (func_8010E99C) of the stage-19 overlay, through the R4 lookup (the overlay is loaded: the callers are its own functions). The sixth argument, `flag`, is 0: the PS1 callee reads the
 * unwritten outgoing-argument word at the caller's sp+0x14, old stack content with no constant value; 0 is the native residue policy (PS1_RESIDUE sets such words to 0), and
 * means the object's byte +6 bit 0x20 is cleared. */
typedef u8 *Marker_make_fn(u16 *pos, u8 a, u8 b, s16 n, u32 w, u8 flag);

void *pc_hook_marker_make(void *pos, unsigned a, unsigned b, int n, unsigned w) {
    return PS1_FN(Marker_make_fn, ST19_MARKER_MAKE_FN)((u16 *)pos, (u8)a, (u8)b, (s16)n, (u32)w, 0);
}

/* func_80118708 of the stage-6 overlay, through the R4 lookup (the callers are the overlay's own). Its definition takes the stage record alone; the PS1 callers in St06_run_ray_hit_fx_sequence pass a
 * second argument (the player record) that it never reads, so the typed call here has one parameter and nothing is lost. */
typedef s32 St06_ray_hit_fn(struct StgRec *rec);

int pc_hook_st06_ray_hit(void *rec) {
    return PS1_FN(St06_ray_hit_fn, ST06_RAY_HIT_FN)((struct StgRec *)rec);
}

/* The chain-head word of Model_draw_entry_mode0 / mode1 / mode2 / mode3 while no head face has been drawn (include/pc_hooks.h): its start value 1 is no primitive's address. */
int pc_hook_model_chain_no_head(unsigned head) {
    return head == 1;
}

/* Stg_spawn_type_0B of the stage-18 overlay, through the R4 lookup. */
typedef void St18_pool_slot_make_fn(void);

void pc_hook_st18_pool_slot_make(void) {
    PS1_FN(St18_pool_slot_make_fn, ST18_POOL_SLOT_MAKE_FN)();
}

/* func_80051B68 of main (game_800485E4.c), weak like Sound_queue_command above: libpcrt.a is linked by programs without the game. Same signature as the definition. */
extern void func_80051B68(u8 *rec, s32 kind, s32 arg, u32 val) __attribute__((weak));

/* func_80051B68(rec, kind, arg, 0) for the class handler that passes three arguments. The PS1 caller (st03 St03_eighth_scale_actor_run) leaves a3 as the object's first handler (D_80117414[f08]) and
 * rand left it: not a constant (ScaleMatrix, called just before, touches only t0..t5 and v0), so no PS1 value can be reproduced. 0 is the native residue policy (PS1_RESIDUE sets such
 * words to 0): the hit record's value 0 leaves the target's word +0x188 as it was (Contact_test_object adds `val & 0xFF` and ORs `val & ~0xFF`), the collision still runs. */
void pc_hook_hit_queue(void *rec, int kind, int arg) {
    func_80051B68((u8 *)rec, (s32)kind, (s32)arg, 0);
}

/* libpcrt.a is linked by programs without the game; the hook is called only from game code, which defines func_8002F9C4 (src/main/game_8002E3D0.c), so the reference is weak. */
extern void func_8002F9C4(u8 *rec, u8 *key) __attribute__((weak));

void pc_hook_stage_entry_register(void *rec) {
    func_8002F9C4((u8 *)rec, NULL);
}

void pc_hook_matrix_trans_zero(void *m) {
    MATRIX *mat = (MATRIX *)m;

    mat->t[0] = 0;
    mat->t[1] = 0;
    mat->t[2] = 0;
}

static u32 frame_limit;
static PcHookFn frame_limit_fn;
static u32 frame_calls;

void pc_hooks_set_frame_limit(u32 limit, PcHookFn on_limit) {
    frame_limit = limit;
    frame_limit_fn = on_limit;
    frame_calls = 0;
    cd_finishes = 0;
    tops_since_finish = 0;
}

void pc_hooks_set_pass_observer(PcPassObserver fn) {
    pass_observer = fn;
}

void pc_hooks_set_input_observer(PcPassObserver fn) {
    input_observer = fn;
}

/* digits only, 1 .. 2^31 - 1; *end is left after the number */
static int parse_number(const char *s, const char **end, u32 *out) {
    uint64_t v = 0;
    const char *p = s;

    for (; *p >= '0' && *p <= '9'; p++) {
        v = v * 10 + (uint64_t)(*p - '0');
        if (v > 0x7FFFFFFFu) {
            return -1;
        }
    }
    if (p == s || v < 1) {
        return -1;
    }
    *end = p;
    *out = (u32)v;
    return 0;
}

int pc_moment_parse(const char *text, PcMoment *out, char *err, size_t err_size) {
    const char *p = text, *end;
    PcMoment m = {0, 0, 0, 0};

    if (strncmp(p, "pass:", 5) == 0 && parse_number(p + 5, &end, &m.pass) == 0 && *end == 0) {
        *out = m;
        return 0;
    }
    if (strncmp(p, "cd:", 3) == 0 && parse_number(p + 3, &end, &m.cd) == 0 && *end == '+' && parse_number(end + 1, &end, &m.since) == 0 &&
        *end == 0) {
        m.after_cd = 1;
        *out = m;
        return 0;
    }
    if (err != NULL && err_size != 0) {
        snprintf(err, err_size, "the moment is not pass:P or cd:N+K with counts of at least 1: %s", text);
    }
    return -1;
}

int pc_moment_met(const PcMoment *m, const PcPassEvent *ev) {
    return m->after_cd ? (ev->cd == m->cd && ev->since == m->since) : ev->pass == m->pass;
}

int pc_hooks_parse_frames(const char *text, u32 *out) {
    uint64_t v = 0;

    if (text == NULL || *text == 0) {
        return -1;
    }
    for (; *text != 0; text++) {
        if (*text < '0' || *text > '9') {
            return -1;
        }
        v = v * 10 + (uint64_t)(*text - '0');
        if (v > 0x7FFFFFFFu) {
            return -1;
        }
    }
    if (v < 1) {
        return -1;
    }
    *out = (u32)v;
    return 0;
}

u32 pc_hooks_frames_completed(void) {
    return frame_calls == 0 ? 0 : frame_calls - 1;
}

void pc_hook_frame(void) {
    frame_calls++;
    tops_since_finish++;
    pc_gte_vertex_begin_frame();
    if (pass_observer != NULL || input_observer != NULL) {
        PcPassEvent ev;

        ev.pass = frame_calls;
        ev.cd = cd_finishes;
        ev.since = cd_finishes == 0 ? 0 : tops_since_finish;
        if (input_observer != NULL) {
            input_observer(&ev);
        }
        if (pass_observer != NULL) {
            pass_observer(&ev);
        }
    }
    if (frame_limit != 0 && frame_calls - 1 == frame_limit && frame_limit_fn != NULL) {
        frame_limit_fn();
    }
}

/* actor_anim.c's .sbss window in ps1ram: config/splat.us.main.yaml links that file's .sbss (Math_steer_direction's scratch objects) from here */
#define STEER_SBSS_OFF 0x0009857Cu

void *pc_hook_steer_scratch(void) {
    return PS1_P(u8, PS1_KSEG0_BASE + STEER_SBSS_OFF);
}

static const void *temporal_object_record;

void pc_hook_temporal_object(const void *object_record) {
    temporal_object_record = object_record;
}

void pc_hook_temporal_vertex_key(void *addr, const void *vertex_source) {
    if (temporal_object_record != NULL && addr != NULL) {
        (void)pc_gte_vertex_set_motion_key(addr, temporal_object_record, vertex_source);
    }
}

void pc_hook_vertex_copy(void *dst, const void *src) {
    (void)pc_gte_vertex_copy(dst, src);
}

int pc_hook_vertex_derive2(void *dst, const void *a, double ca, const void *b, double cb, const void *depth_src) {
    return pc_gte_vertex_derive2(dst, a, ca, b, cb, depth_src);
}

static void flicker_raw_from_pos(PcFlickerRaw *dst, const PcGteVertexPos *vp)
{
    dst->x = vp->x;
    dst->y = vp->y;
    dst->depth = vp->depth;
    dst->hx = vp->hx;
    dst->hy = vp->hy;
    dst->hz = vp->hz;
    dst->hw_valid = vp->hw_valid;
}

/* integer rsin/rcos for the shadow hook without pulling the PS1 libgte object into runtime-only links (same table
 * rule: round(4096 * sin(i * 2 pi / 4096)), quarter-turn shifted for cosine). */
static s32 flicker_sin(s32 a)
{
    double t = (double)((u32)a & 0xFFFu) * (2.0 * 3.14159265358979323846 / 4096.0);
    return (s32)lround(sin(t) * 4096.0);
}

static s32 flicker_cos(s32 a)
{
    return flicker_sin((s32)((u32)a + 1024u));
}

void pc_hook_flicker_tile_culled(const void *work_ptr, unsigned face_flags, const void *uv_ptr, int flags, unsigned tile_cell,
                                 unsigned n) {
    const TileWork *work = (const TileWork *)work_ptr;
    const TileUv *uv = (const TileUv *)uv_ptr;
    PcFlickerRaw verts[4];
    PcGteVertexPos vp;
    u32 words[9];
    u32 z2, z3, word, reason;
    unsigned nverts = TILE_FACE_TRI(face_flags) ? 3u : 4u;
    unsigned i;

    if (!(pc_flicker_active() & PC_FLICKER_F1) || work == NULL || uv == NULL) return;
    for (i = 0; i < 3u; i++) {
        if (!pc_gte_vertex_current(i, &vp)) return;
        flicker_raw_from_pos(&verts[i], &vp);
    }
    if (nverts == 4u) {
        if (!pc_gte_vertex_project(work->corner[3].vx, work->corner[3].vy, work->corner[3].vz, &vp)) return;
        flicker_raw_from_pos(&verts[3], &vp);
    }
    if (!(flags << 24 > 0x7FFFFFFF)) {
        if (flags << 16 > 0x7FFFFFFF) {
            z2 = uv->first;
            z3 = uv->last;
            if (n >= 4u) word = *((u8 *)MEMMAP_PTR(SCRATCHPAD(0x187)) - n);
            else word = tile_cell;
        } else {
            z2 = 0x1F0000u;
            z3 = 0x1F1F1F00u;
            word = tile_cell;
        }
        word = ((word & 7u) << 5) | ((word >> 3) << 13) | ((word & 7u) << 21) | ((word >> 3) << 29);
        z2 += word;
        z3 += word;
    } else {
        z2 = uv->first;
        z3 = uv->last;
    }
    words[0] = (face_flags & 0x3FFFFFFu) | (nverts == 4u ? 0x2C000000u : 0x24000000u);
    words[1] = 0;
    words[2] = (z2 & 0xFFFFu) | work->clut | work->fog;
    words[3] = 0;
    words[4] = ((u32)z2 >> 16) | work->page;
    words[5] = 0;
    words[6] = z3 & 0xFFFFu;
    if (nverts == 4u) {
        words[7] = 0;
        words[8] = (u32)z3 >> 16;
    }
    pc_flicker_classify(verts, nverts, 1.0 / 65535.0, 1, &reason);
    /* A genuine back-face with all corners in front and on screen stays dropped; only near-plane/saturated faces
     * are captured for clipping. */
    if (!(reason & (PC_FLICKER_REASON_NEAR | PC_FLICKER_REASON_SATURATED | PC_FLICKER_REASON_TOO_BIG))) return;
    (void)pc_flicker_capture_polygon(words, nverts == 4u ? 9u : 7u, verts, nverts, reason);
}

void pc_hook_flicker_shadow_reject(const void *rec_ptr, int radius, int spread, int angle, int fade_level) {
    const u8 *rec = (const u8 *)rec_ptr;
    PcFlickerRaw verts[4];
    PcGteVertexPos vp;
    s32 corners[4][3];
    u32 words[9];
    u32 u0, v0, u1, v1, u2, v2, u3, v3;
    u32 reason, shade;
    s32 x, y, z, scale, base, i;

    if (!(pc_flicker_active() & PC_FLICKER_F1) || rec == NULL || fade_level >= 0x241) return;
    scale = *(u8 *)MEMMAP_PTR(SCRATCHPAD(0x74));
    if (scale < 0 || scale > 12) return;
    base = 12 - scale;
    x = (s32)(s16)((u32)rec[0] | ((u32)rec[1] << 8)) << scale;
    y = (s32)(s16)((u32)rec[2] | ((u32)rec[3] << 8)) << scale;
    z = (s32)(s16)((u32)rec[4] | ((u32)rec[5] << 8)) << scale;
    corners[0][0] = ((flicker_sin(angle - spread) * radius) >> base) + x;
    corners[0][1] = y;
    corners[0][2] = ((flicker_cos(angle - spread) * radius) >> base) + z;
    corners[1][0] = ((flicker_sin(angle + spread) * radius) >> base) + x;
    corners[1][1] = y;
    corners[1][2] = ((flicker_cos(angle + spread) * radius) >> base) + z;
    corners[2][0] = x * 2 - corners[1][0];
    corners[2][1] = y * 2 - corners[1][1];
    corners[2][2] = z * 2 - corners[1][2];
    corners[3][0] = x * 2 - corners[0][0];
    corners[3][1] = y * 2 - corners[0][1];
    corners[3][2] = z * 2 - corners[0][2];
    for (i = 0; i < 4; i++) {
        if (!pc_gte_vertex_project((s16)corners[i][0], (s16)corners[i][1], (s16)corners[i][2], &vp)) return;
        flicker_raw_from_pos(&verts[i], &vp);
    }
    if (fade_level < 0x40) {
        words[0] = 0x2E808080u;
    } else {
        shade = (u32)(0x240 - fade_level) >> 2;
        words[0] = 0x2E000000u | (shade << 16) | (shade << 8) | shade;
    }
    if (rec[6] != 0) {
        u0 = 0xC0; v0 = 0xE0; u1 = 0xDF; v1 = 0xE0; u2 = 0xC0; v2 = 0xFF; u3 = 0xDF; v3 = 0xFF;
    } else {
        u0 = 0xE0; v0 = 0xE0; u1 = 0xFF; v1 = 0xE0; u2 = 0xE0; v2 = 0xFF; u3 = 0xFF; v3 = 0xFF;
    }
    words[1] = 0;
    words[2] = u0 | (v0 << 8) | (0x3EF4u << 16);
    words[3] = 0;
    words[4] = u1 | (v1 << 8) | (0x45u << 16);
    words[5] = 0;
    words[6] = u2 | (v2 << 8);
    words[7] = 0;
    words[8] = u3 | (v3 << 8);
    pc_flicker_classify(verts, 4u, 0x30 / 65535.0, 0, &reason);
    reason |= PC_FLICKER_REASON_NEAR_REJECT;
    (void)pc_flicker_capture_polygon(words, 9u, verts, 4u, reason);
}

/* Effect sprites/squares: at the near reject (depth < 0xC0) their corners are camera-space (x +- r, y +- r, z) and
 * later projected with an identity matrix, so project them here with the current H/OFX/OFY. */
static void flicker_capture_camera_quad(const u8 *rec, s32 mx, s32 my, s32 mz, u32 near_reject_q16)
{
    PcFlickerRaw verts[4];
    PcGteVertexPos vp;
    u32 words[9];
    s32 r;
    s32 x0, y0, x1, y1;
    u32 reason;
    unsigned i;
    static const s32 cx[4] = {0, 1, 0, 1};
    static const s32 cy[4] = {0, 0, 1, 1};

    if (!(pc_flicker_active() & PC_FLICKER_F1) || rec == NULL) return;
    memcpy(&r, rec + 0x18, 4);
    x0 = mx - r;
    y0 = my - r;
    x1 = mx + r;
    y1 = my + r;
    for (i = 0; i < 4u; i++) {
        s32 px = cx[i] ? x1 : x0;
        s32 py = cy[i] ? y1 : y0;

        if (!pc_gte_vertex_project_camera(px, py, mz, &vp)) return;
        flicker_raw_from_pos(&verts[i], &vp);
    }
    memcpy(&words[0], rec + 4, 4);
    words[1] = 0;
    memcpy(&words[2], rec + 0x0C, 4);
    words[3] = 0;
    memcpy(&words[4], rec + 0x14, 4);
    words[5] = 0;
    memcpy(&words[6], rec + 0x1C, 4);
    words[7] = 0;
    memcpy(&words[8], rec + 0x24, 4);
    pc_flicker_classify(verts, 4u, (double)near_reject_q16 / 65535.0, 0, &reason);
    reason |= PC_FLICKER_REASON_NEAR_REJECT;
    (void)pc_flicker_capture_polygon(words, 9u, verts, 4u, reason);
}

void pc_hook_flicker_effect_sprite_reject(const void *rec, int mx, int my, int mz)
{
    if (mz >= 0xC0) return;
    flicker_capture_camera_quad((const u8 *)rec, mx, my, mz, 0xC0u);
}

void pc_hook_flicker_effect_square_reject(const void *rec, int mx, int my, int mz)
{
    if (mz >= 0xC0) return;
    flicker_capture_camera_quad((const u8 *)rec, mx, my, mz, 0xC0u);
}

/* Model faces (Model_draw_entry_mode0/1/2/3): the game stored the four clamped screen words at p[2],p[4],p[6],p[8]
 * (and R2 recorded the raw projections keyed by those addresses) before the far < 0xC1 near reject. */
void pc_hook_flicker_model_quad(const void *prim_ptr, unsigned flags, unsigned col0, unsigned col1, unsigned code,
                                unsigned clut, unsigned tpage, unsigned fog)
{
    const u32 *prim = (const u32 *)prim_ptr;
    PcFlickerRaw verts[4];
    PcGteVertexPos vp;
    u32 words[9];
    u32 reason;
    unsigned i;
    static const unsigned off[4] = {2u, 4u, 6u, 8u};

    if (!(pc_flicker_active() & PC_FLICKER_F1) || prim == NULL) return;
    for (i = 0; i < 4u; i++) {
        if (!pc_gte_vertex_lookup_raw(&prim[off[i]], &vp)) return;
        flicker_raw_from_pos(&verts[i], &vp);
    }
    words[0] = code;
    words[1] = prim[2];
    words[2] = (col0 & 0xFFFFu) | clut | fog;
    words[3] = prim[4];
    words[4] = ((col0 >> 16) & 0xFFFFu) | tpage;
    words[5] = prim[6];
    words[6] = col1 & 0xFFFFu;
    words[7] = prim[8];
    words[8] = (col1 >> 16) & 0xFFFFu;
    pc_flicker_classify(verts, 4u, 0xC1 / 65535.0, 0, &reason);
    reason |= PC_FLICKER_REASON_NEAR_REJECT;
    (void)pc_flicker_capture_polygon(words, 9u, verts, 4u, reason);
    (void)flags;
}

void pc_hook_flicker_billboard_reject(const void *rec_ptr, unsigned flags, int mx, int my, int mz, int size,
                                      unsigned near_limit)
{
    const u8 *rec = (const u8 *)rec_ptr;
    PcFlickerRaw verts[4];
    PcGteVertexPos vp;
    u32 words[9];
    s32 sn = 0, cs = 0;
    s32 px[4], py[4];
    u32 reason, clut, w0;
    unsigned i;

    if (!(pc_flicker_active() & PC_FLICKER_F1) || rec == NULL) return;
    if (mz >= (int)near_limit) return;
    if (flags & 0x20u) {
        u16 raw_i;
        s32 ang;

        memcpy(&raw_i, rec + 0x12, 2);
        ang = (s32)(raw_i & 0x3Fu) * 64;
        sn = (flicker_sin(ang) * size) >> 12;
        cs = (flicker_cos(ang) * size) >> 12;
        px[0] = mx - cs + sn; py[0] = my - cs - sn;
        px[1] = mx + cs + sn; py[1] = my - cs + sn;
        px[2] = mx - cs - sn; py[2] = my + cs - sn;
        px[3] = mx + cs - sn; py[3] = my + cs + sn;
    } else {
        px[0] = mx - size; py[0] = my - size;
        px[1] = mx + size; py[1] = my - size;
        px[2] = mx - size; py[2] = my + size;
        px[3] = mx + size; py[3] = my + size;
    }
    for (i = 0; i < 4u; i++) {
        if (!pc_gte_vertex_project_camera(px[i], py[i], mz, &vp)) return;
        flicker_raw_from_pos(&verts[i], &vp);
    }
    memcpy(&w0, rec, 4);
    clut = 0;
    memcpy(&clut, rec + 0xE, 2);
    {
        u32 col;
        memcpy(&col, rec + 4, 4);
        words[0] = col | 0x2C000000u;
    }
    words[1] = 0;
    words[2] = (w0 & 0xFFFF0000u) | (clut & 0xFFFFu);
    words[3] = 0;
    words[4] = (w0 << 16) | ((clut + 0x1Fu) & 0xFFFFu);
    words[5] = 0;
    words[6] = (clut + 0x1F00u) & 0xFFFFu;
    words[7] = 0;
    words[8] = (clut + 0x1F1Fu) & 0xFFFFu;
    pc_flicker_classify(verts, 4u, (double)near_limit / 65535.0, 0, &reason);
    reason |= PC_FLICKER_REASON_NEAR_REJECT;
    (void)pc_flicker_capture_polygon(words, 9u, verts, 4u, reason);
}
