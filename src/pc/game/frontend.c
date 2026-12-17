/* The window and the frame dumps of pc_game (frontend.h). */
#include "frontend.h"

#include "cd_drive.h"
#include "clock.h"
#include "app_lifecycle.h"
#include "card_host.h"
#include "display.h"
#include "framedump.h"
#include "gpucap.h"
#include "gpu_soft.h"
#include "flicker.h"
#include "temporal.h"
#include "gte_state.h"
#include "hooks.h"
#include "loading.h"
#include "pc_log.h"
#include "runtime.h"
#include "video.h"

#ifdef __APPLE__
#include "../gpu/metal/metal_gpu.h"
#include "../gpu/metal/metal_presenter.h"
#endif
#ifdef PC_IOS
#include "ios_runtime.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <time.h>

struct PcFrontend {
    PcFrontendOptions o;
    PcFrameTarget target[PC_FRONTEND_MAX_DUMPS + 1];
    unsigned char done[PC_FRONTEND_MAX_DUMPS];
    PcVideo *video;
#ifdef __APPLE__
    PcMetalGpu *gpu;    /* R1 Metal GPU renderer, NULL on the software path */
#else
    void *gpu;
#endif
    PcTemporalState *temporal; /* P6 MetalFX Temporal state, NULL unless temporal upscaling is active */
    u32 last_cd;
    int temporal_layout_logged;
    FILE *perf;
    u32 perf_rows;
    PcAudioOut *audio;
    uint64_t last_present, last_cpu;
    int lifecycle_paused;
};

static PcFrontend *active;

/* the game's words a moment's dump line carries: main's data, placed in ps1ram by syms.ld */
extern s8 Game_stage;
extern u8 D_800C1B10[];
extern u32 D_80098934[];                /* the current display buffer (a GameDB address) */

static void set_err(char *err, size_t n, const char *what) {
    if (err != NULL && n != 0) {
        snprintf(err, n, "%s", what);
    }
}

void pc_frontend_options_init(PcFrontendOptions *o) {
    memset(o, 0, sizeof(*o));
}

/* digits only, 1 .. 2^31 - 1 (the --frames rule) */
static int parse_count(const char *s, unsigned *out) {
    unsigned long long v = 0;

    if (*s == 0) {
        return -1;
    }
    for (; *s != 0; s++) {
        if (*s < '0' || *s > '9') {
            return -1;
        }
        v = v * 10 + (unsigned)(*s - '0');
        if (v > 0x7FFFFFFFull) {
            return -1;
        }
    }
    if (v < 1) {
        return -1;
    }
    *out = (unsigned)v;
    return 0;
}

int pc_frontend_add_dump(PcFrontendOptions *o, const char *n, const char *file, char *err, size_t err_size) {
    unsigned v;

    if (parse_count(n, &v) != 0) {
        set_err(err, err_size, "--dump-frame: the vblank is not a count of at least 1");
        return -1;
    }
    if (*file == 0) {
        set_err(err, err_size, "--dump-frame: no file name");
        return -1;
    }
    if (o->ndumps >= PC_FRONTEND_MAX_DUMPS) {
        set_err(err, err_size, "--dump-frame: more than 64 dumps");
        return -1;
    }
    o->dump_vblank[o->ndumps] = v;
    o->dump_file[o->ndumps] = file;
    o->ndumps++;
    return 0;
}

/* `option` is the name the messages carry: "--dump-at" or "--dump-gpu-at" */
static int add_moment(PcFrontendOptions *o, const char *option, const char *moment, const char *file, char *err, size_t err_size) {
    PcMoment m;
    char why[160];

    if (pc_moment_parse(moment, &m, why, sizeof(why)) != 0) {
        snprintf(err, err_size, "%s: %s", option, why);
        return -1;
    }
    if (*file == 0) {
        snprintf(err, err_size, "%s: no file name", option);
        return -1;
    }
    if (o->ndumps >= PC_FRONTEND_MAX_DUMPS) {
        snprintf(err, err_size, "%s: more than 64 dumps", option);
        return -1;
    }
    o->dump_is_moment[o->ndumps] = 1;
    o->dump_gpu[o->ndumps] = 0;
    o->dump_moment[o->ndumps] = m;
    o->dump_moment_text[o->ndumps] = moment;
    o->dump_vblank[o->ndumps] = 0;
    o->dump_file[o->ndumps] = file;
    o->ndumps++;
    return 0;
}

int pc_frontend_add_moment(PcFrontendOptions *o, const char *moment, const char *file, char *err, size_t err_size) {
    return add_moment(o, "--dump-at", moment, file, err, err_size);
}

int pc_frontend_add_gpu_moment(PcFrontendOptions *o, const char *moment, const char *file, char *err, size_t err_size) {
    int i;

    for (i = 0; i < o->ndumps; i++) {
        if (o->dump_gpu[i]) {
            set_err(err, err_size, "--dump-gpu-at: only one capture a run");
            return -1;
        }
    }
    if (add_moment(o, "--dump-gpu-at", moment, file, err, err_size) != 0) {
        return -1;
    }
    o->dump_gpu[o->ndumps - 1] = 1;
    return 0;
}

int pc_frontend_set_gpu_lead(PcFrontendOptions *o, const char *n, char *err, size_t err_size) {
    unsigned v;

    if (parse_count(n, &v) != 0 || v > PC_FRONTEND_GPU_LEAD_MAX) {
        set_err(err, err_size, "--gpu-lead is not a count in 1..64");
        return -1;
    }
    o->gpu_lead = v;
    return 0;
}

int pc_frontend_set_scale(PcFrontendOptions *o, const char *n, char *err, size_t err_size) {
    unsigned v;

    if (parse_count(n, &v) != 0 || v > 8) {
        set_err(err, err_size, "--scale is not a count in 1..8");
        return -1;
    }
    o->scale = (int)v;
    return 0;
}

int pc_frontend_set_presenter(PcFrontendOptions *o, const char *text, char *err, size_t err_size) {
    PcPresenterKind kind;

    if (pc_presenter_parse(text, &kind) != 0) {
        set_err(err, err_size, "--presenter is not auto, sdl or metal");
        return -1;
    }
    snprintf(o->presenter, sizeof(o->presenter), "%s", pc_presenter_kind_name(kind));
    return 0;
}

int pc_frontend_set_gpu_renderer(PcFrontendOptions *o, const char *text, char *err, size_t err_size) {
    PcGpuRendererKind kind;

    if (pc_gpu_renderer_parse(text, &kind) != 0) {
        set_err(err, err_size, "--gpu-renderer is not soft or metal");
        return -1;
    }
    snprintf(o->gpu_renderer, sizeof(o->gpu_renderer), "%s", pc_gpu_renderer_name(kind));
    return 0;
}

int pc_frontend_set_gpu_scale(PcFrontendOptions *o, const char *n, char *err, size_t err_size) {
    unsigned v;

    if (parse_count(n, &v) != 0 || v < 1 || v > GPU_FRONT_SCALE_MAX) {
        set_err(err, err_size, "--gpu-scale is not a count in 1..8");
        return -1;
    }
    o->gpu_scale = (int)v;
    return 0;
}

#ifdef __APPLE__
static void gpu_backend_reset(void *user) {
    pc_metal_gpu_reset((PcMetalGpu *)user);
    pc_temporal_note_reset(PC_TEMPORAL_RESET_LOAD);
}

static void gpu_backend_gp0(const u32 *words, u32 count, void *user) {
    pc_metal_gpu_gp0((PcMetalGpu *)user, words, count);
}

static void gpu_backend_gp1(u32 word, void *user) {
    pc_metal_gpu_gp1((PcMetalGpu *)user, word);
}

static void gpu_backend_ot_end(void *user) {
    pc_metal_gpu_ot_end((PcMetalGpu *)user);
}

static const GpuFrontBackend gpu_backend = {gpu_backend_reset, gpu_backend_gp0, gpu_backend_gp1, gpu_backend_ot_end};
#endif

static void close_gpu(PcFrontend *f) {
    pc_flicker_set_active(PC_FLICKER_OFF);
    if (f != NULL && f->temporal != NULL) {
        free(f->temporal);
        f->temporal = NULL;
    }
#ifdef __APPLE__
    if (f != NULL && f->gpu != NULL) {
        gpu_front_set_backend(NULL, NULL);
        pc_metal_gpu_close(f->gpu);
        f->gpu = NULL;
    }
#else
    (void)f;
#endif
}

int pc_frontend_set_upscaler(PcFrontendOptions *o, const char *text, char *err, size_t err_size) {
    PcUpscaler upscaler;

    if (pc_upscaler_parse(text, &upscaler) != 0) {
        set_err(err, err_size, "--upscaler is not off, fsr1, metalfx-spatial or metalfx-temporal");
        return -1;
    }
    snprintf(o->upscaler, sizeof(o->upscaler), "%s", pc_upscaler_name(upscaler));
    return 0;
}

int pc_frontend_set_upscale_quality(PcFrontendOptions *o, const char *text, char *err, size_t err_size) {
    PcUpscalerQuality quality;

    if (pc_upscaler_quality_parse(text, &quality) != 0) {
        set_err(err, err_size,
                "--upscale-quality is not native, quality, balanced, performance or ultra-performance");
        return -1;
    }
    snprintf(o->upscale_quality, sizeof(o->upscale_quality), "%s", pc_upscaler_quality_name(quality));
    return 0;
}

int pc_frontend_set_fix_flicker(PcFrontendOptions *o, const char *text, char *err, size_t err_size) {
    u32 mode;

    if (pc_flicker_parse(text, &mode) != 0) {
        set_err(err, err_size, "--fix-flicker is not off, on, f1 or f2");
        return -1;
    }
    snprintf(o->fix_flicker, sizeof(o->fix_flicker), "%s", pc_flicker_name(mode));
    return 0;
}

int pc_frontend_add_late(PcFrontendOptions *o, const char *text, char *err, size_t err_size) {
    char part[3][16];
    unsigned v[3];
    const char *p = text;
    int k;

    if (o->nlate >= PC_FRONTEND_MAX_LATE) {
        set_err(err, err_size, "--test-late: at most 4");
        return -1;
    }
    for (k = 0; k < 3; k++) {
        size_t n = strcspn(p, ":");

        if (n == 0 || n >= sizeof(part[k]) || (k < 2 ? p[n] != ':' : p[n] != 0)) {
            set_err(err, err_size, "--test-late is not FIRST:COUNT:US");
            return -1;
        }
        memcpy(part[k], p, n);
        part[k][n] = 0;
        if (parse_count(part[k], &v[k]) != 0) {
            set_err(err, err_size, "--test-late is not FIRST:COUNT:US (each a count of at least 1)");
            return -1;
        }
        p += n + (k < 2);
    }
    if (v[2] > 10000000u) {
        set_err(err, err_size, "--test-late: US is at most 10000000");
        return -1;
    }
    o->late_first[o->nlate] = v[0];
    o->late_count[o->nlate] = v[1];
    o->late_us[o->nlate] = v[2];
    o->nlate++;
    return 0;
}

int pc_frontend_wanted(const PcFrontendOptions *o) {
    return o->window || o->ndumps > 0 || o->perf_file != NULL;
}

/* The start-up text's font, straight from the open disc image (the drive model is not touched). Without it there is no text. */
static void start_loading_text(void) {
    static u8 file[PC_LOADING_FONT_SIZE];
    u8 raw[PC_CD_SECTOR_SIZE];
    char err[PC_CD_ERR_SIZE] = "not the font file";
    int i;

    if (pc_cd_image() == NULL) {
        return;
    }
    for (i = 0; i < PC_LOADING_FONT_SECTORS; i++) {
        if (pc_cd_image_read(pc_cd_image(), PC_LOADING_FONT_LBA + i, raw, err, sizeof(err)) != 0) {
            break;
        }
        memcpy(file + i * 0x800, raw + PC_CD_OFF_DATA, 0x800);
    }
    if (i < PC_LOADING_FONT_SECTORS || pc_loading_start(file, sizeof(file)) != 0) {
        PC_LOG_WARN("loader", "no Loading text: %s", err);
        fprintf(stderr, "pc_game: no Loading text: %s\n", err);
    } else {
        PC_LOG_INFO("loader", "loading text ready: font_sectors=%d lba=%u", PC_LOADING_FONT_SECTORS,
                    (unsigned)PC_LOADING_FONT_LBA);
    }
}

static void shutdown_video(void) {
#ifdef PC_IOS
    pc_lifecycle_clear_wait_callback();
    pc_ios_audio_session_set_handler(NULL, NULL);
#endif
    if (active != NULL && active->perf != NULL) {
        int failed = fclose(active->perf) != 0;
        active->perf = NULL;
        if (failed) {
            fprintf(stderr, "pc_game: --perf-log: close failed\n");
            _Exit(1);
        }
    }
    if (active != NULL) {
        close_gpu(active);
        if (active->video != NULL) {
            pc_video_close(active->video);
            active->video = NULL;
        }
    }
}

static uint64_t stamp(clockid_t clock) {
    struct timespec t;
    if (clock_gettime(clock, &t) != 0) {
        ps1_fatal("--perf-log: clock_gettime failed");
    }
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

void pc_frontend_audio(PcFrontend *f, PcAudioOut *audio) {
    if (f != NULL) {
        f->audio = audio;
    }
}

/* iOS lifecycle (issue #26): pause/resume the presenter and audio stream, flush memory cards and changed config,
 * free rebuildable caches on memory warnings. Desktop platforms never receive these events. */
#ifdef PC_IOS
static void lifecycle_flush(PcFrontend *f) {
    char err[256];

    pc_cardhost_flush();
    if (f != NULL && f->o.config_path != NULL && f->o.config_path[0] != 0 && f->o.player_config != NULL &&
        pc_user_config_save(f->o.config_path, f->o.player_config, err, sizeof(err)) != 0) {
        fprintf(stderr, "pc_game: lifecycle: cannot save config %s: %s\n", f->o.config_path, err);
    }
}

static void lifecycle_pause_outputs(PcFrontend *f) {
    if (f == NULL || f->lifecycle_paused) {
        return;
    }
    f->lifecycle_paused = 1;
    if (f->video != NULL) {
        pc_video_lifecycle_pause(f->video);
    }
    pc_audio_set_suspended(f->audio, 1);
    pc_ios_audio_session_set_active(0);
}

static void lifecycle_resume_outputs(PcFrontend *f) {
    if (f == NULL || !f->lifecycle_paused) {
        return;
    }
    f->lifecycle_paused = 0;
    pc_ios_audio_session_set_active(1);
    if (f->video != NULL) {
        pc_video_lifecycle_resume(f->video);
    }
    pc_audio_set_suspended(f->audio, 0);
}

static void lifecycle_low_memory(PcFrontend *f) {
    if (f != NULL && f->video != NULL) {
        pc_video_lifecycle_low_memory(f->video);
    }
}

static const char *lifecycle_event_name(PcAppEvent event) {
    switch (event) {
    case PC_APP_EVENT_WILL_RESIGN_ACTIVE: return "will_resign_active";
    case PC_APP_EVENT_DID_ENTER_BACKGROUND: return "did_enter_background";
    case PC_APP_EVENT_WILL_ENTER_FOREGROUND: return "will_enter_foreground";
    case PC_APP_EVENT_DID_BECOME_ACTIVE: return "did_become_active";
    case PC_APP_EVENT_LOW_MEMORY: return "low_memory";
    case PC_APP_EVENT_AUDIO_INTERRUPT_BEGAN: return "audio_interrupt_began";
    case PC_APP_EVENT_AUDIO_INTERRUPT_ENDED: return "audio_interrupt_ended";
    case PC_APP_EVENT_AUDIO_ROUTE_CHANGED: return "audio_route_changed";
    case PC_APP_EVENT_AUDIO_MEDIA_RESET: return "audio_media_reset";
    case PC_APP_EVENT_TERMINATING: return "terminating";
    default: return "unknown";
    }
}

static void lifecycle_apply(PcFrontend *f, PcAppEvent event, int detail, uint32_t actions) {
    if (actions & PC_LIFECYCLE_ACTION_PAUSE) {
        lifecycle_pause_outputs(f);
    }
    if (actions & PC_LIFECYCLE_ACTION_FLUSH) {
        lifecycle_flush(f);
    }
    if (actions & PC_LIFECYCLE_ACTION_LOW_MEMORY) {
        lifecycle_low_memory(f);
    }
    if ((actions & PC_LIFECYCLE_ACTION_AUDIO_ROUTE_CHANGED) && !pc_lifecycle_paused()) {
        pc_ios_audio_session_set_active(1);
    }
    if ((actions & PC_LIFECYCLE_ACTION_AUDIO_MEDIA_RESET) && !pc_lifecycle_paused()) {
        pc_ios_audio_session_reconfigure();
        pc_audio_set_suspended(f != NULL ? f->audio : NULL, 1);
        pc_audio_set_suspended(f != NULL ? f->audio : NULL, 0);
    }
    if (actions & PC_LIFECYCLE_ACTION_RESUME) {
        lifecycle_resume_outputs(f);
    }
    fprintf(stderr, "pc_game: ios lifecycle: %s detail=%d actions=0x%x state=%s paused=%d%s\n",
            lifecycle_event_name(event), detail, (unsigned)actions, pc_lifecycle_state_name(), pc_lifecycle_paused(),
            (actions & PC_LIFECYCLE_ACTION_LOW_MEMORY) ? " (low-memory caches freed)" : "");
}

void pc_frontend_settings_pause(PcFrontend *f, int paused) {
    uint32_t actions = pc_lifecycle_set_ui_paused(paused);

    if (actions & PC_LIFECYCLE_ACTION_PAUSE) {
        lifecycle_pause_outputs(f);
    }
    if (actions & PC_LIFECYCLE_ACTION_RESUME) {
        lifecycle_resume_outputs(f);
    }
    fprintf(stderr, "pc_game: ios settings: %s ui_paused=%d paused=%d outputs_paused=%d\n",
            paused ? "panel-open-pause" : "panel-close-resume", pc_lifecycle_ui_paused(), pc_lifecycle_paused(),
            f != NULL ? f->lifecycle_paused : 0);
}

static void frontend_lifecycle_event(int app_event, void *user) {
    PcFrontend *f = user;
    PcAppEvent event = (PcAppEvent)app_event;
    uint32_t actions = pc_lifecycle_event(event, 0);

    lifecycle_apply(f, event, 0, actions);
}

static void frontend_ios_audio_event(PcIosAudioEvent event, int detail, void *user) {
    PcFrontend *f = user;
    PcAppEvent app_event;
    uint32_t actions;

    switch (event) {
    case PC_IOS_AUDIO_EVENT_INTERRUPTION_BEGAN: app_event = PC_APP_EVENT_AUDIO_INTERRUPT_BEGAN; break;
    case PC_IOS_AUDIO_EVENT_INTERRUPTION_ENDED: app_event = PC_APP_EVENT_AUDIO_INTERRUPT_ENDED; break;
    case PC_IOS_AUDIO_EVENT_ROUTE_CHANGED: app_event = PC_APP_EVENT_AUDIO_ROUTE_CHANGED; break;
    case PC_IOS_AUDIO_EVENT_MEDIA_SERVICES_RESET: app_event = PC_APP_EVENT_AUDIO_MEDIA_RESET; break;
    default: return;
    }
    actions = pc_lifecycle_event(app_event, detail);
    lifecycle_apply(f, app_event, detail, actions);
}

static void frontend_lifecycle_wait(void *user) {
    PcFrontend *f = user;

    if (f != NULL && f->video != NULL) {
        (void)pc_video_pause_wait(f->video);
    } else {
        struct timespec ts = {0, 16 * 1000 * 1000};
        nanosleep(&ts, NULL);
    }
}
#endif

/* CPU between observers includes game logic, software GPU and sound mixing; SDL's presentation and sleep are separate. */
static void perf_row(PcFrontend *f, u32 vblank, uint64_t cpu, uint64_t draw_begin) {
    PcVideoTiming t = {stamp(CLOCK_MONOTONIC), 0, 0, 0};
    PcAudioStats a = pc_audio_stats(f->audio);
    uint64_t end_cpu = stamp(CLOCK_THREAD_CPUTIME_ID);
    if (f->video != NULL) {
        t = pc_video_timing(f->video);
        t.draw_ns += draw_begin; /* conversion + event pump measured before pc_video_present */
    }
    if (fprintf(f->perf, "%u,%u,%d,%u,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64
                ",%u,%d,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%u\n",
                vblank, pc_hooks_frames_completed(), (int)Game_stage, *PS1_P(const u32, PS1_STAGE_WINDOW),
                f->last_present ? t.present_ns - f->last_present : 0,
                f->last_cpu ? cpu - f->last_cpu : 0, f->last_cpu ? end_cpu - f->last_cpu : 0,
                t.draw_ns, t.wait_ns, a.queued_bytes / 4u, a.device, a.underruns, a.stalls, a.dropped, t.reanchors) < 0) {
        ps1_fatal("--perf-log: write failed");
    }
    f->last_present = t.present_ns;
    f->last_cpu = stamp(CLOCK_THREAD_CPUTIME_ID);
    if (++f->perf_rows == 216000u) {
        int failed = fclose(f->perf) != 0;
        f->perf = NULL;
        if (failed) ps1_fatal("--perf-log: close failed");
        fprintf(stderr, "pc_game: --perf-log: 216000-row limit reached; logging stopped\n");
    }
}

/* "--dump-frame N" / "--dump-at MOMENT" for the messages of dump i */
static void dump_label(const PcFrontendOptions *o, int i, char *out, size_t n) {
    if (o->dump_is_moment[i]) {
        snprintf(out, n, "%s %s", o->dump_gpu[i] ? "--dump-gpu-at" : "--dump-at", o->dump_moment_text[i]);
    } else {
        snprintf(out, n, "--dump-frame %u", o->dump_vblank[i]);
    }
}

/* --exit-after-dumps: the run ends once every picture asked for is written */
static void exit_if_dumps_done(const PcFrontend *f) {
    int i;

    if (!f->o.exit_after_dumps) {
        return;
    }
    for (i = 0; i < f->o.ndumps; i++) {
        if (!f->done[i]) {
            return;
        }
    }
    printf("pc_game: dumps done\n");
    fflush(stdout);
    exit(0);
}

/* the moment `lead` passes before `m`: "pass:P" -> "pass:P-lead", "cd:N+K" -> "cd:N+(K-lead)"; 0 and *out, or -1 when the count does not
 * exceed the lead (the start would be before the first top, or before the CD event) */
static int lead_moment(const PcMoment *m, unsigned lead, PcMoment *out) {
    *out = *m;
    if (m->after_cd) {
        if (m->since <= lead) {
            return -1;
        }
        out->since = m->since - lead;
    } else {
        if (m->pass <= lead) {
            return -1;
        }
        out->pass = m->pass - lead;
    }
    return 0;
}

static unsigned gpu_lead_of(const PcFrontendOptions *o) {
    return o->gpu_lead != 0 ? o->gpu_lead : PC_FRONTEND_GPU_LEAD;
}

static int fill_capture(FILE *f, void *user, char *err, size_t err_size) {
    return gpucap_write(f, (const char *)user, err, err_size);
}

/* a --dump-gpu-at: the capture starts `lead` tops before the moment (VRAM and GPU state snapshot) and is written at the moment */
static void on_pass_gpu(PcFrontend *f, int i, const PcPassEvent *ev) {
    PcMoment start;
    char err[256], name[96];
    const char *text = f->o.dump_moment_text[i];

    if (f->done[i]) {
        return;
    }
    if (!gpucap_active() && lead_moment(&f->o.dump_moment[i], gpu_lead_of(&f->o), &start) == 0 && pc_moment_met(&start, ev)) {
        if (gpucap_begin(err, sizeof(err)) != 0) {
            ps1_fatal("--dump-gpu-at %s: %s", text, err);
        }
        printf("pc_game: GPU capture of moment %s started at pass %u (cd=%u since=%u vblank=%u)\n", text, ev->pass, ev->cd, ev->since,
               pc_clock_vblanks());
        fflush(stdout);
    }
    if (gpucap_active() && pc_moment_met(&f->o.dump_moment[i], ev)) {
        GpuSoftDisplay disp;
        u32 hash = gpu_soft_vram_hash();

        f->done[i] = 1;
        gpucap_end();
        gpu_soft_display(&disp);
        snprintf(name, sizeof(name), "gpucap-%s", text);
        if (pc_frametarget_write_with(&f->target[i], fill_capture, name, err, sizeof(err)) != 0) {
            ps1_fatal("--dump-gpu-at %s: %s", text, err);
        }
        printf("pc_game: captured GPU input up to moment %s to %s: %u words, %u primitives, pass=%u cd=%u since=%u vblank=%u "
               "vram_hash=0x%08x sx=%u sy=%u mode=%u\n",
               text, f->target[i].path, gpucap_event_words(), gpucap_primitives(), ev->pass, ev->cd, ev->since, pc_clock_vblanks(),
               (unsigned)hash, (unsigned)disp.start_x, (unsigned)disp.start_y, (unsigned)disp.mode);
        fflush(stdout);
        exit_if_dumps_done(f);
    }
}

/* once per top of the game's frame loop, from the hooks: the dumps at a game moment. The display area is read as it is now: the loop top
 * is after the previous pass's DrawSync(0), so the draw that pass started has finished, and before this pass's wait. */
static void on_pass(const PcPassEvent *ev) {
    PcFrontend *f = active;
    PcDisplayArea area;
    GpuSoftDisplay disp;
    char err[256];
    int i;

    if (ev->pass == 1u || ev->pass % 60u == 0u) {
        PcCdStats cs;

        pc_cd_get_stats(&cs);
        PC_LOG_INFO("heartbeat", "pass=%u cd=%u since=%u stage=%d window=0x%08x main=%u sub=%u vblank=%u cd_sectors=%u cd_data=%u cd_xa=%u",
                    ev->pass, ev->cd, ev->since, (int)Game_stage, *PS1_P(const u32, PS1_STAGE_WINDOW),
                    (unsigned)D_800C1B10[0], (unsigned)D_800C1B10[1], pc_clock_vblanks(), cs.sectors_read,
                    cs.data_sectors, cs.xa_to_sink);
    }
    if (f->temporal != NULL) {
        PcTemporalCamera cam;
        PcTemporalFrame frame;
        PcDisplayArea tarea;

        pc_temporal_capture_camera_matrix(&cam, (const u32 *)MEMMAP_PTR(SCRATCHPAD(8)), pc_gte.ctrl);
        if (f->gpu != NULL) pc_metal_gpu_display_area(f->gpu, &tarea);
        else pc_display_area(&tarea);
        if (f->last_cd != ev->cd) {
            pc_temporal_state_request_reset(f->temporal, PC_TEMPORAL_RESET_LOAD);
            f->last_cd = ev->cd;
        }
        pc_temporal_state_begin_frame(f->temporal, &cam, tarea.x, tarea.y, tarea.w, tarea.h, (int)Game_stage);
        pc_temporal_object_begin_frame();
        pc_temporal_state_snapshot(f->temporal, &frame);
        pc_video_set_temporal_frame(f->video, &frame);
        if (f->gpu != NULL) {
            double ps1x = 0.0, ps1y = 0.0;
            pc_video_temporal_jitter_ps1(f->video, &tarea, frame.jitter_x, frame.jitter_y, &ps1x, &ps1y);
            pc_metal_gpu_set_jitter(f->gpu, (float)ps1x, (float)ps1y);
        }
    }
    for (i = 0; i < f->o.ndumps; i++) {
        if (f->o.dump_gpu[i]) {
            on_pass_gpu(f, i, ev);
            continue;
        }
        if (f->o.dump_is_moment[i] && !f->done[i] && pc_moment_met(&f->o.dump_moment[i], ev)) {
            f->done[i] = 1;
            pc_display_area(&area);
            gpu_soft_display(&disp);
            if (pc_frametarget_write(&f->target[i], gpu_soft_vram(), &area, err, sizeof(err)) != 0) {
                ps1_fatal("--dump-at %s: %s", f->o.dump_moment_text[i], err);
            }
            printf("pc_game: dumped moment %s (%ux%u%s) to %s: pass=%u cd=%u since=%u vblank=%u stage=%d window=0x%08x "
                   "buf=%u counter=%u db=0x%08x off=%u sx=%u sy=%u mode=%u\n",
                   f->o.dump_moment_text[i], area.w, area.h, area.depth24 ? ", 24-bit" : "", f->target[i].path, ev->pass, ev->cd,
                   ev->since, pc_clock_vblanks(), (int)Game_stage, *PS1_P(const u32, PS1_STAGE_WINDOW),
                   (unsigned)*(volatile u8 *)MEMMAP_PTR(SCRATCHPAD(0)), (unsigned)*(volatile u16 *)MEMMAP_PTR(SCRATCHPAD(2)),
                   (unsigned)D_80098934[0], (unsigned)disp.display_off, (unsigned)disp.start_x, (unsigned)disp.start_y,
                   (unsigned)disp.mode);
            fflush(stdout);
            exit_if_dumps_done(f);
        }
    }
}

/* once per counted vblank, from the clock */
static void on_vblank(u32 vblank) {
    PcFrontend *f = active;
    PcDisplayArea area;
    char err[256];
    int i;
    uint64_t cpu = f->perf ? stamp(CLOCK_THREAD_CPUTIME_ID) : 0, draw_begin = 0;

    pc_display_area(&area);
    if (vblank % 300u == 0u) {
        PcCdStats cs;

        pc_cd_get_stats(&cs);
        PC_LOG_INFO("heartbeat", "vblank=%u pass=%u stage=%d window=0x%08x main=%u sub=%u area=%ux%u paused=%d cd_sectors=%u cd_data=%u",
                    vblank, pc_hooks_frames_completed(), (int)Game_stage, *PS1_P(const u32, PS1_STAGE_WINDOW),
                    (unsigned)D_800C1B10[0], (unsigned)D_800C1B10[1], area.w, area.h, pc_lifecycle_paused(),
                    cs.sectors_read, cs.data_sectors);
    }
    for (i = 0; i < f->o.ndumps; i++) {
        if (!f->o.dump_is_moment[i] && !f->done[i] && f->o.dump_vblank[i] == vblank) {
            f->done[i] = 1;
            if (pc_frametarget_write(&f->target[i], gpu_soft_vram(), &area, err, sizeof(err)) != 0) {
                ps1_fatal("--dump-frame %u: %s", vblank, err);
            }
            printf("pc_game: dumped vblank %u (%ux%u%s) to %s\n", vblank, area.w, area.h, area.depth24 ? ", 24-bit" : "", f->target[i].path);
            fflush(stdout);
            exit_if_dumps_done(f);
        }
    }
    if (f->video != NULL) {
        static u8 rgb[PC_DISPLAY_RGB_MAX];
        uint64_t begin = f->perf ? stamp(CLOCK_MONOTONIC) : 0;
        size_t n = f->gpu != NULL ? (size_t)area.w * area.h * 3u : pc_display_rgb(gpu_soft_vram(), &area, rgb, sizeof(rgb));

        if (f->o.nlate > 0) {
            uint64_t late = 0;

            for (i = 0; i < f->o.nlate; i++) {
                if (vblank >= f->o.late_first[i] && vblank - f->o.late_first[i] < f->o.late_count[i]) {
                    late += (uint64_t)f->o.late_us[i] * 1000u;
                }
            }
            pc_video_set_late(f->video, late);
        }
        if (pc_video_pump(f->video)) {
            printf("pc_game: window closed\n");
            fflush(stdout);
            /* atexit closes audio before video: SDL_Quit would destroy its live stream here. */
            exit(0);
        }
        if (pc_lifecycle_paused()) {
            return;             /* backgrounded/interrupted: do not draw or present */
        }
        u32 w = area.w, h = area.h;

#ifdef __APPLE__
        if (f->gpu != NULL) {
            if (pc_metal_gpu_flush(f->gpu, 0, err, sizeof(err)) != 0) {
                ps1_fatal("the window: %s", err);
            }
            draw_begin = f->perf ? stamp(CLOCK_MONOTONIC) - begin : 0;
            if (f->temporal != NULL) {
                if (pc_video_present_metal_gpu_ex(f->video, pc_metal_gpu_color_texture(f->gpu),
                                                  pc_metal_gpu_raw_texture(f->gpu), pc_metal_gpu_depth_texture(f->gpu),
                                                  pc_metal_gpu_aux_texture(f->gpu), &area,
                                                  pc_metal_gpu_frame_serial(f->gpu), err, sizeof(err)) != 0) {
                    ps1_fatal("the window: %s", err);
                }
                if (!f->temporal_layout_logged) {
                    u32 iw = 0, ih = 0, ow = 0, oh = 0;
                    if (pc_video_temporal_layout(f->video, &area, &iw, &ih, &ow, &oh) == 0) {
                        fprintf(stderr, "pc_game: upscaler=metalfx-temporal quality=%s internal=%ux%u output=%ux%u "
                                        "reactive_mask=%d\n",
                                pc_upscaler_quality_name(pc_video_upscaler_quality(f->video)), iw, ih, ow, oh,
                                pc_video_temporal_reactive_mask(f->video));
                        f->temporal_layout_logged = 1;
                    }
                }
            } else if (pc_video_present_metal_gpu(f->video, pc_metal_gpu_color_texture(f->gpu),
                                                  pc_metal_gpu_raw_texture(f->gpu), &area, err, sizeof(err)) != 0) {
                ps1_fatal("the window: %s", err);
            }
        } else
#endif
        {
            static int loading_was_showing;
            int loading_now = 0;

            if (n != 0) {
                loading_now = pc_loading_draw(rgb, &w, &h, vblank);
                if (loading_was_showing && !loading_now) {
                    PC_LOG_INFO("loader", "loading text ended: first game picture vblank=%u pass=%u stage=%d window=0x%08x area=%ux%u",
                                vblank, pc_hooks_frames_completed(), (int)Game_stage, *PS1_P(const u32, PS1_STAGE_WINDOW),
                                area.w, area.h);
                }
                loading_was_showing = loading_now;
            }
            draw_begin = f->perf ? stamp(CLOCK_MONOTONIC) - begin : 0;
            if (n == 0 || pc_video_present(f->video, rgb, w, h, err, sizeof(err)) != 0) {
                PC_LOG_ERROR("video", "software present failed: %s", n == 0 ? "display area does not fit" : err);
                ps1_fatal("the window: %s", n == 0 ? "the display area does not fit the picture buffer" : err);
            }
        }
        {
            static int first_present_logged;
            if (!first_present_logged) {
                first_present_logged = 1;
                PC_LOG_INFO("video", "first present attempted: vblank=%u pass=%u path=%s area=%ux%u",
                            vblank, pc_hooks_frames_completed(), f->gpu != NULL ? "metal-r1" : "software-presenter",
                            area.w, area.h);
            }
        }
    }
    if (f->perf) {
        perf_row(f, vblank, cpu, draw_begin);
    }
}

int pc_frontend_check(const PcFrontendOptions *o, const char *root, const PcOutName *avoid, int navoid, char *err, size_t err_size) {
    PcFrameTarget *t;
    char why[256];
    int which = 0, r;

    const char *files[PC_FRONTEND_MAX_DUMPS + 1];
    int count = o->ndumps + (o->perf_file != NULL);

    if (count == 0) {
        return 0;
    }
    for (which = 0; which < o->ndumps; which++) {
        PcMoment start;

        if (o->dump_gpu[which] && lead_moment(&o->dump_moment[which], gpu_lead_of(o), &start) != 0) {
            snprintf(err, err_size,
                     "--dump-gpu-at %s: the moment's count must exceed --gpu-lead %u (the capture starts that many tops before it)",
                     o->dump_moment_text[which], gpu_lead_of(o));
            return -1;
        }
    }
    which = 0;
    t = calloc((size_t)count, sizeof(*t));
    if (t == NULL) {
        set_err(err, err_size, "out of memory");
        return -1;
    }
    memcpy(files, o->dump_file, (size_t)o->ndumps * sizeof(files[0]));
    files[o->ndumps] = o->perf_file;
    r = pc_frametargets_check(t, count, root, files, avoid, navoid, &which, why, sizeof(why));
    if (r != 0) {
        char label[96];

        if (which == o->ndumps) snprintf(label, sizeof(label), "--perf-log");
        else dump_label(o, which, label, sizeof(label));
        snprintf(err, err_size, "%s: %s", label, why);
    }
    free(t);
    return r;
}

PcFrontend *pc_frontend_start(const PcFrontendOptions *o, const char *root, const PcOutName *avoid, int navoid, char *err,
                              size_t err_size) {
    PcFrontend *f = calloc(1, sizeof(*f));

    if (f == NULL) {
        set_err(err, err_size, "out of memory");
        return NULL;
    }
    f->o = *o;
    if (o->ndumps > 0 || o->perf_file != NULL) {
        char why[256];
        int which = 0;
        const char *files[PC_FRONTEND_MAX_DUMPS + 1];
        int count = o->ndumps + (o->perf_file != NULL);
        memcpy(files, o->dump_file, (size_t)o->ndumps * sizeof(files[0]));
        files[o->ndumps] = o->perf_file;

        if (pc_frametargets_open(f->target, count, root, files, avoid, navoid, &which, why, sizeof(why)) != 0) {
            char label[96];

            if (which == o->ndumps) snprintf(label, sizeof(label), "--perf-log");
            else dump_label(o, which, label, sizeof(label));
            snprintf(err, err_size, "%s: %s", label, why);
            free(f);
            return NULL;
        }
    }
    if (o->window) {
        char why[256];
        PcGpuRendererKind gpu_kind = PC_GPU_RENDERER_SOFT;
        int gpu_scale = GPU_FRONT_DEFAULT_SCALE;
        int gpu_scale_explicit = 0;
        u32 flicker_mode = PC_FLICKER_OFF;
        const char *presenter = o->presenter[0] ? o->presenter : NULL;
        const char *cfg_gpu = o->player_config != NULL ? o->player_config->gpu_renderer : NULL;
        const char *cfg_presenter = o->player_config != NULL ? o->player_config->presenter : NULL;
        const char *cfg_flicker = o->player_config != NULL ? o->player_config->fix_flicker : NULL;

        gpu_kind = pc_gpu_renderer_select(cfg_gpu, o->gpu_renderer[0] ? o->gpu_renderer : NULL);
        if (o->gpu_scale != 0) {
            gpu_scale = o->gpu_scale;
            gpu_scale_explicit = 1;
        } else if (o->player_config != NULL && o->player_config->gpu_scale != 0) {
            gpu_scale = o->player_config->gpu_scale;
            gpu_scale_explicit = 1;
        }
#ifndef __APPLE__
        (void)gpu_scale_explicit;
#endif
        flicker_mode = pc_flicker_select(cfg_flicker, o->fix_flicker[0] ? o->fix_flicker : NULL);
        if (gpu_kind == PC_GPU_RENDERER_METAL) {
            if (!pc_gpu_renderer_supported(gpu_kind)) {
                fprintf(stderr, "pc_game: gpu_renderer=metal is not available on this platform; using the software GPU\n");
                gpu_kind = PC_GPU_RENDERER_SOFT;
            } else {
                if (presenter == NULL && (cfg_presenter == NULL || cfg_presenter[0] == 0 || strcmp(cfg_presenter, "auto") == 0 ||
                                          strcmp(cfg_presenter, "metal") == 0)) {
                    presenter = "metal";
                } else if (presenter == NULL || strcmp(presenter, "metal") != 0) {
                    fprintf(stderr, "pc_game: gpu renderer metal needs the Metal presenter; selecting presenter=metal\n");
                    presenter = "metal";
                }
            }
        }
        f->video = pc_video_open_player_with_options(o->scale != 0 ? o->scale : 2, 1, o->player_config, o->fullscreen,
                                                     presenter,
                                                     o->upscaler[0] ? o->upscaler : NULL,
                                                     o->upscale_quality[0] ? o->upscale_quality : NULL,
                                                     why, sizeof(why));
        if (f->video == NULL) {
            snprintf(err, err_size, "--window: %s", why);
            free(f);
            return NULL;
        }
        start_loading_text();
#ifdef PC_IOS
        pc_ios_install_replace_gesture();
#endif
#ifdef __APPLE__
        if (gpu_kind == PC_GPU_RENDERER_METAL) {
#ifdef PC_IOS
            if (!gpu_scale_explicit) {
                PcMetalCaps caps;
                pc_metal_query_caps(&caps);
                if (caps.available && caps.default_gpu_scale >= 1 && caps.default_gpu_scale <= GPU_FRONT_SCALE_MAX)
                    gpu_scale = caps.default_gpu_scale;
            }
#else
            (void)gpu_scale_explicit;
#endif
            if (!pc_video_uses_metal(f->video)) {
                fprintf(stderr, "pc_game: gpu_renderer=metal: the Metal presenter is not active; using the software GPU\n");
            } else {
                char gerr[256] = "unknown error";
                PcMetalGpu *mgpu = pc_metal_gpu_create(gpu_scale, pc_video_metal_device(f->video),
                                                       pc_video_metal_queue(f->video), gerr, sizeof(gerr));
                if (mgpu == NULL) {
                    fprintf(stderr, "pc_game: gpu_renderer=metal unavailable: %s; using the software GPU\n", gerr);
                } else {
                    PcMetalGpuInfo info;
                    pc_metal_gpu_info(mgpu, &info);
                    f->gpu = mgpu;
                    fprintf(stderr,
                            "pc_game: gpu_renderer=metal scale=%d requested=%d default=%d%s%s policy_max=%d%s%s device=%s\n",
                            info.scale, info.requested_scale, info.default_scale,
                            info.clamp_reason[0] ? " cap=" : "", info.clamp_reason,
                            info.policy_max_scale, info.policy_reason[0] ? " policy=" : "", info.policy_reason,
                            info.device_name);
                    gpu_front_set_backend(&gpu_backend, mgpu);
                }
            }
        }
#endif
        if (pc_video_upscaler(f->video) == PC_UPSCALER_METALFX_TEMPORAL) {
            int ok = 0;
#ifdef __APPLE__
            if (f->gpu == NULL) {
                fprintf(stderr, "pc_game: upscaler=metalfx-temporal needs the Metal R1 GPU renderer with R2 precise "
                                "vertices; upscaling disabled\n");
            } else if (!pc_metal_gpu_get_precise_vertices(f->gpu)) {
                fprintf(stderr, "pc_game: upscaler=metalfx-temporal needs R2 precise vertices; upscaling disabled\n");
            } else {
                PcMetalGpuInfo info;
                if (pc_metal_gpu_set_temporal_inputs(f->gpu, 1) != 0 ||
                    !pc_metal_gpu_get_temporal_inputs(f->gpu)) {
                    pc_metal_gpu_info(f->gpu, &info);
                    fprintf(stderr, "pc_game: upscaler=metalfx-temporal: cannot allocate the auxiliary temporal texture%s%s%s; "
                                    "upscaling disabled\n", info.clamp_reason[0] ? " (" : "",
                            info.clamp_reason[0] ? info.clamp_reason : "", info.clamp_reason[0] ? ")" : "");
                } else {
                    f->temporal = (PcTemporalState *)calloc(1, sizeof(*f->temporal));
                    if (f->temporal == NULL) {
                        fprintf(stderr, "pc_game: upscaler=metalfx-temporal: out of memory; upscaling disabled\n");
                    } else {
                        PcUpscalerCaps tcaps;
                        int trm = 0;
                        pc_metal_gpu_info(f->gpu, &info);
                        pc_temporal_state_init(f->temporal);
                        pc_temporal_state_request_reset(f->temporal, PC_TEMPORAL_RESET_FIRST);
                        pc_temporal_object_reset();
                        pc_metal_query_upscaler_caps(&tcaps, PC_UPSCALER_METALFX_TEMPORAL,
                                                     pc_video_upscaler_quality(f->video));
                        trm = tcaps.metalfx_temporal_reactive;
                        fprintf(stderr, "pc_game: upscaler=metalfx-temporal temporal=1 reactive_mask=%d gpu_scale=%d%s%s\n",
                                trm, info.scale, info.clamp_reason[0] ? " cap=" : "", info.clamp_reason);
                        ok = 1;
                    }
                }
            }
#else
            fprintf(stderr, "pc_game: upscaler=metalfx-temporal needs the Metal GPU renderer (not available on this "
                            "platform); upscaling disabled\n");
#endif
            if (!ok) {
                char uerr[256];
#ifdef __APPLE__
                if (f->gpu != NULL) pc_metal_gpu_set_temporal_inputs(f->gpu, 0);
#endif
                if (pc_video_set_upscaler(f->video, PC_UPSCALER_OFF, uerr, sizeof(uerr)) != 0) {
                    fprintf(stderr, "pc_game: %s\n", uerr);
                }
            }
        }
        if (flicker_mode != PC_FLICKER_OFF) {
#ifdef __APPLE__
            if (f->gpu == NULL) {
                fprintf(stderr, "pc_game: fix_flicker=%s needs the Metal R1 GPU renderer with R2; disabled\n",
                        pc_flicker_name(flicker_mode));
            } else if (!pc_metal_gpu_get_precise_vertices(f->gpu)) {
                fprintf(stderr, "pc_game: fix_flicker=%s needs R2 precise vertices; disabled\n", pc_flicker_name(flicker_mode));
            } else {
                u32 effective;

                pc_metal_gpu_set_fix_flicker(f->gpu, flicker_mode);
                effective = pc_metal_gpu_get_fix_flicker(f->gpu);
                if (effective == PC_FLICKER_OFF) {
                    fprintf(stderr, "pc_game: fix_flicker=%s unavailable; disabled\n", pc_flicker_name(flicker_mode));
                } else {
                    pc_flicker_set_active(effective);
                    fprintf(stderr, "pc_game: fix_flicker=%s f1=%d f2=%d (depth-tested opaque 3D, near-plane clipping)\n",
                            pc_flicker_name(effective), (effective & PC_FLICKER_F1) != 0, (effective & PC_FLICKER_F2) != 0);
                }
            }
#else
            fprintf(stderr, "pc_game: fix_flicker=%s needs the Metal GPU renderer (not available on this platform); disabled\n",
                    pc_flicker_name(flicker_mode));
#endif
        }
    }
    if (f->gpu != NULL) {
        gpu_front_reset();
        gpu_front_install();
    } else {
        gpu_soft_reset();
        gpu_soft_install();
    }
    if (o->perf_file != NULL) {
        f->perf = pc_out_open(f->target[o->ndumps].path, err, err_size);
        if (f->perf == NULL) {
            close_gpu(f);
            pc_video_close(f->video);
            free(f);
            return NULL;
        }
        setvbuf(f->perf, NULL, _IOFBF, 65536);
        fputs("vblank,pass,stage,window,interval_ns,game_cpu_ns,thread_cpu_ns,render_present_ns,wait_ns,queued_frames,device,underruns,stalls,dropped,reanchors\n", f->perf);
        if (f->video != NULL) pc_video_measure(f->video);
    }
    active = f;
    atexit(shutdown_video);
#ifdef PC_IOS
    pc_lifecycle_reset();
    if (f->video != NULL) {
        pc_video_set_lifecycle_callback(f->video, frontend_lifecycle_event, f);
        pc_lifecycle_set_wait_callback(frontend_lifecycle_wait, f);
    }
    pc_ios_audio_session_set_handler(frontend_ios_audio_event, f);
#endif
    pc_clock_set_vblank_observer(on_vblank);
    pc_hooks_set_pass_observer(on_pass);
    return f;
}

int pc_frontend_missed_dumps(const PcFrontend *f) {
    int i, missed = 0;

    if (f == NULL) {
        return 0;
    }
    for (i = 0; i < f->o.ndumps; i++) {
        if (!f->done[i]) {
            if (f->o.dump_is_moment[i]) {
                fprintf(stderr, "pc_game: %s %s: the run ended at pass %u\n", f->o.dump_gpu[i] ? "--dump-gpu-at" : "--dump-at",
                        f->o.dump_moment_text[i], pc_hooks_frames_completed());
            } else {
                fprintf(stderr, "pc_game: --dump-frame %u: the run ended at vblank %u\n", f->o.dump_vblank[i], pc_clock_vblanks());
            }
            missed++;
        }
    }
    return missed;
}
