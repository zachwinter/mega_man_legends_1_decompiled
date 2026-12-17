/* The PC game program's entry point (docs/pc-port.md, "Closure" and "pc_game start-up"; M7 tasks 8 and 10).
 *
 *     pc_game [--play [--headless]] [--launcher | --no-launcher] [--cue FILE | --chd FILE] [--exe-sha1 HEX] [--frames N] [--ramhash FILE [--ramlines FILE] [--rammask FILE [--ramowned FILE]] [--checkpoints N] [--margin N]]
 *             [--window [--scale N] [--fullscreen] [--presenter auto|sdl|metal] [--gpu-renderer soft|metal] [--gpu-scale N] [--upscaler off|fsr1|metalfx-spatial|metalfx-temporal] [--upscale-quality native|quality|balanced|performance|ultra-performance] [--fix-flicker off|on|f1|f2] [--audio-latency MS] [--test-late FIRST:COUNT:US]...] [--dump-frame N FILE]... [--dump-at MOMENT FILE]...
 *             [--dump-gpu-at MOMENT FILE [--gpu-lead N]] [--exit-after-dumps] [--perf-log FILE]
 *             [--press MOMENT BUTTON[+BUTTON...][,HOLD]]... [--press-file FILE]... [--trace-state] [--trace-sound]
 *             [--jev-log FILE [--jev-from N] [--jev-step K] [--jev-end-pass N] [--jev-live STATE_FIFO ACTION_FIFO [--jev-wait S]]]
 *             [--card1 PATH | --no-card1] [--card1-scratch] [--card2 PATH | --no-card2] [--card2-scratch]
 *             [--save-at MOMENT INDEX [--save-at ...] --save-card NAME [--save-card-from CARD] [--save-stage N ...] [--save-entry N ...] [--save-pos X,Y,Z,ANG ...]
 *              [--save-car STAGE,AREA ...]]
 *             [--state-at MOMENT STATE SUB]
 *             [--support-at MOMENT] [--audio-wav FILE] [--no-audio]
 *
 * No arguments, or --play with other options, loads user settings and opens a window (docs/playing.md). --play --headless keeps
 * the player's disc and card paths for bounded checks. Existing flag-only invocations keep their developer defaults and do not read config.
 * --perf-log FILE (under build/; docs/playing.md, "Performance") records one CSV row per vblank, up to 216,000 rows (~one hour).
 * Headless logging installs the software GPU and is unpaced. Reaching the limit closes the log and play continues.
 *
 * What the PS1's boot does before the game's own code, done here by C: the disc image (--cue or --chd; developer default disks/us/MML.cue, else disks/us/MEGAMAN_LEGENDS.chd)
 * is opened read-only through the CD layer, ROCK_NEO.EXE is found through ISO 9660 and read through the libcd HLE (src/pc/cd/cd_exe.c,
 * which `pc_cdcheck` shares), its SHA-1 is compared with --exe-sha1 (the runner passes config/disc.us.yaml's), the text segment is
 * loaded into ps1ram at the header's address and the bss range cleared, and the loaded image is checked against the file. Then the R4
 * table, the kernel HLE's block and the clock are set up and the game's `main`, the function behind the marker symbol `main_TEXT_START`
 * (`Game_run_frame_loop`), is called. The closure's stubs stop the run at the first game function that is still asm or the first Psy-Q library
 * call that has no HLE: `pc_missing_func: <name> ...` / `pc_missing_lib: <name> ...` on stderr, then abort (docs/pc-port.md, "How to
 * read a stop line"; `make pc-game` runs this and prints that line).
 *
 * --frames N (N >= 1) ends the run, exit 0 and the line `pc_game: frames N reached` on stdout, when N passes of the game's frame loop have
 * completed (PC_HOOK(frame) at the top of the loop of `main`: the call that starts pass N, so the N passes ran whole; docs/pc-port.md,
 * "Idle hook"). The wait at the top of every pass spends one vertical blank of model time per spin (PC_HOOK(idle)), so the clock, the
 * VSyncCallback function and the CD events run. Without --frames the loop is unbounded (the --timeout of the runner is the only end).
 *
 * --ramhash FILE writes the PC side of the boot-rung RAM comparison (src/pc/runtime/ramhash.c): checkpoint 0 just before `main`, one per
 * entry of Cd_request_finish (PC_HOOK(checkpoint)), the file rewritten at each so an aborting run leaves the checkpoints it reached;
 * the program exits 0 when the stop rule is met (`--checkpoints N` takes 0..N, else the first title-loaded one plus `--margin`, default 1).
 * FILE lies under <repository root>/build (a relative one is relative to the root). --ramlines FILE (with --ramhash) also writes the hashes of
 * every 64-byte line of the RAM at every checkpoint, in a second file of the same rules (the narrowing of ramhash_compare.py).
 * --rammask FILE (with --ramhash) is the word mask tools/pc/ramhash_mask.py writes: the listed words of a scratch copy of the RAM are zeroed
 * (or reduced to their `keep` bits) before the hashes are made, as the Redux probe does from the same file (docs/pc-port.md, "Word masks");
 * the file's SHA-1, checked against its header, is recorded in both results. --ramowned FILE (with --rammask) is the ownership record of the
 * mask's guarded (loader-leftover) words that tools/pc/redux_ramhash.py writes beside redux.json: per checkpoint, the words a load wrote
 * since checkpoint 0 on Redux, which are compared, not masked; a mask with guarded words needs it.
 *
 * --window and --dump-frame show the picture (src/pc/game/frontend.h; docs/pc-port.md, "Video"): an SDL3 window with the display area of the
 * software GPU's VRAM once per vblank and the pad on the keyboard and gamepad, and PNGs of the display area at given vblanks
 * (--dump-frame) or at given game moments (--dump-at pass:P / cd:N+K, "Same-moment frames"); --dump-gpu-at MOMENT FILE writes the GPU's
 * input up to a moment instead (docs/pc-port.md, "GPU input capture"; --gpu-lead N passes before it the capture starts, default 3);
 * --exit-after-dumps ends the run (exit 0, `pc_game: dumps done`) once every one of them is written. Without them SDL's video is never
 * started. A --dump-frame the run ended before is exit 1 (`pc_game: --dump-frame N: the run ended at vblank M`).
 *
 * --press MOMENT BUTTON[+BUTTON...][,HOLD] (repeatable; up to 200,000 presses in all; src/pc/runtime/pad_script.h, docs/pc-port.md, "Scripted input") presses
 * pad buttons at a game moment (pass:P or cd:N+K, as --dump-at) for HOLD passes of the frame loop (default 6): the mask goes to port 1
 * through the pad core (pc_pad_set_mask) and the game reads it at the next vblank, the way it reads the SDL keyboard. Each press going
 * down and coming up prints a `pc_game: press K MOMENT BUTTONS down|up at pass=.. cd=.. since=..` line (the observations the Redux
 * comparison checks; MOMENT and BUTTONS are rendered from the parsed press, the buttons in the list's order, each once), and a change of
 * the pad mask a `pc_game: pad mask ...` line, both with the game's state words. Not with --window (the SDL input owns the mask there).
 * --press-file FILE (repeatable) adds the presses of a press script (tools/pc/pressscript.py: one `MOMENT BUTTON[+BUTTON...][,HOLD]` a line, `#`
 * comments), each line through the same parser as --press; the presses of --press and --press-file are numbered in the order of the arguments.
 * --pad-phase-trace FILE (opt-in, off by default; src/pc/runtime/pad_phase.h, docs/pc-reduxchain.md) reads `P pass=<P> raw=0x<HEX>` sample rows from a
 * Redux replay trace and commits scripted pad edges at Redux's `Pads_update` sample boundary in either direction (keeping the old mask through
 * `Pads_update` when Redux still sees it, or refreshing the pad buffer before `Pads_update` when Redux already sees the edge). Headless only, not
 * with --jev-record.
 * --trace-state prints a `pc_game: state ...` line at every top of the loop where Game_stage or the stage window's word changed (the run
 * to a menu), a `pc_game: main state S step N ...` line where the game record's state or sub byte (D_800C1B10[0], [1]) changed, and a
 * `pc_game: seq 0/0 playing V ...` line where sequence 0 of access 0 started or stopped playing (what SsIsEos(0, 0) answers; D9 S13).
 * A `pc_game: stage visit ...` line records stage, window, area, live state and scripted play input when any of those fields changes.
 * --trace-sound prints the sound library's calls and the SPU's key events (D9 S13, the live side of tools/pc/libsnd_live.py): a
 * `pc_game: snd call vblank=V tick=T in=I FN A B C D` line at every recorded libsnd/libspu call (src/pc/runtime/snd.h, the arguments as
 * recorded), a `pc_game: snd key vblank=V tick=T in=I on|off mask=0x..` line at every SPU key on or off, and for each voice a key on
 * starts a `pc_game: snd voice vblank=V tick=T v=N start=0x.. pitch=0x.. adsr1=0x.. adsr2=0x.. vl=0x.. vr=0x..` line with the
 * registers it starts from. T is the sound tick (pc_snd_seq_now), I 1 inside the sound tick (the sequencer and the queued keys). A CC99
 * loop rewind (D9 S21) prints `pc_game: snd rewind vblank=V tick=T acc=A seq=S n=N`: T the sound tick of the loop end (the CC99 30 event)
 * that rewound sequence S of access A for the N-th time since its play; the line comes at that sequence's next event (V).
 *
 * --jev-log FILE (src/pc/game/jev_link.h; docs/emulator.md, "The PC backend"; under build/) logs the Jev probe's state line (`S pass=.. cd=..
 * stage=.. win=.. x=.. ...`) at every --jev-step-th top of the frame loop from --jev-from (defaults 6 and 0) and ends the run at the top of
 * --jev-end-pass; --jev-live STATE_FIFO ACTION_FIFO also sends each line down the first FIFO and waits (--jev-wait seconds, default 120) for the
 * player's reply on the second (`A BUTTON[+BUTTON]|- HOLD` presses, `Q why` ends the run), the protocol of redux/jev_probe.lua. Headless only.
 * --jev-record (also with --window and the presses above) logs the pad the game sees, `pad <pass> 0x<mask>`, the recorder of that probe: a
 * human's recording of a window run (tools/pc/jev_play.py record --backend pc --window); --jev-synth is its synthetic feed for the tests.
 *
 * The memory cards (src/pc/card/card_host.h; docs/pc-card.md, "Memory card", "T4: host side"): one raw 131,072-byte image file per card.
 * Card 1 is the file of --card1 PATH, by default ${XDG_DATA_HOME:-$HOME/.local/share}/mml-port/cards/card1.mcd, none with --no-card1; card 2
 * is empty unless --card2 PATH. A missing file is created as a formatted blank card; a call that changes the card is written back to its file
 * (temporary file, fsync, rename), also at exit and on SIGINT/SIGTERM/SIGHUP; a second instance on the same card, an unwritable file or
 * directory, a wrong size and the .gme/.vmp/.psv formats are setup errors. --cardN-scratch plays the card from memory (a copy of its file if it
 * exists, else a blank card), writes nothing, creates nothing and says at exit that the changes were discarded. Automated runs
 * (tools/pc/game_run.py and the tools that start this program) always pass --card1 build/pc/cards/<name>.mcd --card1-scratch: they never
 * touch the user's card. Both cards are planned (looked at, nothing made) and checked against each other and against every output of the
 * run before anything is created; then the directories, locks and missing files are made (pc_cardhost_plan/commit).
 *
 * --save-at MOMENT INDEX --save-card NAME (INDEX 0..4; NAME one plain file name, the new card file in this repository's build/pc/cards/: opened from the
 * root one directory at a time without following a link and made relative to that descriptor, card_host.h pc_cardhost_plan_new; an existing name, a
 * name with a "/" and any --card1 option are refused, exit 2; --save-card-from CARD makes the new card a copy of the raw card image CARD, read
 * only, instead of a blank one, so a route that Continues from CARD saves on: m7-pcplay20) is the generator of a card with a save file (docs/pc-card-t9.md, "T9a"): at
 * the moment (pass:P / cd:N+K, as --press) the game's own save code runs on the state the game is in: the packer Save_image_build builds the
 * 0x1F00-byte image in Cd_sector_ring, Save_image_seal seals it with the checksums, and Card_file_write writes it to slot 0 as the file named
 * Save_file_names[INDEX] ("BASLUS-00603-DASH0n"), the three calls the save screen makes (Card_slot_save_load, step 3); then the program ends (exit 0,
 * `pc_game: saved ...`, and the card file written back as at any exit). --save-stage N (0..127) sets Game_stage to N just before the packer runs,
 * so the save is of stage N (the load screen names the stage from that byte; the opening scene the scripted New Game path stays in is stage 0,
 * whose label is "No data!"): everything else in the image is the live state of that moment. The card file is game output: under build/,
 * never committed. --save-at may be given up to five times (distinct INDEXes, increasing pass moments): the saves are made in that order, in
 * one run, into the one new card (docs/pc-card-t9.md, "T9i"), and the program ends after the last; --save-stage once applies to every save, or once
 * per --save-at (the k-th for the k-th). --save-entry N (0..127; given as --save-stage is) sets the title-controller entry D_800C1B61[0] to N just before
 * the packer runs, the entry a card made in the game has (the scripted New Game path leaves 1, and a stage whose entry table has one word, as stage 18's
 * D_80108410 has, then indexes past it: docs/hard/hard-m7-sweep72.md, "Stage 18"); without it the save holds the live entry, as before.
 * --save-pos X,Y,Z,ANG (four integers -32768..32767; given as --save-stage is) sets the player's position (Player_work +0x14, x y z) and angle
 * (rot.y, +0x56) just before the packer: the save keeps them and the load's unpacker makes them the spawn record's (D_800C3560.., D_800C356A),
 * where Continue puts the player. With --save-stage and --save-entry it makes a card that starts at a real spawn point of another stage
 * (tools/pc/stage_spawns.py picks one from the stage's own tables; docs/pc-stagecards.md); without it the save holds the live position.
 * --save-car STAGE,AREA (two integers 0..127; given as --save-stage is) parks the support car there just before the packer: the Game_work bytes
 * D_800C1B88 (the car is out: 1), D_800C1B89 (its stage) and D_800C1B8A (its area), which the save keeps (image +0x204..+0x206) and the spawn list
 * reads (func_8002EA50 spawns a kind-0x60 selector-0x11 entry, the car, only in that stage and area); Roll's own "Support Car" choice writes
 * the stage and area bytes the same way (Support_roll_car_menu: answer 0 is stage 3, area 1). Without it the save holds the live bytes
 * (docs/pc-playthrough.md, milestone 16).
 *
 * --state-at MOMENT STATE SUB (once; src/pc/runtime/state_at.h; docs/pc-card-t9.md, "T9l") is the harness that reaches a game screen no press reaches:
 * at the moment (pass:P / cd:N+K) it writes the state byte and the sub byte of the game record D_800C1B10 (STATE, SUB digits, 0..255) and, for STATE 6
 * (the card screens), zeroes the 0x14-byte screen record Card_screen_work; nothing else is touched, the run goes on (a `--press` then walks the screen)
 * and a `pc_game: state-at ...` line says what was written.
 *
 * --support-at MOMENT (once; src/pc/runtime/support_at.h; docs/pc-card-t9.md, "T9q") is the narrow harness for the SUPPORT screen: at the moment it writes the
 * value 1 in the request byte of the game record (D_800C1B91, what nine stage objects do) and nothing else, and only while the game is in state 3; the
 * game's own state-3 handler then takes it to state 5. In another state nothing is written and the program ends with `pc_game: setup error: ...`, exit 2. A moment the
 * run ended before (the frame bound came first) is exit 1: `pc_game: --support-at MOMENT: the run ended at pass P` and a line saying the request was never written.
 *
 * --audio-wav FILE and --no-audio are the sound output (src/pc/sdl/audio.h, src/pc/runtime/wav_out.h; docs/pc-port.md, "Sound output (D9 S7)"):
 * the frames the sound clock makes due (44,100 Hz s16 stereo, floor(ticks x 49 / 10), 735 a vblank) go to a WAV (FILE under build/, the rule of
 * --ramhash; its sizes rewritten after every write, so any exit leaves a complete WAV; a write error stops the WAV with one message, not the run)
 * and/or the SDL audio device. A headless run never opens a device; --window opens one unless --no-audio (a device that cannot be opened is a
 * warning, and the null sink below takes its place: P19). --no-audio without --audio-wav installs the null sink (audio.h, pc_audio_open_null; m7-pcplay2): the frames are rendered and
 * discarded and the sequencer ticks at the same pace, so SsIsEos turns and a death reaches GAME OVER and the title headless. With neither
 * --audio-wav nor --no-audio a headless run installs no sink (the sequencer never ticks).
 * At exit one `pc_game: audio: ...` line on stderr gives the frames, ticks, vblanks, WAV bytes and the device's dropped frames.
 *
 * --spu-snaps LIST DIR (D9 S20, src/pc/game/spu_snap.h; repeatable lists, one DIR): the reverb work area and the unit's buffer address at the
 * listed vblanks' sequencer ticks, under build/, for tools/pc/reverb_area.py. Read only; needs a sink (--audio-wav, --no-audio or a window's device).
 * D9 S17 (docs/pc-port.md, "Output timing (D9 S17)"): the device plays the ring through a rate control, so a slow game slows the audio
 * instead of cutting it; with a device a second line `pc_game: audio: output: ...` gives its underruns, stalls, ratio and latency.
 * --audio-latency MS (with the device; 20..180) sets its trough target (default 4 vblanks, 66.7 ms). --test-late FIRST:COUNT:US (with
 * --window; up to 4) makes the window's vblanks FIRST..FIRST+COUNT-1 US microseconds late each: the measured runs' slow host.
 *
 * Exit status: 0 the program ended (a --ramhash run that reached its stop rule); 2 it could not start (usage, no disc image or one
 * too short for its own directory and the EXE, another EXE than --exe-sha1, a malformed EXE, an unusable --ramhash path, checkpoint 0
 * not writable: one `pc_game: setup error: ...` line on stderr); a runtime fatal (`ps1: ...`, a closure stub, a later checkpoint that
 * cannot be written) is an abort. Exit 1: the frame bound ended the run before a requested dump or the --support-at moment was reached. */
#include "audio.h"
#include "card_host.h"
#include "kernel.h"
#include "pc_card.h"
#include "plwork.h"
#include "clock.h"
#include "r4.h"

#include "cd_drive.h"
#include "cdring.h"
#include "cpu_time.h"
#include "cd_exe.h"
#include "frontend.h"
#include "framedump.h"
#include "fntwins.h"
#include "hooks.h"
#include "jev_link.h"
#include "outpath.h"
#include "pad.h"
#include "pad_phase.h"
#include "pad_script.h"
#include "ramhash.h"
#include "runtime.h"
#include "scene.h"
#include "snd.h"
#include "sound_clock.h"
#include "spu.h"
#include "spu_snap.h"
#include "state_at.h"
#include "support_at.h"
#include "../psyq/libsnd_seq.h"
#include "wav_out.h"
#include "user_config.h"
#ifdef PC_GAME_LAUNCHER
#include "../launcher/desktop_install.h"
#include "../launcher/launcher.h"
#endif
#include "video.h"
#include "pc_log.h"

#include <limits.h>
#include <stdio.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef PC_IOS
#include <sys/stat.h>
/* SDL3's iOS entry point: main() below becomes SDL_main() and the header provides the real main() that calls
 * SDL_RunApp()/UIApplicationMain (SDL3 README-ios.md). Only the iOS build defines PC_IOS. */
#include <SDL3/SDL_main.h>
#include "../sdl/ios_runtime.h"
#include "../sdl/pad_sdl.h"
#include "settings_registry.h"
#endif

#define EXE_NAME "ROCK_NEO.EXE"

/* The root of the developer outputs (--ramhash, --dump-frame, --audio-wav, --spu-snaps, --save-card, the Jev feed: each confined to
 * <root>/build) and of the developer disc default (<root>/disks/us/). A Linux developer build bakes in its checkout (PC_REPO_ROOT, from
 * tools/pc/configure_pc.py). A release build (PC_RELEASE: build/pc/release/pc_game, the program `make dist-linux` ships, and
 * build/win/release/pc_game.exe; user ruling RP-Q2 (b), 2026-12-01) holds no build path: the root is the folder the executable is
 * in, found at start-up. On Windows every build takes that folder (or --data-root; posix_compat.h: pc_win_data_root), a drive-letter
 * path with '/' separators. Player mode uses neither (its disc and cards come from the player settings). */
#ifdef PC_RELEASE
#ifdef PC_REPO_ROOT
#error "a release build takes no PC_REPO_ROOT (tools/pc/configure_pc.py and tools/pc/win/configure_win.py, the release objects)"
#endif
#elif !defined(PC_REPO_ROOT)
#error "PC_REPO_ROOT must be defined (tools/pc/configure_pc.py passes it)"
#endif

#ifdef _WIN32
#define PC_DATA_ROOT pc_win_data_root()
static char win_default_cue[PATH_MAX], win_default_chd[PATH_MAX];
#define DEFAULT_CUE win_default_cue
#define DEFAULT_CHD win_default_chd
#define PLAYING_GUIDE "docs/playing.md"
#elif defined(PC_RELEASE)
#include <SDL3/SDL_filesystem.h>
static char dev_root[PATH_MAX];
static char release_cue[PATH_MAX + 32], release_chd[PATH_MAX + 32];
#define PC_DATA_ROOT dev_root
#define DEFAULT_CUE release_cue
#define DEFAULT_CHD release_chd
#define PLAYING_GUIDE "README-FIRST.txt beside pc_game"

/* dev_root = the executable's folder (SDL_GetBasePath, '/' separators, no trailing one); 0, or -1 with `err` filled.
 * On iOS (issues #26, #30) the app bundle is read-only, so the confined developer-output root (--perf-log,
 * --audio-wav, --dump-frame, --spu-snaps) is the writable player data folder in the sandbox
 * ($HOME/Documents/Mega Man Legends PC) and its build/ directory is created here; outputs stay in Files and are
 * removed with the app. Player discs/cards/settings do not use this root (they use config.ini/user paths). */
static int dev_root_init(char *err, size_t err_size) {
#ifdef PC_IOS
    PcUserPaths paths;
    char perr[256], outdir[PATH_MAX];
    int n;
    if (pc_user_paths_for(PC_USER_PLATFORM_IOS, &paths, perr, sizeof(perr)) != 0) {
        snprintf(err, err_size, "%s", perr);
        return -1;
    }
    n = snprintf(dev_root, sizeof(dev_root), "%s", paths.data);
    if (n < 0 || (size_t)n >= sizeof(dev_root)) {
        snprintf(err, err_size, "the iOS player data path is too long");
        return -1;
    }
    n = snprintf(outdir, sizeof(outdir), "%s/build", dev_root);
    if (n < 0 || (size_t)n >= sizeof(outdir)) {
        snprintf(err, err_size, "the iOS output path is too long");
        return -1;
    }
    (void)mkdir(outdir, 0755);     /* best effort; a requested output reports the confinement error itself */
#else
    const char *base = SDL_GetBasePath();
    size_t n, k;
    if (base == NULL || (n = strlen(base)) == 0 || n >= sizeof(dev_root)) {
        snprintf(err, err_size, "cannot find the folder of the executable");
        return -1;
    }
    for (k = 0; k < n; k++) {
        dev_root[k] = base[k] == '\\' ? '/' : base[k];
    }
    dev_root[n] = 0;
    while (n > 1 && dev_root[n - 1] == '/') {
        dev_root[--n] = 0;
    }
#endif
    snprintf(release_cue, sizeof(release_cue), "%s/disks/us/MML.cue", dev_root);
    snprintf(release_chd, sizeof(release_chd), "%s/disks/us/MEGAMAN_LEGENDS.chd", dev_root);
    return 0;
}
#else
#define PC_DATA_ROOT PC_REPO_ROOT
#define DEFAULT_CUE PC_REPO_ROOT "/disks/us/MML.cue"
#define DEFAULT_CHD PC_REPO_ROOT "/disks/us/MEGAMAN_LEGENDS.chd"
#define PLAYING_GUIDE PC_REPO_ROOT "/docs/playing.md"
#endif

void Game_run_frame_loop(void);          /* main_TEXT_START: crt0's `main`, an alias in the matching build's link */

extern const Ps1FnTable pc_r4_main;      /* build/pc/closure/r4_main.c, generated by tools/pc/closure.py */
extern const Ps1OvlSet pc_r4_ovl;        /* build/pc/closure/r4_ovl.c: the overlays' tables, windows and ids */

/* the range crt0 clears, `D_80098158` / `D_800C5688` of the matching build's ELF (tools/pc/gen_syms.py, build/pc/syms.ld): the EXE header
 * has no bss range, crt0's first loop zeroes this one */
extern u8 pc_main_bss_start[], pc_main_bss_end[];
extern s8 Game_stage;                    /* main's data symbol, placed in ps1ram by syms.ld */
extern s8 D_800C1B61[];                  /* the title-controller entry point, [0] */
extern u8 D_800C4C48[];                  /* Scene_work, byte 0 is the active scene flag */

static PcRamhash *ramhash;
static PcFrontend *frontend;
static u32 frame_limit;                  /* --frames, 0 = none */
static PcAudioOut *audio;                /* the sound output (--audio-wav, the device of --window), NULL = none */
#ifdef PC_IOS
static PcUserConfig *ios_settings_config;
static const char *ios_settings_config_path;

static int ios_settings_apply_touch(void *user, const PcTouchConfig *tc) {
    (void)user;
    pc_pad_sdl_set_touch_config(tc);
    fprintf(stderr, "pc_game: ios settings: live apply touch enabled=%d layout=%s opacity=%d scale=%d deadzone=%d\n",
            tc->enabled, pc_touch_layout_name(tc->layout), tc->opacity, tc->scale, tc->deadzone);
    return 0;
}

static int ios_settings_apply_motion(void *user, const PcMotionConfig *mc) {
    (void)user;
    pc_pad_sdl_set_motion_config(mc);
    if (pc_ios_settings_is_open()) {
        pc_ios_motion_set_config(mc);
    } else {
        (void)pc_ios_motion_start(mc);
        if (mc->enabled) pc_ios_motion_set_active(1);
    }
    fprintf(stderr, "pc_game: ios settings: live apply motion enabled=%d mode=%s lift_button=%s threshold=%d\n",
            mc->enabled, pc_motion_mode_name(mc->mode), pc_motion_button_name(mc->lift_button), mc->lift_threshold);
    return 0;
}

static int ios_settings_apply_audio(void *user, int volume, int mute) {
    float gain = mute ? 0.0f : (float)volume / 100.0f;
    int rc = pc_audio_set_gain(audio, gain);
    (void)user;
    fprintf(stderr, "pc_game: ios settings: live apply audio volume=%d mute=%d gain=%.2f rc=%d\n", volume, mute,
            (double)gain, rc);
    return rc;
}

static void ios_settings_pause(void *user) {
    (void)user;
    pc_frontend_settings_pause(frontend, 1);
}

static void ios_settings_resume(void *user) {
    (void)user;
    pc_frontend_settings_pause(frontend, 0);
}

static int ios_settings_apply(void *user, int index) {
    PcSettingsApplyOps ops = {NULL, ios_settings_apply_touch, ios_settings_apply_motion, ios_settings_apply_audio};
    PcSettingsApplyResult result;
    const PcSettingDescriptor *desc = pc_settings_at(index);
    int rc = pc_settings_apply(user != NULL ? (const PcUserConfig *)user : ios_settings_config, index, &ops, &result);

    if (desc != NULL) {
        char value[128] = "";
        (void)pc_settings_get(user != NULL ? (const PcUserConfig *)user : ios_settings_config, index, value, sizeof(value));
        fprintf(stderr, "pc_game: ios settings: apply %s.%s=%s live=%d restart=%d rc=%d\n",
                desc->ini_section, desc->key, value, result.applied, result.restart_required, rc);
    }
    return rc;
}

static int ios_settings_save(void *user) {
    char err[256];
    int rc;

    if (user == NULL || ios_settings_config_path == NULL) return -1;
    err[0] = 0;
    rc = pc_settings_save(ios_settings_config_path, (const PcUserConfig *)user, err, sizeof(err));
    if (rc != 0) fprintf(stderr, "pc_game: ios settings: save error: %s\n", err[0] ? err : "unknown");
    return rc;
}

static void ios_settings_recenter(void *user) {
    (void)user;
    pc_ios_motion_recenter();
    pc_pad_sdl_motion_recenter();
    fprintf(stderr, "pc_game: ios settings: recenter motion requested\n");
}

static void ios_settings_replace_disc(void *user) {
    (void)user;
    pc_ios_show_replace_menu();
}
#endif

static void report_spu_snaps(void) {
    fprintf(stderr, "pc_game: --spu-snaps: %d written%s\n", pc_spu_snap_written(), pc_spu_snap_failed() ? ", stopped by a write error" : "");
}

/* at every exit (atexit, registered after the frontend's so it runs before SDL is shut down): the sink out, the device closed, the WAV's final
 * sizes, and the summary line */
static void close_audio(void) {
    PcAudioOut *out = audio;

    audio = NULL;
    (void)pc_audio_close(out, 1);
}

static int usage(const char *why) {
    fprintf(stderr, "pc_game: setup error: %s\n", why);
#ifdef _WIN32
    fprintf(stderr, "Windows: [--data-root DIR] (default: beside pc_game.exe)\n");
#endif
#if !defined(__APPLE__)
    fprintf(stderr, "usage: pc_game --install-desktop | --uninstall-desktop (alone: the Linux app menu entry)\n");
#endif
    fprintf(stderr, "usage: pc_game [--play [--headless]] [--launcher | --no-launcher] [--cue FILE | --chd FILE] [--exe-sha1 HEX] [--frames N] [--ramhash FILE [--ramlines FILE] [--rammask FILE [--ramowned FILE]] [--checkpoints N] [--margin N]]\n"
                    "                [--window [--scale N] [--fullscreen] [--presenter auto|sdl|metal] [--gpu-renderer soft|metal] [--gpu-scale N] [--upscaler off|fsr1|metalfx-spatial|metalfx-temporal] [--upscale-quality native|quality|balanced|performance|ultra-performance] [--fix-flicker off|on|f1|f2] [--audio-latency MS] [--test-late FIRST:COUNT:US]...] [--dump-frame N FILE]... [--dump-at MOMENT FILE]...\n"
                    "                [--dump-gpu-at MOMENT FILE [--gpu-lead N]] [--exit-after-dumps] [--perf-log FILE]\n"
                    "                [--press MOMENT BUTTON[+BUTTON...][,HOLD]]... [--press-file FILE]... [--pad-phase-trace FILE] [--trace-state] [--trace-sound]\n"
                    "                [--jev-log FILE [--jev-from N] [--jev-step K] [--jev-end-pass N] [--jev-live STATE_FIFO ACTION_FIFO [--jev-wait S]]\n"
                    "                           [--jev-foe] [--jev-foe-sel SEL[,SEL...]] [--jev-recs] [--jev-ramdump LIST] [--jev-wrec G:R[,G:R...]] [--jev-record [--jev-synth \"PASS|BUTTON[+BUTTON]|HOLD;...\"]]]\n"
                    "                [--card1 PATH | --no-card1] [--card1-scratch] [--card2 PATH | --no-card2] [--card2-scratch]\n"
                    "                [--save-pos X,Y,Z,ANG ...] (with --save-at: the saved player point and angle)\n"
                    "                [--save-car STAGE,AREA ...] (with --save-at: where the saved support car is parked)\n"
                    "                [--save-at MOMENT INDEX [--save-at ...] --save-card NAME [--save-card-from CARD] [--save-stage N ...] [--save-entry N ...]] [--state-at MOMENT STATE SUB]\n"
                    "                [--support-at MOMENT] [--audio-wav FILE] [--no-audio] [--spu-snaps LIST DIR] [--cd-timing off|cpu] [--stage-setup-charge | --no-stage-setup-charge]\n");
    return 2;
}

static int setup_error(const char *what, const char *why) {
    PC_LOG_ERROR("boot", "setup error: %s: %s", what, why);
    fprintf(stderr, "pc_game: setup error: %s: %s\n", what, why);
    return 2;
}

/* --support-at: the stage objects' request for the SUPPORT screen (the game record's request byte set to 1) at a moment, once, in state 3 only */
static PcSupportAt support_at;
static const char *support_at_text; /* the moment as given */
static int have_support_at, support_at_done;

/* the frame bound is met: say so and end the program; exit 1 when a requested dump or the --support-at request was never reached (a recipe whose poke never ran must not look successful) */
static void on_frames_reached(void) {
    int failed = pc_frontend_missed_dumps(frontend) != 0;

    PC_LOG_INFO("boot", "frame limit reached: frames=%u pass=%u vblank=%u stage=%d", frame_limit,
                pc_hooks_frames_completed(), pc_clock_vblanks(), (int)Game_stage);
    printf("pc_game: frames %u reached\n", frame_limit);
    fflush(stdout);
    if (have_support_at && !support_at_done) {
        fprintf(stderr, "pc_game: --support-at %s: the run ended at pass %u\n", support_at_text, pc_hooks_frames_completed());
        fprintf(stderr, "pc_game: --support-at: the moment was not reached, so the request was never written and the SUPPORT screen was never entered\n");
        failed = 1;
    }
    exit(failed ? 1 : 0);
}

static int parse_count(const char *s, int *out) {
    char *end;
    long v = strtol(s, &end, 10);

    if (*s == 0 || *end != 0 || v < 0 || v >= PC_RAMHASH_MAX_CHECKPOINTS) {
        return -1;
    }
    *out = (int)v;
    return 0;
}

/* a checkpoint of the RAM now; -1 with a message when the file cannot be written */
static int take_checkpoint(PcRamhashKind kind, char *err, size_t err_size) {
    u32 window = *PS1_P(const u32, PS1_STAGE_WINDOW);

    return pc_ramhash_checkpoint(ramhash, kind, pc_clock_vblanks(), window, (int)Game_stage, err, err_size);
}

/* the program ends normally once the stop rule is met */
static void exit_if_done(void) {
    if (pc_ramhash_done(ramhash)) {
        printf("pc_game: ramhash: %d checkpoints written to %s\n", pc_ramhash_count(ramhash), pc_ramhash_path(ramhash));
        fflush(stdout);
        exit(0);
    }
}

/* a later checkpoint (the game is running): a failure is a runtime failure */
static void on_cd_finish(void) {
    char err[PC_CD_ERR_SIZE];

    PC_LOG_INFO("boot", "cd request finish: pass=%u vblank=%u stage=%d window=0x%08x", pc_hooks_frames_completed(),
                pc_clock_vblanks(), (int)Game_stage, *PS1_P(const u32, PS1_STAGE_WINDOW));
    if (take_checkpoint(PC_RAMHASH_CD_FINISH, err, sizeof(err)) != 0) {
        ps1_fatal("ramhash: %s", err);
    }
    exit_if_done();
}

static int trace_state;                  /* --trace-state */
static int trace_sound;                  /* --trace-sound */
static PcJevOptions jev;                 /* --jev-* */
static int have_jev;

/* --state-at: the game record's state and sub bytes (and the card screens' record) set at a moment, once; the run goes on */
static PcStateAt state_at;
static int have_state_at, state_at_done;
extern u8 D_800C1B10[];                  /* Game_work: byte 0 the state, byte 1 the sub-state */
extern u8 Card_screen_work[];                  /* the card screens' record */

/* --save-at: the game's save code, on the state of the moment. Up to PC_SAVE_MAX saves, each its own --save-at (the card then holds
 * several files), done in the order given: the next moment is looked at once the one before it has been saved. */
#define PC_SAVE_MAX 5
typedef struct {
    PcMoment moment;
    int index;                           /* the file: Save_file_names[index] */
    int stage;                           /* Game_stage for the save, -1 = the live one */
    int entry;                           /* D_800C1B61[0] for the save, -1 = the live one */
    int has_pos;                         /* --save-pos given: pos[] for the save, else the live position */
    s16 pos[4];                          /* x, y, z, angle */
    int car_stage, car_area;             /* --save-car: where the support car is parked in the save, -1 = the live bytes */
} PcSave;
static PcSave saves[PC_SAVE_MAX];
static int nsaves;                       /* --save-at count */
static int saves_done;                   /* saved so far */
extern u32 Save_file_names[];                 /* the PS1 addresses of the five save files' names */
extern u8 D_800C1B88[];                  /* Game_work +0x78..+0x7A: the support car is out, its stage, its area */
void Save_image_build(void);                /* the packer */
void Save_image_seal(void);                /* the checksums */
s32 Card_file_write(s32 slot, const char *name, void *buf, s32 n);

/* --save-car's value: "STAGE,AREA", two decimal integers 0..127; 0 and out[] filled, or -1 */
static int parse_save_car(const char *text, int out[2]) {
    const char *p = text;
    int k;

    for (k = 0; k < 2; k++) {
        char *end;
        long v;

        if (*p < '0' || *p > '9') {          /* a digit: strtol would skip blanks and take a sign */
            return -1;
        }
        v = strtol(p, &end, 10);
        if (v > 127 || *end != (k == 1 ? 0 : ',')) {
            return -1;
        }
        out[k] = (int)v;
        p = end;
        p++;                                 /* past the ',' (the option string) */
    }
    return 0;
}

/* --save-pos's value: "X,Y,Z,ANG", four decimal integers in the s16 range; 0 and out[] filled, or -1 */
static int parse_save_pos(const char *text, s16 out[4]) {
    const char *p = text;
    int k;

    for (k = 0; k < 4; k++) {
        char *end;
        long v;

        if (*p != '-' && (*p < '0' || *p > '9')) {   /* a sign or a digit: strtol would skip blanks and take '+' */
            return -1;
        }
        v = strtol(p, &end, 10);
        if (end == p || v < -32768 || v > 32767 || *end != (k == 3 ? 0 : ',')) {
            return -1;
        }
        out[k] = (s16)v;
        p = end + 1;
    }
    return 0;
}

static u8 save_image[0x1F00]; /* save_now's copy of the built image */

static void save_now(const PcPassEvent *ev) {
    const PcSave *sv = &saves[saves_done];
    const char *name = PS1_P(const char, Save_file_names[sv->index]);
    s8 live = Game_stage;
    s8 live_entry = D_800C1B61[0];
    PL_WORK *pl = (PL_WORK *)D_800B51B0;
    StgPos live_pos = pl->pos;
    s16 live_ang = pl->rot.y;
    u8 live_car[3];
    s32 r;

    memcpy(live_car, D_800C1B88, sizeof(live_car));

    if (sv->stage >= 0) {
        Game_stage = (s8)sv->stage;
    }
    if (sv->entry >= 0) {
        D_800C1B61[0] = (s8)sv->entry;
    }
    if (sv->has_pos) {
        pl->pos.x = sv->pos[0];
        pl->pos.y = sv->pos[1];
        pl->pos.z = sv->pos[2];
        pl->rot.y = sv->pos[3];
    }
    if (sv->car_stage >= 0) {
        D_800C1B88[0] = 1;
        D_800C1B88[1] = (u8)sv->car_stage;
        D_800C1B88[2] = (u8)sv->car_area;
    }
    Save_image_build();
    Save_image_seal();
    /* m7-pcplay21: the image is written from a copy. Card_file_write waits a VSync (Card_ready_check), and at a moment when a CD read is
     * still streaming (a stage load: a save no player can make) the ring is refilled before the write, which then saves sector data
     * with no "SC" header (the 60100 card of P22, whose Continue list read a garbage location label and crashed). */
    memcpy(save_image, Cd_sector_ring.bytes, sizeof(save_image));
    r = Card_file_write(0, name, save_image, sizeof(save_image));
    printf("pc_game: saved %s on card 1 at pass=%u cd=%u since=%u vblank=%u stage=%d window=0x%08x: result %d\n", name, ev->pass, ev->cd,
           ev->since, pc_clock_vblanks(), (int)Game_stage, *PS1_P(const u32, PS1_STAGE_WINDOW), (int)r);
    fflush(stdout);
    saves_done++;
    if (r != 0 || saves_done == nsaves) {
        exit(r == 0 ? 0 : 1);
    }
    Game_stage = live;                   /* the run goes on to the next save: the game's own stage, entry and position again */
    D_800C1B61[0] = live_entry;
    pl->pos = live_pos;
    pl->rot.y = live_ang;
    memcpy(D_800C1B88, live_car, sizeof(live_car));
}

static void state_at_now(const PcPassEvent *ev) {
    int zeroed = pc_state_at_apply(&state_at, D_800C1B10, Card_screen_work);

    state_at_done = 1;
    printf("pc_game: state-at state %u sub %u%s at pass=%u cd=%u since=%u vblank=%u stage=%d window=0x%08x\n", (unsigned)state_at.state,
           (unsigned)state_at.sub, zeroed ? " (screen record zeroed)" : "", ev->pass, ev->cd, ev->since, pc_clock_vblanks(), (int)Game_stage,
           *PS1_P(const u32, PS1_STAGE_WINDOW));
    fflush(stdout);
}

static void support_at_now(const PcPassEvent *ev) {
    char err[200];

    support_at_done = 1;
    if (pc_support_at_apply(D_800C1B10, err, sizeof(err)) != 0) {
        fprintf(stderr, "pc_game: setup error: %s at pass=%u cd=%u since=%u vblank=%u stage=%d window=0x%08x\n", err, ev->pass, ev->cd, ev->since,
                pc_clock_vblanks(), (int)Game_stage, *PS1_P(const u32, PS1_STAGE_WINDOW));
        fflush(stdout);
        exit(2);
    }
    printf("pc_game: support-at request %u (state %u sub %u) at pass=%u cd=%u since=%u vblank=%u stage=%d window=0x%08x\n",
           (unsigned)D_800C1B10[PC_SUPPORT_AT_REQUEST], (unsigned)D_800C1B10[0], (unsigned)D_800C1B10[1], ev->pass, ev->cd, ev->since, pc_clock_vblanks(),
           (int)Game_stage, *PS1_P(const u32, PS1_STAGE_WINDOW));
    fflush(stdout);
}

/* one line with the game's state words, for the press, release and state lines */
static void print_state(const char *what, const PcPassEvent *ev) {
    printf("pc_game: %s at pass=%u cd=%u since=%u vblank=%u stage=%d window=0x%08x\n", what, ev->pass, ev->cd, ev->since,
           pc_clock_vblanks(), (int)Game_stage, *PS1_P(const u32, PS1_STAGE_WINDOW));
    fflush(stdout);
}

/* --trace-state: record the museum quest's initial flags and each change at the loop top. */
static void trace_museum_flags(unsigned pass) {
    static u32 last = 0xFFFFFFFFu;
    int request = Sce_flag_test(0x36) != 0;
    int painter = Sce_flag_test(0x37) != 0;
    int lipstick = Sce_flag_test(0x549) != 0;
    int locked = Sce_flag_test(0x7E4) != 0;
    u32 flags = (u32)request | ((u32)painter << 1) | ((u32)lipstick << 2) | ((u32)locked << 3);

    if (flags != last) {
        printf("pc_game: museum flags pass=%u flag36=%d flag37=%d flag549=%d flag7e4=%d\n",
               pass, request, painter, lipstick, locked);
        last = flags;
    }
}

/* --trace-sound: the library's calls and the SPU's key events, one line each (the doc comment at the top) */
static void on_sound_call(PcSndFn fn, s32 a, s32 b, s32 c, s32 d) {
    printf("pc_game: snd call vblank=%u tick=%u in=%d %s %d %d %d %d\n", pc_clock_vblanks(), pc_snd_seq_now(), pc_snd_seq_in_tick(),
           pc_snd_name(fn), (int)a, (int)b, (int)c, (int)d);
}

static void on_sound_key(int on, u32 mask) {
    int v;

    printf("pc_game: snd key vblank=%u tick=%u in=%d %s mask=0x%06x\n", pc_clock_vblanks(), pc_snd_seq_now(), pc_snd_seq_in_tick(),
           on ? "on" : "off", (unsigned)mask);
    for (v = 0; on && v < PC_SPU_VOICES; v++) {
        PcSpuVoice p;

        if ((mask & (1u << v)) != 0 && pc_spu_voice_regs(v, &p) == 0) {
            printf("pc_game: snd voice vblank=%u tick=%u v=%d start=0x%05x pitch=0x%04x adsr1=0x%04x adsr2=0x%04x vl=0x%04x vr=0x%04x\n",
                   pc_clock_vblanks(), pc_snd_seq_now(), v, (unsigned)p.start, (unsigned)p.pitch, (unsigned)p.adsr1, (unsigned)p.adsr2,
                   (unsigned)p.vol_l, (unsigned)p.vol_r);
        }
    }
}

/* --trace-sound: the sequencer's events (pc_snd_seq_observe), for the loop rewinds. The observer runs before an event is applied, so the
 * CC99 30 that rewinds is seen before the count rises: its tick is kept, and the next event of that sequence prints the rewind. */
#define TRACE_ACC 32
#define TRACE_SEQ 32
static u32 trace_rewinds[TRACE_ACC][TRACE_SEQ], trace_loop_end[TRACE_ACC][TRACE_SEQ];

static void on_sound_event(int acc, int seq, u32 tick, u8 status, u8 a, u8 b) {
    u32 n;

    if (acc < 0 || acc >= TRACE_ACC || seq < 0 || seq >= TRACE_SEQ) {
        return;
    }
    n = pc_snd_seq_rewind_count(acc, seq);
    if (n > trace_rewinds[acc][seq]) {
        printf("pc_game: snd rewind vblank=%u tick=%u acc=%d seq=%d n=%u\n", pc_clock_vblanks(), (unsigned)trace_loop_end[acc][seq], acc,
               seq, (unsigned)n);
    }
    trace_rewinds[acc][seq] = n;         /* a new play starts again from 0 */
    if ((status >> 4) == 11 && a == 99 && b == 30) {
        trace_loop_end[acc][seq] = tick;
    }
}

/* the input observer, once per top of the frame loop, before the frontend's: the scripted presses and the state trace */
static void on_input_pass(const PcPassEvent *ev) {
    static s8 last_stage = 127;
    static u32 last_window = 0xFFFFFFFFu;
    static int last_area = -1, last_play = -1, last_input = -1;
    int changed = 0;
    u16 mask = 0;

    if (saves_done < nsaves && pc_moment_met(&saves[saves_done].moment, ev)) {
        save_now(ev);
    }
    if (have_state_at && !state_at_done && pc_moment_met(&state_at.moment, ev)) {
        state_at_now(ev);
    }
    if (have_support_at && !support_at_done && pc_moment_met(&support_at.moment, ev)) {
        support_at_now(ev);
    }

    pc_jev_top(ev);                      /* the Jev player's state line and reply: a press it asks for is fired by the step below */
    if (pc_pad_script_count() != 0) {
        mask = pc_pad_script_step(ev, &changed);
        int n = pc_pad_script_event_count(), j;

        for (j = 0; j < n; j++) {
            const PcPadScriptEvent *e = pc_pad_script_event(j);
            char what[160];

            snprintf(what, sizeof(what), "press %d %s %s %s", e->index, e->moment, e->buttons, e->released ? "up" : "down");
            print_state(what, ev);
        }
        if (pc_jev_recording()) {
            pc_jev_script_mask(mask);    /* the recorder's pad source ORs it with the window's keys */
        }
        if (pc_pad_phase_active()) {
            pc_pad_phase_step(ev->pass, mask);
            if (changed) {
                char what[40];

                snprintf(what, sizeof(what), "pad mask 0x%04x (%s)", (unsigned)mask, mask != 0 ? "press" : "release");
                print_state(what, ev);
            }
        } else if (changed) {
            char what[40];

            pc_pad_set_mask(mask);
            snprintf(what, sizeof(what), "pad mask 0x%04x (%s)", (unsigned)mask, mask != 0 ? "press" : "release");
            print_state(what, ev);
        }
    }
    if (trace_state) {
        static int last_main = -1, last_step = -1, last_playing = -1;
        u32 window = *PS1_P(const u32, PS1_STAGE_WINDOW);
        int playing = pc_snd_seq_playing(0, 0);
        int area = (u8)D_800C1B61[0];
        const PL_WORK *pl = (const PL_WORK *)D_800B51B0;
        int play = D_800C1B10[0] == 3 && D_800C4C48[0] == 0 &&
                   (pl->f00 & pl->f06 & 1) && pl->life > 0;
        int input = play && (mask & (PC_PAD_UP | PC_PAD_DOWN | PC_PAD_LEFT | PC_PAD_RIGHT |
                                    PC_PAD_CROSS | PC_PAD_CIRCLE | PC_PAD_SQUARE | PC_PAD_TRIANGLE |
                                    PC_PAD_L1 | PC_PAD_R1 | PC_PAD_L2 | PC_PAD_R2)) != 0;

        if (Game_stage != last_stage || window != last_window ||
            area != last_area || play != last_play || input != last_input) {
            printf("pc_game: stage visit pass=%u stage=%d win=%u area=%d play=%d input=%d\n",
                   ev->pass, (int)Game_stage, window, area, play, input);
            last_area = area;
            last_play = play;
            last_input = input;
        }
        if (Game_stage != last_stage || window != last_window) {
            last_stage = Game_stage;
            last_window = window;
            print_state("state", ev);
        }
        if (D_800C1B10[0] != last_main || D_800C1B10[1] != last_step) {
            char what[40];

            last_main = D_800C1B10[0];
            last_step = D_800C1B10[1];
            snprintf(what, sizeof(what), "main state %d step %d", last_main, last_step);
            print_state(what, ev);
        }
        if (playing != last_playing) {   /* what SsIsEos(0, 0) answers: 1 while sequence 0 of access 0 plays */
            char what[40];

            last_playing = playing;
            snprintf(what, sizeof(what), "seq 0/0 playing %d", playing);
            print_state(what, ev);
        }
        trace_museum_flags(ev->pass);
    }
}

/* the --card* options of one slot */
typedef struct {
    const char *path;                    /* --cardN PATH */
    int none;                            /* --no-cardN */
    int scratch;                         /* --cardN-scratch */
} CardOpt;

/* the slot's card, looked at only (nothing is created or locked): 0, or -1 with a message */
static int plan_card(uint32_t slot, const CardOpt *o, int is_default, char *err, size_t err_size) {
    char dflt[PATH_MAX];
    const char *path = o->path;

    if (o->none || (path == NULL && !is_default)) {
        return 0;
    }
    if (path == NULL) {
        /* card 1's default file; a scratch card with no home to look in is a blank one */
        if (pc_cardhost_default_path(dflt, sizeof(dflt), err, err_size) != 0) {
            if (!o->scratch) {
                return -1;
            }
        } else {
            path = dflt;
        }
    }
    return pc_cardhost_plan(slot, path, o->scratch, err, err_size);
}

/* The cards' file names (as the cards' directories are now) joined to the run's own results in `avoid` (the RAM writer's, then the WAV's, its
 * last `nwav` names), and every output of the run checked against them: no output may be a file of a memory card, and the picture destinations
 * are checked together with them. Returns the count of names in `avoid`, or -1 after reporting a setup error. */
static int check_outputs(const PcFrontendOptions *fe_opts, const PcOutName *ram_names, int nram_names, int nwav, PcOutName *avoid,
                         char *err, size_t err_size) {
    int navoid = nram_names + pc_cardhost_reserved(avoid + nram_names, PC_CARDHOST_NAMES), k;

    for (k = 0; k < nram_names; k++) {
        if (pc_out_name_listed(ram_names[k].path, ram_names[k].real, avoid + nram_names, navoid - nram_names)) {
            setup_error(k < nram_names - nwav ? "--ramhash/--ramlines" : "--audio-wav",
                        "an output of the run is a file of a memory card (its image, temporary file or lock)");
            return -1;
        }
    }
    if (pc_frontend_check(fe_opts, PC_DATA_ROOT, avoid, navoid, err, err_size) != 0) {
        setup_error("the picture", err);
        return -1;
    }
    return navoid;
}

#ifdef PC_GAME_LAUNCHER
/* --install-desktop / --uninstall-desktop: the app menu entry and icons, then exit (no disc, settings or window) */
static int desktop_command(int install) {
#ifdef _WIN32
    (void)install;
    printf("pc_game: not needed on Windows\n");
    return 0;
#elif defined(__APPLE__)
    (void)install;
    fprintf(stderr, "pc_game: --install-desktop/--uninstall-desktop is Linux-only (macOS has no XDG desktop entry)\n");
    return 2;
#else
    char err[512];

    if ((install ? pc_desktop_install(err, sizeof(err)) : pc_desktop_uninstall(err, sizeof(err))) != 0) {
        fprintf(stderr, "pc_game: %s: %s\n", install ? "--install-desktop" : "--uninstall-desktop", err);
        return 1;
    }
    return 0;
#endif
}
#endif


#ifdef PC_IOS
/* iOS has no command line: synthesize the player arguments instead of desktop CLI args (issues #25, #27). Before
 * this, pc_ios_first_run() handles the UIKit onboarding/import screen and saves the imported disc path in
 * config.ini when no explicit override is present (MML_IOS_DISC/MML_IOS_CUE, headless, or --cue/--chd in
 * MML_IOS_ARGS all bypass it). Without an override the player's config.ini disc now applies unchanged (relative
 * disc=import/current/... paths resolve beside config.ini); the old Documents/MML.cue fallback scan remains only for
 * the headless smoke and tests. MML_IOS_HEADLESS=1 runs the headless smoke path, MML_IOS_FRAMES=N bounds it,
 * MML_IOS_ARGS adds extra arguments (space separated), MML_IOS_IMPORT_SOURCE is the test hook that runs the import
 * backend on a colon-separated .chd/.bin or .cue:.bin path list (inside the app container). MML_IOS_PRESENTER /
 * MML_IOS_GPU_RENDERER default to metal so the product exercises the Metal presenter and R1 renderer. */
static char *ios_arg_copy(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p != NULL) {
        memcpy(p, s, n);
    }
    return p;
}

static char **ios_build_argv(int *argc_out) {
    static char *args[128];
    char extra_copy[1024];
    char doc_cue[PATH_MAX], doc_chd[PATH_MAX];
    const char *headless = getenv("MML_IOS_HEADLESS");
    const char *frames = getenv("MML_IOS_FRAMES");
    const char *disc = getenv("MML_IOS_DISC");
    const char *extra = getenv("MML_IOS_ARGS");
    int headless_on = headless != NULL && strcmp(headless, "1") == 0;
    int n = 0, extra_has_disc = 0, i;
    char *save = NULL;

#define IOS_ADD_ARG(value) do { \
        if (n < (int)(sizeof(args) / sizeof(args[0])) - 1 && (value) != NULL) { \
            char *copy = ios_arg_copy(value); \
            if (copy != NULL) args[n++] = copy; \
        } \
    } while (0)

    IOS_ADD_ARG("pc_game");
    IOS_ADD_ARG("--play");
    if (headless_on) {
        IOS_ADD_ARG("--headless");
        IOS_ADD_ARG("--no-audio");
    } else {
        const char *presenter = getenv("MML_IOS_PRESENTER");
        const char *gpu = getenv("MML_IOS_GPU_RENDERER");
        const char *upscaler = getenv("MML_IOS_UPSCALER");
        const char *quality = getenv("MML_IOS_UPSCALE_QUALITY");
        const char *scale = getenv("MML_IOS_SCALE");
        if (presenter == NULL || presenter[0] == 0) presenter = "metal";
        if (gpu == NULL || gpu[0] == 0) gpu = "metal";
        if (strcmp(presenter, "none") != 0) {
            IOS_ADD_ARG("--presenter");
            IOS_ADD_ARG(presenter);
        }
        if (strcmp(gpu, "none") != 0) {
            IOS_ADD_ARG("--gpu-renderer");
            IOS_ADD_ARG(gpu);
        }
        if (upscaler != NULL && upscaler[0] != 0) {
            IOS_ADD_ARG("--upscaler");
            IOS_ADD_ARG(upscaler);
        }
        if (quality != NULL && quality[0] != 0) {
            IOS_ADD_ARG("--upscale-quality");
            IOS_ADD_ARG(quality);
        }
        if (scale != NULL && scale[0] != 0) {
            IOS_ADD_ARG("--scale");
            IOS_ADD_ARG(scale);
        }
    }
    if (extra != NULL && extra[0] != 0 && strlen(extra) < sizeof(extra_copy)) {
        char *tok;
        memcpy(extra_copy, extra, strlen(extra) + 1);
        for (i = 0, tok = strtok_r(extra_copy, " \t", &save); tok != NULL; i++, tok = strtok_r(NULL, " \t", &save)) {
            if (strcmp(tok, "--cue") == 0 || strcmp(tok, "--chd") == 0) {
                extra_has_disc = 1;
            }
        }
    }
    if (!extra_has_disc) {
        if (disc != NULL && disc[0] != 0) {
            /* explicit path */
        } else if ((disc = getenv("MML_IOS_CUE")) == NULL || disc[0] == 0) {
            disc = NULL;
            /* Normal launches use the imported disc in config.ini (pc_ios_first_run validated/imported it); the old
             * Documents/MML.cue spike locations stay as a headless-smoke fallback only. XDG and host paths are never
             * consulted on iOS. */
            if (headless_on) {
                PcUserPaths paths;
                char perr[256];

                if (pc_user_paths_for(PC_USER_PLATFORM_IOS, &paths, perr, sizeof(perr)) == 0) {
                    const char *dirs[3];
                    int d;

                    dirs[0] = paths.documents;
                    dirs[1] = paths.data;
                    dirs[2] = paths.app_support;
                    for (d = 0; d < 3 && disc == NULL; d++) {
                        snprintf(doc_cue, sizeof(doc_cue), "%s/MML.cue", dirs[d]);
                        snprintf(doc_chd, sizeof(doc_chd), "%s/MML.chd", dirs[d]);
                        if (access(doc_cue, R_OK) == 0) {
                            disc = doc_cue;
                        } else if (access(doc_chd, R_OK) == 0) {
                            disc = doc_chd;
                        }
                    }
                }
            }
        }
        if (disc != NULL && disc[0] != 0) {
            size_t len = strlen(disc);
            int is_chd = len >= 4 && strcmp(disc + len - 4, ".chd") == 0;
            IOS_ADD_ARG(is_chd ? "--chd" : "--cue");
            IOS_ADD_ARG(disc);
        }
    }
    if (frames != NULL && frames[0] != 0) {
        IOS_ADD_ARG("--frames");
        IOS_ADD_ARG(frames);
    }
    if (extra != NULL && extra[0] != 0 && strlen(extra) < sizeof(extra_copy)) {
        char *tok;
        memcpy(extra_copy, extra, strlen(extra) + 1);
        save = NULL;
        for (tok = strtok_r(extra_copy, " \t", &save); tok != NULL; tok = strtok_r(NULL, " \t", &save)) {
            IOS_ADD_ARG(tok);
        }
    }
    if (getenv("MML_IOS_CARD1") != NULL && getenv("MML_IOS_CARD1")[0] != 0) {
        IOS_ADD_ARG("--card1");
        IOS_ADD_ARG(getenv("MML_IOS_CARD1"));
        if (getenv("MML_IOS_CARD1_SCRATCH") != NULL && strcmp(getenv("MML_IOS_CARD1_SCRATCH"), "1") == 0) {
            IOS_ADD_ARG("--card1-scratch");
        }
    }
    fprintf(stderr, "pc_game: ios args:");
    for (i = 0; i < n; i++) {
        fprintf(stderr, " %s", args[i]);
    }
    fprintf(stderr, "\n");
#undef IOS_ADD_ARG
    *argc_out = n;
    return args;
}
#endif

int main(int argc, char **argv) {
#ifdef PC_IOS
    {
        int ios_argc = 0;
        char **ios_argv;
        PcUserPaths ios_paths;
        char ios_err[256];

        (void)pc_ios_runtime_init();
        pc_log_init();
        if (pc_user_paths_for(PC_USER_PLATFORM_IOS, &ios_paths, ios_err, sizeof(ios_err)) != 0) {
            fprintf(stderr, "pc_game: ios paths: %s\n", ios_err);
            return 1;
        }
        if (pc_ios_log_tee_start(ios_paths.data) == 0 && pc_ios_log_tee_path() != NULL) {
            fprintf(stderr, "pc_game: ios log: %s\n", pc_ios_log_tee_path());
        }
        PC_LOG_INFO("boot", "ios sandbox config=%s data=%s card1=%s documents=%s app_support=%s log=%s",
                    ios_paths.config, ios_paths.data, ios_paths.card1, ios_paths.documents, ios_paths.app_support,
                    pc_ios_log_tee_path() != NULL ? pc_ios_log_tee_path() : "(console only)");
        if (pc_ios_first_run(ios_paths.config, ios_paths.documents) != 0) {
            fprintf(stderr, "pc_game: ios disc import: cannot start without a valid disc image\n");
            return 2;
        }
        ios_argv = ios_build_argv(&ios_argc);
        if (ios_argc > 0) {
            int ai;
            char argbuf[1024] = "";
            size_t used = 0;
            for (ai = 0; ai < ios_argc; ai++) {
                int wrote = snprintf(argbuf + used, sizeof(argbuf) - used, "%s%s", ai ? " " : "", ios_argv[ai]);
                if (wrote < 0 || (size_t)wrote >= sizeof(argbuf) - used) break;
                used += (size_t)wrote;
            }
            PC_LOG_INFO("boot", "ios args (%d): %s", ios_argc, argbuf);
            argc = ios_argc;
            argv = ios_argv;
        }
    }
#endif
#ifndef PC_IOS
    pc_log_init();
#endif
#ifdef PC_GAME_LAUNCHER
    if (argc == 2 && (strcmp(argv[1], "--install-desktop") == 0 || strcmp(argv[1], "--uninstall-desktop") == 0)) {
        return desktop_command(strcmp(argv[1], "--install-desktop") == 0);
    }
#endif
#ifdef _WIN32
    /* Resolve before defaults or any output option is processed. Explicit --data-root overrides
     * the portable layout (the directory containing this executable); cwd is irrelevant. */
    int root_seen = 0;
    for (int a = 1; a < argc; a++) {
        if (strcmp(argv[a], "--data-root") == 0) {
            if (root_seen++ || a + 1 == argc || pc_win_set_data_root(argv[++a]) != 0) {
                return usage("--data-root needs one existing directory");
            }
        }
    }
    if (PC_DATA_ROOT == NULL ||
        snprintf(win_default_cue, sizeof(win_default_cue), "%s/disks/us/MML.cue", PC_DATA_ROOT) >= (int)sizeof(win_default_cue) ||
        snprintf(win_default_chd, sizeof(win_default_chd), "%s/disks/us/MEGAMAN_LEGENDS.chd", PC_DATA_ROOT) >= (int)sizeof(win_default_chd)) {
        return setup_error("data root", "cannot resolve the executable's directory");
    }
    printf("pc_game: data root: %s\n", PC_DATA_ROOT);
#endif
    const char *cue = DEFAULT_CUE, *want_sha = NULL, *ramhash_file = NULL, *ramlines_file = NULL, *rammask_file = NULL, *ramowned_file = NULL;
    int checkpoints = 0, margin = 1, i, disc_option = 0;
    char err[512];                  /* room for two long paths in a message of the output checks */
    const char *save_card = NULL;   /* --save-card: the generator's card, a plain name in build/pc/cards/ */
    const char *save_card_from = NULL; /* --save-card-from: the card --save-card starts as (a copy; Continue reads it), else blank */
    int save_stage_text[PC_SAVE_MAX], nsave_stages = 0;      /* the --save-stage values, in order */
    int save_entry_text[PC_SAVE_MAX], nsave_entries = 0;     /* the --save-entry values, in order */
    s16 save_pos_text[PC_SAVE_MAX][4];                       /* the --save-pos values, in order */
    int nsave_poses = 0;
    int save_car_text[PC_SAVE_MAX][2], nsave_cars = 0;       /* the --save-car values, in order */
    PcOutName ram_names[PC_RAMHASH_NAMES + 1];                  /* the RAM writer's results, then the WAV's name */
    PcOutName avoid[PC_RAMHASH_NAMES + 1 + PC_CARDHOST_NAMES];  /* those, then the cards' files: no output may be one */
    int nram_names = 0, navoid, nwav = 0;
    const char *audio_wav = NULL;   /* --audio-wav FILE */
    const char *pad_phase_trace = NULL; /* --pad-phase-trace FILE (opt-in Redux pad-sample boundary, off by default) */
    int no_audio = 0;               /* --no-audio: no device with --window; without --audio-wav, the null sink */
    u32 audio_target = 0;           /* --audio-latency MS as frames, 0 = the default (audio.h) */
    float audio_gain = 1.0f;
    PcExeLoad exe;
    PcFrontendOptions fe_opts;
    PcUserPaths user_paths;
    PcUserConfig user_config;
    int player = argc == 1, headless = 0, config_created = 0;

#ifdef PC_GAME_LAUNCHER
    PcLauncherRequest launcher_request = PC_LAUNCHER_AUTO;
#endif
    CardOpt card[2] = {{NULL, 0, 0}, {NULL, 0, 0}};

#if defined(PC_RELEASE) && !defined(_WIN32)
    if (dev_root_init(err, sizeof(err)) != 0) {
        return setup_error("start-up", err);
    }
#endif
    pc_frontend_options_init(&fe_opts);

    /* --cd-timing: cpu by default since 2026-11-11 (the user's decision; m7-cdflip1): the CPU-time model on and no Seek bit, as on Redux.
     * `--cd-timing off` gives the earlier default back (no CPU time, psx-spx's Seek bit) for comparisons. */
    pc_cpu_time_enable(1);
    pc_cd_set_seek_bit(0);
    /* The stage set-up charge (cpu_time.h, m7-cdphase1): on by default since 2026-12-01 (m7-cdcharge5: the charged release chain 373/373,
     * the user's CC2-Q1 (b) and CC4-Q1 (a)); `--no-stage-setup-charge` gives the pre-2026-12-01 default back for comparisons. */
    pc_cpu_setup_charge_enable(1);

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--play") == 0) {
            player = 1;
#ifdef PC_GAME_LAUNCHER
        } else if (strcmp(argv[i], "--launcher") == 0 || strcmp(argv[i], "--no-launcher") == 0) {
            if (launcher_request != PC_LAUNCHER_AUTO) {
                return usage("give only one --launcher or --no-launcher");
            }
            launcher_request = strcmp(argv[i], "--launcher") == 0 ? PC_LAUNCHER_FORCE : PC_LAUNCHER_BYPASS;
            if (launcher_request == PC_LAUNCHER_FORCE || argc == 2) {
                player = 1;
            }
#endif
#ifdef _WIN32
        } else if (strcmp(argv[i], "--data-root") == 0 && i + 1 < argc) {
            i++; /* validated before defaults were constructed */
#endif
        } else if (strcmp(argv[i], "--headless") == 0) {
            headless = 1;
        } else if (strcmp(argv[i], "--fullscreen") == 0) {
            fe_opts.fullscreen = 1;
        } else if (strcmp(argv[i], "--presenter") == 0 && i + 1 < argc) {
            if (pc_frontend_set_presenter(&fe_opts, argv[++i], err, sizeof(err)) != 0) {
                return usage(err);
            }
        } else if (strcmp(argv[i], "--gpu-renderer") == 0 && i + 1 < argc) {
            if (pc_frontend_set_gpu_renderer(&fe_opts, argv[++i], err, sizeof(err)) != 0) {
                return usage(err);
            }
        } else if (strcmp(argv[i], "--gpu-scale") == 0 && i + 1 < argc) {
            if (pc_frontend_set_gpu_scale(&fe_opts, argv[++i], err, sizeof(err)) != 0) {
                return usage(err);
            }
        } else if (strcmp(argv[i], "--upscaler") == 0 && i + 1 < argc) {
            if (pc_frontend_set_upscaler(&fe_opts, argv[++i], err, sizeof(err)) != 0) {
                return usage(err);
            }
        } else if ((strcmp(argv[i], "--upscale-quality") == 0 || strcmp(argv[i], "--upscaler-quality") == 0) &&
                   i + 1 < argc) {
            if (pc_frontend_set_upscale_quality(&fe_opts, argv[++i], err, sizeof(err)) != 0) {
                return usage(err);
            }
        } else if (strcmp(argv[i], "--fix-flicker") == 0 && i + 1 < argc) {
            if (pc_frontend_set_fix_flicker(&fe_opts, argv[++i], err, sizeof(err)) != 0) {
                return usage(err);
            }
        } else if ((strcmp(argv[i], "--cue") == 0 || strcmp(argv[i], "--chd") == 0) && i + 1 < argc) {
            if (disc_option) {
                return usage("give only one --cue or --chd");
            }
            disc_option = 1;
            cue = argv[++i];
        } else if (strcmp(argv[i], "--exe-sha1") == 0 && i + 1 < argc) {
            want_sha = argv[++i];
            if (strlen(want_sha) != 40) {
                return usage("--exe-sha1 is not 40 hex digits");
            }
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            if (pc_hooks_parse_frames(argv[++i], &frame_limit) != 0) {
                return usage("--frames is not a count of at least 1");
            }
        } else if (strcmp(argv[i], "--ramhash") == 0 && i + 1 < argc) {
            ramhash_file = argv[++i];
        } else if (strcmp(argv[i], "--ramlines") == 0 && i + 1 < argc) {
            ramlines_file = argv[++i];
        } else if (strcmp(argv[i], "--rammask") == 0 && i + 1 < argc) {
            rammask_file = argv[++i];
        } else if (strcmp(argv[i], "--ramowned") == 0 && i + 1 < argc) {
            ramowned_file = argv[++i];
        } else if (strcmp(argv[i], "--checkpoints") == 0 && i + 1 < argc) {
            if (parse_count(argv[++i], &checkpoints) != 0) {
                return usage("--checkpoints is not a count");
            }
        } else if (strcmp(argv[i], "--margin") == 0 && i + 1 < argc) {
            if (parse_count(argv[++i], &margin) != 0) {
                return usage("--margin is not a count");
            }
        } else if (strcmp(argv[i], "--window") == 0) {
            fe_opts.window = 1;
        } else if (strcmp(argv[i], "--perf-log") == 0 && i + 1 < argc) {
            if (fe_opts.perf_file != NULL) return usage("--perf-log given twice");
            fe_opts.perf_file = argv[++i];
        } else if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc) {
            if (pc_frontend_set_scale(&fe_opts, argv[++i], err, sizeof(err)) != 0) {
                return usage(err);
            }
        } else if (strcmp(argv[i], "--dump-frame") == 0 && i + 2 < argc) {
            if (pc_frontend_add_dump(&fe_opts, argv[i + 1], argv[i + 2], err, sizeof(err)) != 0) {
                return usage(err);
            }
            i += 2;
        } else if (strcmp(argv[i], "--exit-after-dumps") == 0) {
            fe_opts.exit_after_dumps = 1;
        } else if (strcmp(argv[i], "--dump-at") == 0 && i + 2 < argc) {
            if (pc_frontend_add_moment(&fe_opts, argv[i + 1], argv[i + 2], err, sizeof(err)) != 0) {
                return usage(err);
            }
            i += 2;
        } else if (strcmp(argv[i], "--dump-gpu-at") == 0 && i + 2 < argc) {
            if (pc_frontend_add_gpu_moment(&fe_opts, argv[i + 1], argv[i + 2], err, sizeof(err)) != 0) {
                return usage(err);
            }
            i += 2;
        } else if (strcmp(argv[i], "--press") == 0 && i + 2 < argc) {
            if (pc_pad_script_add(argv[i + 1], argv[i + 2], err, sizeof(err)) != 0) {
                return usage(err);
            }
            i += 2;
        } else if (strcmp(argv[i], "--press-file") == 0 && i + 1 < argc) {
            if (pc_pad_script_add_file(argv[i + 1], err, sizeof(err)) < 0) {
                return usage(err);
            }
            i += 1;
        } else if (strcmp(argv[i], "--pad-phase-trace") == 0 && i + 1 < argc) {
            if (pad_phase_trace != NULL) {
                return usage("--pad-phase-trace given twice");
            }
            pad_phase_trace = argv[++i];
        } else if (strcmp(argv[i], "--trace-state") == 0) {
            trace_state = 1;
        } else if (strcmp(argv[i], "--trace-sound") == 0) {
            trace_sound = 1;
        } else if (strcmp(argv[i], "--spu-snaps") == 0 && i + 2 < argc) {
            if (pc_spu_snap_parse(argv[i + 1], err, sizeof(err)) != 0) {
                return usage(err);
            }
            if (pc_spu_snap_dir(PC_DATA_ROOT, argv[i + 2], err, sizeof(err)) != 0) {
                return setup_error("--spu-snaps", err);
            }
            i += 2;
        } else if (strcmp(argv[i], "--audio-wav") == 0 && i + 1 < argc) {
            audio_wav = argv[++i];
        } else if (strcmp(argv[i], "--no-audio") == 0) {
            no_audio = 1;
        } else if (strcmp(argv[i], "--cd-timing") == 0 && i + 1 < argc) {
            /* m7-cdlag3: the CPU-time model (src/pc/runtime/cpu_time.h) and Redux's CD status; cpu is the default (above), off the pre-2026-11-11 one */
            const char *mode = argv[++i];
            int cpu;

            if (strcmp(mode, "cpu") == 0) {
                cpu = 1;
            } else if (strcmp(mode, "off") == 0) {
                cpu = 0;
            } else {
                return usage("--cd-timing is not off or cpu");
            }
            pc_cpu_time_enable(cpu);
            pc_cd_set_seek_bit(!cpu);
            if (!cpu) {
                printf("pc_game: cd timing: off (no CPU-time charges, Seek bit shown; the pre-2026-11-11 default, m7-cdflip1)\n");
            }
        } else if (strcmp(argv[i], "--stage-setup-charge") == 0) {
            /* the default since 2026-12-01 (m7-cdcharge5; opt-in from m7-cdcharge1): kept so explicit callers and older scripts run */
            pc_cpu_setup_charge_enable(1);
        } else if (strcmp(argv[i], "--no-stage-setup-charge") == 0) {
            /* m7-cdcharge5: the stage set-up takes no modelled time, the pre-2026-12-01 default (for comparisons and the uncharged routes) */
            pc_cpu_setup_charge_enable(0);
            printf("pc_game: stage set-up charge: off (the pre-2026-12-01 default, m7-cdcharge5)\n");
        } else if (strcmp(argv[i], "--audio-latency") == 0 && i + 1 < argc) {
            /* D9 S17: the device side's trough target in ms (audio.h) */
            const char *t = argv[++i];
            unsigned long ms = 0;

            for (; *t >= '0' && *t <= '9' && ms <= PC_AUDIO_LATENCY_MS_MAX; t++) {
                ms = ms * 10u + (unsigned long)(*t - '0');
            }
            if (*t != 0 || t == argv[i] || ms < PC_AUDIO_LATENCY_MS_MIN || ms > PC_AUDIO_LATENCY_MS_MAX) {
                return usage("--audio-latency is not a count of ms in 20..180");
            }
            audio_target = (u32)(ms * 441u / 10u);
        } else if (strcmp(argv[i], "--test-late") == 0 && i + 1 < argc) {
            if (pc_frontend_add_late(&fe_opts, argv[++i], err, sizeof(err)) != 0) {
                return usage(err);
            }
        } else if (strncmp(argv[i], "--jev-", 6) == 0) {
            /* the Jev player's options (jev_link.h); a count is digits only, 0..2147483647 */
            const char *name = argv[i] + 6;
            char *end;
            unsigned long long v = 0;
            u32 *dst = NULL;

            if (!have_jev) {
                pc_jev_options_init(&jev);
                have_jev = 1;
            }
            if (strcmp(name, "log") == 0 && i + 1 < argc) {
                jev.log = argv[++i];
            } else if (strcmp(name, "record") == 0) {
                jev.record = 1;
            } else if (strcmp(name, "foe") == 0) {
                jev.foe = 1;
            } else if (strcmp(name, "ramdump") == 0 && i + 1 < argc) {
                /* m7-replaydiv1: ps1ram at the listed passes, `P` or `A-B`, comma-separated (jev_link.h) */
                const char *t = argv[++i];

                do {
                    unsigned long long a = strtoull(t, &end, 10), b = a;

                    if (*t < '0' || *t > '9' || end == t) {
                        return usage("--jev-ramdump is not a list of passes P or ranges A-B (comma-separated, at most 64)");
                    }
                    if (*end == '-') {
                        t = end;
                        t++;
                        b = strtoull(t, &end, 10);
                        if (*t < '0' || *t > '9' || end == t) {
                            return usage("--jev-ramdump is not a list of passes P or ranges A-B (comma-separated, at most 64)");
                        }
                    }
                    if (a == 0 || b < a || b > 0x7FFFFFFFull || (*end != 0 && *end != ',') || jev.ram_n == JEV_RAMDUMP_MAX) {
                        return usage("--jev-ramdump is not a list of passes P or ranges A-B (1 <= A <= B, comma-separated, at most 64)");
                    }
                    jev.ram_from[jev.ram_n] = (u32)a;
                    jev.ram_to[jev.ram_n++] = (u32)b;
                    t = end;
                    if (*t == ',') {
                        t++;
                    }
                } while (*end == ',');
            } else if (strcmp(name, "recs") == 0) {
                jev.recs = 1;               /* m7-segroute60: every pool record on the state line (jev_link.h) */
            } else if (strcmp(name, "foe-sel") == 0 && i + 1 < argc) {
                /* m7-pcplay11: the foe from the pool D_8009F108 by selector (jev_foe.h): "0x1C" or "0x1C,0x1A" */
                const char *t = argv[++i];

                do {
                    v = strtoull(t, &end, 0);
                    if (*t < '0' || *t > '9' || end == t || v > 255 || (*end != 0 && *end != ',')) {
                        return usage("--jev-foe-sel is not a list of selectors 0..255 (comma-separated, decimal or 0x hex)");
                    }
                    jev.foe_sel[v >> 5] |= 1u << (v & 31);
                    t = end;
                    if (*t == ',') {
                        t++;
                    }
                } while (*end == ',');
                jev.foe_records = 1;
            } else if (strcmp(name, "wrec") == 0 && i + 1 < argc) {
                /* m7-uptown2: stage window records on the state line, `G:R[,G:R...]` (group 0..3, record 0..0x7FF) */
                const char *t = argv[++i];

                do {
                    unsigned long long g = strtoull(t, &end, 0), r;

                    if (*t < '0' || *t > '9' || end == t || g > 3 || *end != ':') {
                        return usage("--jev-wrec is not a list of GROUP:RECORD (group 0..3, record 0..0x7FF)");
                    }
                    t = end;
                    t++;
                    r = strtoull(t, &end, 0);
                    if (*t < '0' || *t > '9' || end == t || r > 0x7FF || (*end != 0 && *end != ',') || jev.wrec_n == JEV_WREC_MAX) {
                        return usage("--jev-wrec is not a list of GROUP:RECORD (group 0..3, record 0..0x7FF, at most 8)");
                    }
                    jev.wrec[jev.wrec_n++] = (u16)(g << 11 | r);
                    t = end;
                    if (*t == ',') {
                        t++;
                    }
                } while (*end == ',');
            } else if (strcmp(name, "synth") == 0 && i + 1 < argc) {
                jev.synth = argv[++i];
            } else if (strcmp(name, "live") == 0 && i + 2 < argc) {
                jev.state_fifo = argv[i + 1];
                jev.action_fifo = argv[i + 2];
                i += 2;
            } else if (i + 1 < argc && (strcmp(name, "from") == 0 || strcmp(name, "step") == 0 || strcmp(name, "end-pass") == 0 ||
                                        strcmp(name, "wait") == 0)) {
                dst = strcmp(name, "from") == 0 ? &jev.from : strcmp(name, "step") == 0 ? &jev.step : strcmp(name, "wait") == 0 ? &jev.wait_s : &jev.end_pass;
                v = strtoull(argv[i + 1], &end, 10);
                if (*argv[i + 1] < '0' || *argv[i + 1] > '9' || *end != 0 || v > 2147483647ULL) {
                    return usage("--jev-from/-step/-end-pass/-wait is not a count (digits, at most 2147483647)");
                }
                *dst = (u32)v;
                i += 1;
            } else {
                return usage("unknown or incomplete argument");
            }
        } else if (strcmp(argv[i], "--card1") == 0 && i + 1 < argc) {
            card[0].path = argv[++i];
        } else if (strcmp(argv[i], "--card2") == 0 && i + 1 < argc) {
            card[1].path = argv[++i];
        } else if (strcmp(argv[i], "--no-card1") == 0) {
            card[0].none = 1;
        } else if (strcmp(argv[i], "--no-card2") == 0) {
            card[1].none = 1;
        } else if (strcmp(argv[i], "--card1-scratch") == 0) {
            card[0].scratch = 1;
        } else if (strcmp(argv[i], "--card2-scratch") == 0) {
            card[1].scratch = 1;
        } else if (strcmp(argv[i], "--save-at") == 0 && i + 2 < argc) {
            char *end;
            long idx = strtol(argv[i + 2], &end, 10);
            int k;

            if (nsaves == PC_SAVE_MAX) {
                return usage("--save-at at most 5 times (one per save file)");
            }
            if (pc_moment_parse(argv[i + 1], &saves[nsaves].moment, err, sizeof(err)) != 0) {
                return usage(err);
            }
            if (*argv[i + 2] == 0 || *end != 0 || idx < 0 || idx > 4) {
                return usage("--save-at INDEX is not 0..4");
            }
            for (k = 0; k < nsaves; k++) {
                if (saves[k].index == (int)idx) {
                    return usage("--save-at INDEX twice: each save is its own file");
                }
            }
            saves[nsaves].index = (int)idx;
            saves[nsaves].stage = -1;
            saves[nsaves].entry = -1;
            saves[nsaves].has_pos = 0;
            saves[nsaves].car_stage = -1;
            saves[nsaves].car_area = -1;
            nsaves++;
            i += 2;
        } else if (strcmp(argv[i], "--save-card") == 0 && i + 1 < argc) {
            save_card = argv[++i];
        } else if (strcmp(argv[i], "--save-card-from") == 0 && i + 1 < argc) {
            save_card_from = argv[++i];
        } else if (strcmp(argv[i], "--save-stage") == 0 && i + 1 < argc) {
            char *end;
            long n = strtol(argv[i + 1], &end, 10);

            if (*argv[i + 1] == 0 || *end != 0 || n < 0 || n > 127) {
                return usage("--save-stage is not 0..127");
            }
            if (nsave_stages == PC_SAVE_MAX) {
                return usage("--save-stage at most 5 times");
            }
            save_stage_text[nsave_stages++] = (int)n;
            i += 1;
        } else if (strcmp(argv[i], "--save-entry") == 0 && i + 1 < argc) {
            char *end;
            long n = strtol(argv[i + 1], &end, 10);

            if (*argv[i + 1] == 0 || *end != 0 || n < 0 || n > 127) {
                return usage("--save-entry is not 0..127");
            }
            if (nsave_entries == PC_SAVE_MAX) {
                return usage("--save-entry at most 5 times");
            }
            save_entry_text[nsave_entries++] = (int)n;
            i += 1;
        } else if (strcmp(argv[i], "--save-pos") == 0 && i + 1 < argc) {
            if (nsave_poses == PC_SAVE_MAX) {
                return usage("--save-pos at most 5 times");
            }
            if (parse_save_pos(argv[i + 1], save_pos_text[nsave_poses]) != 0) {
                return usage("--save-pos is not X,Y,Z,ANG (four integers -32768..32767)");
            }
            nsave_poses++;
            i += 1;
        } else if (strcmp(argv[i], "--save-car") == 0 && i + 1 < argc) {
            if (nsave_cars == PC_SAVE_MAX) {
                return usage("--save-car at most 5 times");
            }
            if (parse_save_car(argv[i + 1], save_car_text[nsave_cars]) != 0) {
                return usage("--save-car is not STAGE,AREA (two integers 0..127)");
            }
            nsave_cars++;
            i += 1;
        } else if (strcmp(argv[i], "--state-at") == 0 && i + 3 < argc) {
            if (have_state_at) {
                return usage("--state-at once");
            }
            if (pc_state_at_parse(argv[i + 1], argv[i + 2], argv[i + 3], &state_at, err, sizeof(err)) != 0) {
                return usage(err);
            }
            have_state_at = 1;
            i += 3;
        } else if (strcmp(argv[i], "--support-at") == 0 && i + 1 < argc) {
            if (have_support_at) {
                return usage("--support-at once");
            }
            if (pc_support_at_parse(argv[i + 1], &support_at, err, sizeof(err)) != 0) {
                return usage(err);
            }
            have_support_at = 1;
            support_at_text = argv[i + 1];
            i += 1;
        } else if (strcmp(argv[i], "--gpu-lead") == 0 && i + 1 < argc) {
            if (pc_frontend_set_gpu_lead(&fe_opts, argv[++i], err, sizeof(err)) != 0) {
                return usage(err);
            }
        } else {
            return usage("unknown or incomplete argument");
        }
    }
    for (i = 0; i < 2; i++) {
        if (card[i].none && (card[i].path != NULL || card[i].scratch)) {
            return usage(i == 0 ? "--no-card1 excludes --card1 and --card1-scratch" : "--no-card2 excludes --card2 and --card2-scratch");
        }
    }
    if (nsave_stages != 0 && nsaves == 0) {
        return usage("--save-stage needs --save-at");
    }
    if (nsave_stages > 1 && nsave_stages != nsaves) {
        return usage("--save-stage once (for every save) or once per --save-at (the k-th for the k-th)");
    }
    if (nsave_entries != 0 && nsaves == 0) {
        return usage("--save-entry needs --save-at");
    }
    if (nsave_entries > 1 && nsave_entries != nsaves) {
        return usage("--save-entry once (for every save) or once per --save-at (the k-th for the k-th)");
    }
    if (nsave_poses != 0 && nsaves == 0) {
        return usage("--save-pos needs --save-at");
    }
    if (nsave_poses > 1 && nsave_poses != nsaves) {
        return usage("--save-pos once (for every save) or once per --save-at (the k-th for the k-th)");
    }
    if (nsave_cars != 0 && nsaves == 0) {
        return usage("--save-car needs --save-at");
    }
    if (nsave_cars > 1 && nsave_cars != nsaves) {
        return usage("--save-car once (for every save) or once per --save-at (the k-th for the k-th)");
    }
    for (i = 0; i < nsaves; i++) {
        if (nsave_poses != 0) {
            saves[i].has_pos = 1;
            memcpy(saves[i].pos, save_pos_text[nsave_poses == 1 ? 0 : i], sizeof(saves[i].pos));
        }
        if (nsave_stages != 0) {
            saves[i].stage = save_stage_text[nsave_stages == 1 ? 0 : i];
        }
        if (nsave_cars != 0) {
            saves[i].car_stage = save_car_text[nsave_cars == 1 ? 0 : i][0];
            saves[i].car_area = save_car_text[nsave_cars == 1 ? 0 : i][1];
        }
        if (nsave_entries != 0) {
            saves[i].entry = save_entry_text[nsave_entries == 1 ? 0 : i];
        }
        if (i > 0 && !saves[i].moment.after_cd && !saves[i - 1].moment.after_cd && saves[i].moment.pass <= saves[i - 1].moment.pass) {
            return usage("--save-at pass moments must be in increasing order");
        }
    }
    if (save_card != NULL && nsaves == 0) {
        return usage("--save-card needs --save-at");
    }
    if (save_card_from != NULL && save_card == NULL) {
        return usage("--save-card-from needs --save-card");
    }
    if (nsaves != 0 && save_card == NULL) {
        return usage("--save-at needs --save-card NAME, the new card file it writes (in build/pc/cards/)");
    }
    if (nsaves != 0 && (card[0].path != NULL || card[0].none || card[0].scratch)) {
        return usage("--save-at takes card 1 from --save-card: no --card1, --no-card1 or --card1-scratch with it");
    }
    if (!player && card[1].scratch && card[1].path == NULL) {
        return usage("--card2-scratch needs --card2 PATH (card 2 is empty by default)");
    }
    if (ramhash_file == NULL && (checkpoints != 0 || margin != 1)) {
        return usage("--checkpoints and --margin need --ramhash");
    }
    if (rammask_file != NULL && ramhash_file == NULL) {
        return usage("--rammask needs --ramhash");
    }
    if (ramowned_file != NULL && rammask_file == NULL) {
        return usage("--ramowned needs --rammask");
    }
    if (ramlines_file != NULL && ramhash_file == NULL) {
        return usage("--ramlines needs --ramhash");
    }
    if (fe_opts.gpu_lead != 0) {
        int has_gpu = 0, k;

        for (k = 0; k < fe_opts.ndumps; k++) {
            has_gpu |= fe_opts.dump_gpu[k];
        }
        if (!has_gpu) {
            return usage("--gpu-lead needs --dump-gpu-at");
        }
    }
    if (headless && (!player || fe_opts.window)) {
        return usage("--headless needs --play and excludes --window");
    }
    if (player) {
        int *create_config = &config_created;
#ifdef PC_GAME_LAUNCHER
        if (headless && launcher_request == PC_LAUNCHER_FORCE) {
            return usage("--launcher needs a window");
        }
        if (!headless && launcher_request != PC_LAUNCHER_BYPASS) {
            create_config = NULL;
        }
#endif
        if (pc_user_paths(&user_paths, err, sizeof(err)) != 0 ||
            pc_user_config_load(user_paths.config, &user_config, create_config, err, sizeof(err)) != 0) {
            return setup_error("player settings", err);
        }
#ifdef PC_IOS
        fprintf(stderr, "pc_game: ios sandbox: config=%s data=%s card1=%s documents=%s app_support=%s\n", user_paths.config,
                user_paths.data, user_paths.card1, user_paths.documents, user_paths.app_support);
#endif
#ifdef _WIN32
        printf("pc_game: player config: %s\n", user_paths.config);
        if (!disc_option && (access(DEFAULT_CUE, R_OK) == 0 || access(DEFAULT_CHD, R_OK) == 0)) {
            cue = access(DEFAULT_CUE, R_OK) == 0 ? DEFAULT_CUE : DEFAULT_CHD;
            disc_option = 1;
        }
#endif
#ifdef PC_GAME_LAUNCHER
        if (!headless && pc_launcher_should_open(launcher_request, disc_option, user_config.skip,
                launcher_request == PC_LAUNCHER_AUTO && (disc_option || user_config.skip) && pc_launcher_shift_held())) {
            int result;
            if (disc_option && pc_user_resolve_path(cue, user_config.disc) != 0) {
                return setup_error("launcher disc path", cue);
            }
#if !defined(_WIN32) && !defined(__APPLE__)
            pc_desktop_file_icon(); /* the desktop icon on this program file in Files: silent, best effort */
#endif
            result = pc_launcher_run(&user_config, user_paths.config, err, sizeof(err));
            if (result < 0) {
                return setup_error("launcher", err);
            }
            if (result == PC_LAUNCHER_QUIT) {
                return 0;
            }
            cue = user_config.disc;
        } else if (!create_config && access(user_paths.config, F_OK) != 0 && errno == ENOENT &&
                   pc_user_config_load(user_paths.config, &user_config, &config_created, err, sizeof(err)) != 0) {
            return setup_error("player settings", err);
        }
#endif
        fe_opts.window = !headless;
        fe_opts.config_path = user_paths.config;
        if (!headless) {
            fe_opts.player_config = &user_config;
            if (fe_opts.scale == 0) fe_opts.scale = user_config.scale;
            fe_opts.fullscreen |= user_config.fullscreen;
            if (audio_target == 0 && !no_audio) audio_target = (u32)(user_config.audio_latency * 441u / 10u);
            audio_gain = user_config.mute ? 0.0f : user_config.volume / 100.0f;
        }
        for (i = 0; i < PC_USER_BUTTONS; i++) {
            if (user_config.keyboard[i][0] != 0 && pc_video_bind(0, (u16)(1u << i), user_config.keyboard[i]) != 0) {
                fprintf(stderr, "pc_game: config %s: invalid keyboard.%s; using default\n", user_paths.config, pc_user_button_name(i));
            }
            if (user_config.gamepad[i][0] != 0 && pc_video_bind(1, (u16)(1u << i), user_config.gamepad[i]) != 0) {
                fprintf(stderr, "pc_game: config %s: invalid gamepad.%s; using default\n", user_paths.config, pc_user_button_name(i));
            }
        }
        if (!disc_option) {
            if (user_config.disc[0] == 0) {
                /* one line: what was found (a new settings file, or one without a disc), where it is, what to set, the guide */
                fprintf(stderr, "pc_game: %s %s. Choose your own disc there with disc=/absolute/path/to/disc.chd (or disc.cue), "
                                "or run pc_game --play --chd FILE or --play --cue FILE. See %s.\n",
                        config_created ? "created player settings" : "no disc is set in", user_paths.config,
                        PLAYING_GUIDE); /* the root is an argument: a % in a clone's name is not a conversion */
                return 2;
            }
            cue = user_config.disc;
        }
        if (nsaves == 0 && !card[0].none && card[0].path == NULL) {
            card[0].path = user_config.card1[0] != 0 ? user_config.card1 : user_paths.card1;
        }
        if (user_config.card2 && !card[1].none && card[1].path == NULL) {
            card[1].path = user_config.card2_path[0] != 0 ? user_config.card2_path : user_paths.card2;
        }
        if (card[1].scratch && card[1].path == NULL) {
            return usage("--card2-scratch needs --card2 PATH or an enabled player card 2");
        }
    }
    if (fe_opts.fullscreen && !fe_opts.window) {
        return usage("--fullscreen needs a window");
    }
    if (fe_opts.scale != 0 && !fe_opts.window) {
        return usage("--scale needs --window");
    }
    if (fe_opts.presenter[0] != 0 && !fe_opts.window) {
        return usage("--presenter needs --window");
    }
    if (fe_opts.gpu_renderer[0] != 0 && !fe_opts.window) {
        return usage("--gpu-renderer needs --window");
    }
    if (fe_opts.gpu_scale != 0 && !fe_opts.window) {
        return usage("--gpu-scale needs --window");
    }
    if (fe_opts.upscaler[0] != 0 && !fe_opts.window) {
        return usage("--upscaler needs --window");
    }
    if (fe_opts.upscale_quality[0] != 0 && !fe_opts.window) {
        return usage("--upscale-quality needs --window");
    }
    if (fe_opts.fix_flicker[0] != 0 && !fe_opts.window) {
        return usage("--fix-flicker needs --window");
    }
    if (fe_opts.nlate > 0 && !fe_opts.window) {
        return usage("--test-late needs --window");
    }
    if (audio_target != 0 && (!fe_opts.window || no_audio)) {
        return usage("--audio-latency needs --window with its audio device");
    }
    if (have_jev && fe_opts.window && !jev.record) {
        return usage("--jev-* needs a headless run (the SDL input of --window owns the pad mask), except --jev-record");
    }
    if (pc_pad_script_count() != 0 && fe_opts.window && !jev.record) {
        return usage("--press and --press-file need a headless run (the SDL input of --window owns the pad mask), or --jev-record");
    }
    if (pad_phase_trace != NULL) {
        if (fe_opts.window) {
            return usage("--pad-phase-trace needs a headless run");
        }
        if (have_jev && jev.record) {
            return usage("--pad-phase-trace cannot be used with --jev-record");
        }
        if (pc_pad_phase_load(pad_phase_trace, err, sizeof(err)) != 0) {
            return usage(err);
        }
        printf("pc_game: pad phase trace: %s (%d samples)\n", pad_phase_trace, pc_pad_phase_count());
    }
    if (fe_opts.exit_after_dumps && (fe_opts.ndumps == 0 || fe_opts.window || ramhash_file != NULL)) {
        return usage("--exit-after-dumps needs --dump-frame or --dump-at, and neither --window nor --ramhash");
    }
    if (!disc_option && !player) {
        FILE *default_cue = fopen(DEFAULT_CUE, "rb");
        if (default_cue != NULL) {
            fclose(default_cue);
        } else if (errno == ENOENT) {
            cue = DEFAULT_CHD;
            FILE *default_chd = fopen(DEFAULT_CHD, "rb");
            if (default_chd == NULL && errno == ENOENT) {
#ifdef _WIN32
                return setup_error("the disc image", "no disc under the data root's disks/us; give --data-root, --cue or --chd");
#else
                /* setup_error's form; the paths are run-time strings in a release build, so no literal concatenation */
                fprintf(stderr, "pc_game: setup error: the disc image: neither %s nor %s exists; give --cue FILE or --chd FILE from "
                                "your own disc\n", DEFAULT_CUE, DEFAULT_CHD);
                return 2;
#endif
            }
            if (default_chd != NULL) {
                fclose(default_chd);
            }
        }
    }
    PC_LOG_INFO("cd", "opening disc image: %s", cue);
    if (pc_cd_open_image(cue, err, sizeof(err)) != 0) {
        PC_LOG_ERROR("cd", "open failed: %s", err);
        return setup_error("the disc image", err);
    }
    PC_LOG_INFO("cd", "disc image open: lba_sectors=%u tracks=%u", pc_cd_image_sector_count(pc_cd_image()),
                pc_cd_image_track_count(pc_cd_image()));
    if (pc_exe_boot_load(EXE_NAME, want_sha, ps1_from_host(pc_main_bss_start), ps1_from_host(pc_main_bss_end), &exe, err,
                         sizeof(err)) != 0) {
        PC_LOG_ERROR("boot", "exe boot load failed: %s", err);
        return setup_error(EXE_NAME, err);
    }
    PC_LOG_INFO("boot", "exe boot load ok: %s", EXE_NAME);
    /* every output of the run is looked at, and compared with every other, before anything is created, opened, truncated or removed: the RAM
     * writer's results, the cards' files (image, temporary and lock of each; a scratch card's file too: it is never written but it is the
     * user's), then each dump destination against all of them and against each other. The cards are only looked at here (no directory, file
     * or lock is made before every input of the run is accepted). */
    if (ramhash_file != NULL && pc_ramhash_names(PC_DATA_ROOT, ramhash_file, ramlines_file, ram_names, &nram_names, err, sizeof(err)) != 0) {
        return setup_error("--ramhash/--ramlines", err);
    }
    if (audio_wav != NULL) {
        /* the WAV's names, looked at and not created (wav_out.h: the rule of the RAM writer's files), then compared with the RAM writer's */
        if (pc_wav_resolve(PC_DATA_ROOT, audio_wav, &ram_names[nram_names], err, sizeof(err)) != 0) {
            return setup_error("--audio-wav", err);
        }
        if (pc_out_name_listed(ram_names[nram_names].path, ram_names[nram_names].real, ram_names, nram_names)) {
            return setup_error("--audio-wav", "the WAV is a file of --ramhash/--ramlines");
        }
        nram_names++;
        nwav = 1;
    }
    pc_card_reset();
    if (nsaves != 0) {
        /* the generator's card: a new file named in build/pc/cards/, planned and later made relative to that directory's descriptor, which is
         * opened from the repository root one component at a time without following a link (card_host.h: pc_cardhost_plan_new) */
        if (pc_cardhost_plan_new(0, PC_DATA_ROOT, "build/pc/cards", save_card, err, sizeof(err)) != 0) {
            return setup_error("--save-card", err);
        }
        if (save_card_from != NULL && pc_cardhost_seed_new(0, save_card_from, err, sizeof(err)) != 0) {
            return setup_error("--save-card-from", err);
        }
    } else if (plan_card(0, &card[0], 1, err, sizeof(err)) != 0) {
        return setup_error("--card1", err);
    }
    if (plan_card(1, &card[1], 0, err, sizeof(err)) != 0) {
        return setup_error("--card2", err);
    }
    memcpy(avoid, ram_names, (size_t)nram_names * sizeof(avoid[0]));
    if (fe_opts.perf_file != NULL && have_jev) {
        PcFrameTarget t[2];
        const char *files[2] = {fe_opts.perf_file, jev.log};
        int which;

        if (pc_frametargets_check(t, 2, PC_DATA_ROOT, files, NULL, 0, &which, err, sizeof(err)) != 0) {
            return setup_error("--perf-log/--jev-log", err);
        }
    }
    navoid = check_outputs(&fe_opts, ram_names, nram_names, nwav, avoid, err, sizeof(err));
    if (navoid < 0) {
        return 2;
    }
    if (pc_cardhost_commit(err, sizeof(err)) != 0) {
        return setup_error("the memory cards", err);
    }
    /* the cards' directories are pinned now (made, locked, opened): the outputs once more, against the names as those directories are today */
    navoid = check_outputs(&fe_opts, ram_names, nram_names, nwav, avoid, err, sizeof(err));
    if (navoid < 0) {
        return 2;
    }
    pc_cardhost_install();
    if (ramhash_file != NULL) {
        ramhash = pc_ramhash_open(PC_DATA_ROOT, ramhash_file, ramlines_file, checkpoints, margin, exe.sha1, err, sizeof(err));
        if (ramhash == NULL) {
            return setup_error("--ramhash/--ramlines", err);
        }
        if (rammask_file != NULL && pc_ramhash_set_mask(ramhash, rammask_file, err, sizeof(err)) != 0) {
            return setup_error("--rammask", err);
        }
        if (ramowned_file != NULL && pc_ramhash_set_owned(ramhash, ramowned_file, err, sizeof(err)) != 0) {
            return setup_error("--ramowned", err);
        }
        pc_hooks_set_checkpoint(on_cd_finish);
    }
    if (pc_frontend_wanted(&fe_opts)) {
        frontend = pc_frontend_start(&fe_opts, PC_DATA_ROOT, avoid, navoid, err, sizeof(err));
        if (frontend == NULL) {
            return setup_error("the picture", err);
        }
    }
    if (have_jev && pc_jev_start(&jev, PC_DATA_ROOT, err, sizeof(err)) != 0) {
        return setup_error("--jev-log", err);
    }
    if (pc_pad_script_count() != 0 || trace_state || nsaves != 0 || have_state_at || have_support_at || have_jev) {
        pc_hooks_set_input_observer(on_input_pass);
    }
    if (pc_pad_phase_active()) {
        pc_hooks_set_pads_update(pc_pad_phase_before_sample);
    }
    if (trace_sound) {
        pc_snd_observe_calls(on_sound_call);
        pc_spu_observe_keys(on_sound_key);
        pc_snd_seq_observe(on_sound_event);
    }
    pc_hooks_set_frame_limit(frame_limit, on_frames_reached);
    pc_r4_install(&pc_r4_main);
    pc_r4_install_overlays(&pc_r4_ovl);
    pc_r4_install_twins(pc_fn_twins, pc_fn_twins_count);
    if (no_audio && audio_wav == NULL) {
        /* --no-audio alone: the null sink (audio.h), rendered and discarded at the real sink's pace, so the sequencer ticks */
        audio = pc_audio_open_null();
        if (audio == NULL) {
            return setup_error("--no-audio", "out of memory");
        }
        atexit(close_audio);
    } else if (audio_wav != NULL || (fe_opts.window && !no_audio)) {
        /* the sound output (audio.h): a headless run never opens a device, --window does unless --no-audio; neither a device nor a WAV nor
         * --no-audio, no sink. A device that cannot be opened is a warning (the run goes on without it, on the null output when there is
         * no WAV: the sequencer still ticks, P19); a WAV that cannot be created is a setup error. */
        PcWavOut *wav = NULL;

        if (audio_wav != NULL && (wav = pc_wav_open(PC_DATA_ROOT, audio_wav, err, sizeof(err))) == NULL) {
            return setup_error("--audio-wav", err);
        }
        if (wav != NULL && pc_wav_arm_signal(wav) != 0) {   /* the sizes on SIGINT/SIGTERM/SIGHUP and ps1_fatal too (wav_out.h) */
            fprintf(stderr, "pc_game: audio: %s: no signal finalizer slot: its sizes are kept on exit only\n", pc_wav_path(wav));
        }
        audio = pc_audio_open_with_gain(fe_opts.window && !no_audio, audio_target, wav, audio_gain, err, sizeof(err));
        if (err[0] != 0) {
            fprintf(stderr, "pc_game: audio: %s: the run goes on without the device\n", err);
        }
        if (audio != NULL) {
            atexit(close_audio);
        }
    }
    pc_frontend_audio(frontend, audio);
    pc_kernel_init();
    pc_clock_reset();
    if (audio != NULL) {
        /* before the first vblank: the sound clock anchored now, so the frames put are floor(ticks x 49 / 10) of this run (sound_clock.h) */
        pc_sound_reset();
        pc_audio_install(audio);
        /* D9 S15: the drive's XA sectors (the door scene's stream) decoded into the SPU's CD input; with no output they stay with
         * the drive's default sink, which counts and drops them */
        pc_audio_install_xa(audio);
        if (pc_spu_snap_install(err, sizeof(err)) != 0) {
            return setup_error("--spu-snaps", err);
        }
        if (pc_spu_snap_wanted()) {
            atexit(report_spu_snaps);
        }
    } else if (pc_spu_snap_wanted()) {
        return setup_error("--spu-snaps", "needs a sound sink (--audio-wav FILE, --no-audio, or --window with a device)");
    }
    if (ramhash != NULL) {
        /* checkpoint 0 comes before any game code: its output failing is a setup error, like the open above */
        if (take_checkpoint(PC_RAMHASH_MAIN, err, sizeof(err)) != 0) {
            return setup_error("--ramhash", err);
        }
        exit_if_done();
    }
#ifdef PC_IOS
    if (frontend != NULL) {
        PcIosSettingsHost host;
        ios_settings_config = &user_config;
        ios_settings_config_path = user_paths.config;
        host.user = &user_config;
        host.pause = ios_settings_pause;
        host.resume = ios_settings_resume;
        host.apply = ios_settings_apply;
        host.save = ios_settings_save;
        host.recenter_motion = ios_settings_recenter;
        host.replace_disc = ios_settings_replace_disc;
        pc_ios_settings_attach(&user_config, user_paths.config, &host);
    }
#endif
    Game_run_frame_loop();
    return 0;
}
