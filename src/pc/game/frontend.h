#ifndef PC_GAME_FRONTEND_H
#define PC_GAME_FRONTEND_H

#include "hooks.h"
#include "outpath.h"
#include "audio.h"
#include "user_config.h"
#include "../gpu/presenter.h"
#include "../gpu/gpu_front.h"

#include <stddef.h>

/* The game program's picture and frame dumps (docs/pc-port.md, "Video"): what `pc_game --window` and `--dump-frame` do, installed as the
 * virtual clock's vblank observer (src/pc/runtime/clock.h), so the game's own code has no part in it.
 *
 *     --window [--scale N]            opens an SDL3 window (src/pc/sdl/video.c, 60 presents a second) showing the display area of the
 *                                     software GPU's VRAM once per vblank; the keyboard and gamepad drive port 1; closing the window
 *                                     or Escape ends the run (`pc_game: window closed`, exit 0). Without it SDL's video is never started.
 *     --dump-frame N FILE             (repeatable, up to PC_FRONTEND_MAX_DUMPS) the display area as it is at vblank N of the virtual
 *                                     clock (seen when the counter reaches N, before that vblank's VSyncCallback function) as an 8-bit RGB PNG at FILE, under
 *                                     the repository's build/ (src/pc/runtime/outpath.h). Headless or windowed.
 *     --dump-at MOMENT FILE           (repeatable, shares the 64 dumps with --dump-frame) the same picture at a game moment instead of a vblank:
 *                                     MOMENT is `pass:P` (the P-th arrival at the top of the game's frame loop) or `cd:N+K` (the K-th top
 *                                     after the N-th entry of Cd_request_finish); the picture is the display area as it is at that top,
 *                                     before the pass's own wait (docs/pc-port.md, "Same-moment frames"). The dump line carries the
 *                                     game's state words at the moment, for the comparison with Redux.
 *     --dump-gpu-at MOMENT FILE       (once; shares the 64 dumps' destination rules) the GPU input of the frames up to a game moment
 *                                     (src/pc/gpu/gpucap.h, docs/pc-port.md, "GPU input capture"): the VRAM and the GPU state `--gpu-lead`
 *                                     passes (default 3) before MOMENT and every GP0/GP1 word after, as a one-scene `GPUSCN02` file (the
 *                                     scene format of tools/pc/redux_vram.py) at FILE under build/: game data, never committed. The line
 *                                     it prints carries the hash of the VRAM at the moment, which `pc_gpusoft --play-scenes`
 *                                     must reproduce.
 *     --gpu-lead N                    passes before the moment at which the capture starts (1..64; the moment's own count must exceed it)
 *     --gpu-renderer soft|metal       provisional R1 renderer (docs/design-2.0/renderer-macos.md, P3/R1; macOS only, needs --window):
 *                                     metal draws GP0 primitives into an N x N scaled Metal VRAM with the Metal presenter displaying
 *                                     the N x N picture; soft/auto (the default) keeps today's software GPU and SDL/Metal path.
 *     --gpu-scale N                   R1 internal VRAM scale 1..8 (default 4, clamped to device limits/memory; needs --window)
 *     --exit-after-dumps              ends the run, exit 0 and `pc_game: dumps done` on stdout, as soon as every --dump-frame and --dump-at
 *                                     picture has been written (needs at least one of them; not with --window)
 * Any of the options installs the GPU front end's sink (src/pc/gpu/gpu_front.c), which feeds the software GPU and any
 * opt-in backend; without one the software GPU still does everything, and a plain run leaves DrawOTag alone. */

#define PC_FRONTEND_MAX_DUMPS 64
#define PC_FRONTEND_GPU_LEAD 3      /* passes a --dump-gpu-at capture starts before its moment: the frame on show was drawn within them */
#define PC_FRONTEND_GPU_LEAD_MAX 64
#define PC_FRONTEND_MAX_LATE 4      /* --test-late, D9 S17's measured runs */

typedef struct PcFrontend PcFrontend;

/* The options as parsed; fill with pc_frontend_options_init, pc_frontend_add_dump, and the two fields. */
typedef struct {
    int window;
    const char *perf_file;                  /* opt-in per-vblank CSV, also headless (unpaced) */
    int fullscreen;                         /* player's config or --fullscreen */
    char presenter[PC_USER_PRESENTER_MAX];  /* --presenter override; empty = player's config/default (issue #18) */
    char gpu_renderer[PC_USER_GPU_RENDERER_MAX]; /* --gpu-renderer override (soft|metal); empty = player config/default */
    int gpu_scale;                              /* --gpu-scale 1..8, 0 = player config/default (4) */
    char upscaler[PC_USER_UPSCALER_MAX];    /* --upscaler override; empty = player's config/default (issue #19) */
    char upscale_quality[PC_USER_UPSCALE_QUALITY_MAX]; /* --upscale-quality override */
    char fix_flicker[PC_USER_FLICKER_MAX];  /* --fix-flicker override; empty = player's config/default (P5) */
    int exit_after_dumps;                   /* --exit-after-dumps */
    int scale;                              /* 0 = the default, 2 */
    const PcUserConfig *player_config;       /* display settings for a player window */
    const char *config_path;                 /* player config.ini, flushed on iOS lifecycle background/termination */
    int ndumps;
    unsigned dump_vblank[PC_FRONTEND_MAX_DUMPS];        /* --dump-frame; unused for a moment */
    unsigned char dump_is_moment[PC_FRONTEND_MAX_DUMPS];
    PcMoment dump_moment[PC_FRONTEND_MAX_DUMPS];
    unsigned char dump_gpu[PC_FRONTEND_MAX_DUMPS];       /* a --dump-gpu-at: the scene file instead of the picture */
    unsigned gpu_lead;                                   /* --gpu-lead, 0 = the default (PC_FRONTEND_GPU_LEAD) */
    const char *dump_moment_text[PC_FRONTEND_MAX_DUMPS];
    const char *dump_file[PC_FRONTEND_MAX_DUMPS];
    int nlate;                                           /* --test-late FIRST:COUNT:US (with --window): vblanks FIRST..FIRST+COUNT-1 */
    unsigned late_first[PC_FRONTEND_MAX_LATE], late_count[PC_FRONTEND_MAX_LATE], late_us[PC_FRONTEND_MAX_LATE];
} PcFrontendOptions;

void pc_frontend_options_init(PcFrontendOptions *o);
/* "--dump-frame N FILE": N a decimal count of at least 1, FILE not empty; 0, or -1 with a message (also at the 65th dump) */
int pc_frontend_add_dump(PcFrontendOptions *o, const char *n, const char *file, char *err, size_t err_size);
/* "--dump-at MOMENT FILE": 0, or -1 with a message (a malformed moment, no file name, the 65th dump) */
int pc_frontend_add_moment(PcFrontendOptions *o, const char *moment, const char *file, char *err, size_t err_size);
/* "--dump-gpu-at MOMENT FILE": as pc_frontend_add_moment, for the GPU input scene; one only. 0, or -1 with a message */
int pc_frontend_add_gpu_moment(PcFrontendOptions *o, const char *moment, const char *file, char *err, size_t err_size);
/* "--gpu-lead N", 1..PC_FRONTEND_GPU_LEAD_MAX */
int pc_frontend_set_gpu_lead(PcFrontendOptions *o, const char *n, char *err, size_t err_size);
/* "--scale N", 1..8 */
int pc_frontend_set_scale(PcFrontendOptions *o, const char *n, char *err, size_t err_size);
/* "--presenter auto|sdl|metal" (provisional, issue #18): the Metal presenter is opt-in; auto/sdl keep the existing SDL path. */
int pc_frontend_set_presenter(PcFrontendOptions *o, const char *text, char *err, size_t err_size);
/* "--gpu-renderer soft|metal" (provisional R1, issue #20); auto/soft keep the software GPU path. */
int pc_frontend_set_gpu_renderer(PcFrontendOptions *o, const char *text, char *err, size_t err_size);
/* "--gpu-scale N", 1..8 (the R1 N; device limits/memory may lower it). */
int pc_frontend_set_gpu_scale(PcFrontendOptions *o, const char *n, char *err, size_t err_size);
/* "--upscaler off|fsr1|metalfx-spatial|metalfx-temporal" and "--upscale-quality native|quality|balanced|performance|ultra-performance"
 * (provisional, issue #19/#23): default off; an upscaler needs the Metal presenter, and metalfx-temporal the R1 GPU renderer. */
int pc_frontend_set_upscaler(PcFrontendOptions *o, const char *text, char *err, size_t err_size);
int pc_frontend_set_upscale_quality(PcFrontendOptions *o, const char *text, char *err, size_t err_size);
/* P5 "--fix-flicker off|on|f1|f2": off by default; requires the R1 Metal renderer with R2 precise vertices
 * (disabled with a logged reason on other paths). */
int pc_frontend_set_fix_flicker(PcFrontendOptions *o, const char *text, char *err, size_t err_size);
/* "--test-late FIRST:COUNT:US" (D9 S17, docs/pc-port.md "Output timing (D9 S17)"): the window's pacing makes each of the vblanks FIRST to
 * FIRST + COUNT - 1 US microseconds late (pc_video_set_late; overlapping entries add up); FIRST and COUNT counts of at least 1, US
 * 1..10,000,000; at most PC_FRONTEND_MAX_LATE. 0, or -1 with a message. Needs --window (pc_game checks). */
int pc_frontend_add_late(PcFrontendOptions *o, const char *text, char *err, size_t err_size);
/* 1 when an option that needs the frontend was given */
int pc_frontend_wanted(const PcFrontendOptions *o);

/* The output names another writer of the run owns (src/pc/runtime/ramhash.h's pc_ramhash_names) are `avoid`/`navoid` below: a dump
 * destination equal to one of them, by either spelling, is a setup error. */

/* Looks at every dump destination under `root`'s build/ and creates, opens, truncates and removes nothing (pc_frametargets_check): the
 * confinement, the destination's state, duplicates among the dumps, and `avoid`. pc_game calls it before pc_ramhash_open can touch
 * anything, so that all the outputs of a run are validated together. 0, or -1 with a message in err. */
int pc_frontend_check(const PcFrontendOptions *o, const char *root, const PcOutName *avoid, int navoid, char *err, size_t err_size);

/* The same checks again, then the directories are tried, the window is opened if asked, the GPU sink and the observer are installed.
 * A problem here is a setup error before the game starts. NULL with a message in err. */
PcFrontend *pc_frontend_start(const PcFrontendOptions *o, const char *root, const PcOutName *avoid, int navoid, char *err, size_t err_size);
/* Borrow the game's audio output for queue/counter snapshots on the game thread. */
void pc_frontend_audio(PcFrontend *f, PcAudioOut *audio);
#ifdef PC_IOS
/* Pause/resume the game loop outputs for the in-app settings panel (issue #34): same presenter/audio suspension as
 * backgrounding, leaving the app lifecycle state unchanged and releasing held inputs. */
void pc_frontend_settings_pause(PcFrontend *f, int paused);
#endif

/* The dumps asked for and not taken: the run ended before their vblank or moment. Prints one line each (`pc_game: --dump-frame N: the run
 * ended at vblank M`, `pc_game: --dump-at MOMENT: the run ended at pass P`, the same for `--dump-gpu-at`) and returns their number; the
 * caller's exit status 1 says the run did not do what was asked. */
int pc_frontend_missed_dumps(const PcFrontend *f);

#endif /* PC_GAME_FRONTEND_H */
