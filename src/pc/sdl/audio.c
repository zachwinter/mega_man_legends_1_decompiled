/* The sound output of pc_game (D9 S7): see audio.h. */
#include "audio.h"

#include "cd_drive.h"
#include "clock.h"
#include "snd.h"
#include "sound_clock.h"
#include "spu.h"
#include "xa.h"

#include <SDL3/SDL.h>

#include <inttypes.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AUDIO_CHUNK_FRAMES 1024u
#define AUDIO_FRAME_BYTES 4u
#define RING_FRAMES 32768u      /* a power of two above the largest cap (4 x 7,938): the indices wrap with a mask */
#define RING_MASK (RING_FRAMES - 1u)
#define TARGET_MIN 882u         /* PC_AUDIO_LATENCY_MS_MIN x 44.1 */
#define TARGET_MAX 7938u        /* PC_AUDIO_LATENCY_MS_MAX x 44.1 */

_Static_assert(4u * TARGET_MAX <= RING_FRAMES, "the largest cap must fit the ring");
_Static_assert(PC_AUDIO_TARGET_FRAMES >= TARGET_MIN && PC_AUDIO_TARGET_FRAMES <= TARGET_MAX, "the default target is in range");
_Static_assert((RING_FRAMES & RING_MASK) == 0, "the ring is a power of two");
_Static_assert(PC_SPU_CD_FIFO_FRAMES >= 2u * (PC_XA_MAX_SAMPLES * 2u * PC_XA_ZIGZAG_PHASES / 6u),
               "the SPU's CD queue holds two of the largest XA sectors at 44,100 Hz (m7-sndxadrop1)");

/* D9 S17: the device side's rate control (docs/pc-port.md, "Output timing (D9 S17)", where the figures are argued). */
#define DRC_BLOCK 128u          /* device frames per control step (2.9 ms) */
#define DRC_LONG 64u            /* blocks in the long trough window (186 ms) */
#define DRC_SHORT 17u           /* blocks in the short one (49 ms) */
#define DRC_RAMP 256u           /* device frames of a fade in or out (5.8 ms) */
#define DRC_PREFILL_EXTRA (2u * PC_SOUND_VBLANK_FRAMES) /* the prefill: the target + 2 vblanks (the start's trough near the target) */
#define DRC_LOW 408u            /* a playing block that starts under this many frames fades out: (128 + 256) x 1.05 + 4 */
#define DRC_R_MIN 0.5
#define DRC_R_MAX 1.05
#define DRC_KP 0.05             /* the gentle part, on the long trough's error */
#define DRC_KI 0.1              /* per second */
#define DRC_KP2 1.0             /* the steep part, on the short trough's error outside its band */
#define DRC_KI2 4.0             /* per second */
#define DRC_BAND_LO (-0.4)
#define DRC_BAND_HI 1.0
#define DRC_OFFBAND 0.005       /* the stats' "outside +-0.5 %" */
#define DRC_STEADY 3446u        /* blocks of play since the last (re)start before the stats' steady band counts (10 s) */

_Static_assert(DRC_LOW >= (DRC_BLOCK + DRC_RAMP) * 105u / 100u + 4u, "the watermark leaves a fade its frames at the top ratio");

enum { DRC_START, DRC_PLAY, DRC_FADEOUT, DRC_STALLED };

/* The ring between the game thread (the one producer: pc_audio_put) and the device (the one consumer: the stream callback on
 * SDL's audio thread, or pc_audio_test_drain). head and tail count frames from the open and never wrap in practice (2^64);
 * frame i lives at frames[i & RING_MASK], packed left | right << 16. The producer writes frames past head, then publishes head
 * (release); the consumer reads head (acquire), copies, then publishes tail (release); the producer reads tail (acquire) for
 * the room. No lock: the game thread never waits on the device and never calls SDL audio. */
typedef struct AudioRing {
    _Atomic uint64_t head;      /* written by the producer only */
    _Atomic uint64_t tail;      /* written by the consumer only: the frames drained */
    u32 frames[RING_FRAMES];
} AudioRing;

/* The device side's state: the consumer's alone (the callback, or pc_audio_test_pull), except the counters it publishes for
 * pc_audio_stats (relaxed atomics: each is written by the consumer only). */
typedef struct Drc {
    int state;                  /* DRC_START until the first prefill, then PLAY / FADEOUT / STALLED */
    u32 low;                    /* the watermark: DRC_LOW (pc_audio_test_set_watermark for the underrun test) */
    u32 block_left;             /* device frames left in the current block */
    u32 ramp;                   /* device frames of the current fade done */
    u32 nblocks;                /* blocks since the last (re)start, for the long window */
    u32 fills[DRC_LONG];        /* the fill at each recent block start, a circle */
    u32 fill_pos;
    double frac;                /* the read position between hist[1] and hist[2], 0..1 */
    double rate_i;              /* the integrator: the learned rate */
    double ratio;               /* this block's ratio */
    s16 hist[4][2];             /* the last four input frames taken off the ring */
    uint64_t fill_sum, fill_blocks, steady_blocks;
    double ratio_sum;           /* the ratios of the playing blocks, summed, for the mean */
    _Atomic uint64_t underruns, stalls, silent, played, offband;
    _Atomic u32 rmin_ppm, rmax_ppm, r_ppm, rmean_ppm, steady_min_ppm, steady_max_ppm, fill_mean, fill_max;
} Drc;

struct PcAudioOut {
    SDL_AudioStream *stream;    /* NULL: no device; destroyed only in pc_audio_close */
    PcWavOut *wav;              /* NULL: no WAV */
    int ring_on;                /* 1: puts go to the ring (a device, or the test rings of pc_audio_test_open_ring/_drc) */
    int drc_test;               /* 1: pc_audio_test_open_drc's ring, pulled by pc_audio_test_pull */
    int device_opened;          /* 1: a device was opened (the exit line's output part) */
    int suspended;              /* 1 while the lifecycle/audio interruption has paused the output */
    u32 target;                 /* the trough target; cap 4 x target, prefill target + DRC_PREFILL_EXTRA */
    u32 cap;
    AudioRing ring;
    Drc drc;
    _Atomic int device_failed;  /* set by the callback when the stream refused frames (after fail_msg); read by the producer */
    char fail_msg[160];
    uint64_t frames_in;         /* producer-owned: */
    uint64_t dropped;
    uint64_t cd_in;             /* CD input frames offered to the SPU's CD FIFO (cd_dropped of them refused) */
    uint64_t cd_dropped;
    int failure_reported;
    int xa_on;                  /* 1 while xa is the drive's XA sink (pc_audio_install_xa) */
    PcXaSink xa;                /* the XA decoder, its raw = pc_xa_to_sound with xa_resampler */
    PcXaResampler xa_resampler;
    uint64_t anchor_ticks;      /* pc_clock_now() at install: the summary's ticks count from here */
    u32 anchor_vblanks;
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

static u32 pack_frame(s16 left, s16 right) {
    return (u32)(u16)left | (u32)(u16)right << 16;
}

/* The consumer side: takes up to max frames off the ring into lr (2 x max s16), returns how many. Only one consumer at a time. */
static u32 ring_pull(AudioRing *ring, s16 *lr, u32 max) {
    uint64_t tail = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    uint64_t head = atomic_load_explicit(&ring->head, memory_order_acquire);
    uint64_t avail = head - tail;
    u32 n = avail < max ? (u32)avail : max, i;

    for (i = 0; i < n; i++) {
        u32 v = ring->frames[(tail + i) & RING_MASK];

        lr[2u * i] = (s16)(u16)(v & 0xFFFFu);
        lr[2u * i + 1u] = (s16)(u16)(v >> 16);
    }
    atomic_store_explicit(&ring->tail, tail + n, memory_order_release);
    return n;
}

/* Catmull-Rom (4-point cubic Hermite) between p1 and p2 at t in 0..1, rounded and clamped to s16; p1 itself at t = 0. */
static s16 hermite(double p0, double p1, double p2, double p3, double t) {
    double v = p1 + 0.5 * t * (p2 - p0 + t * (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3 + t * (3.0 * (p1 - p2) + p3 - p0)));

    v = v < 0.0 ? v - 0.5 : v + 0.5;
    return v >= 32767.0 ? 32767 : v <= -32768.0 ? -32768 : (s16)(int)v;
}

static u32 to_ppm(double r) {
    return (u32)(r * 1000000.0 + 0.5);
}

static double clampd(double v, double lo, double hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

/* Takes one input frame off the ring into the history (its oldest frame leaves). 0 when the ring is empty: the history is kept. */
static int drc_take(AudioRing *ring, Drc *d) {
    uint64_t tail = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    u32 v;

    if (atomic_load_explicit(&ring->head, memory_order_acquire) == tail) {
        return 0;
    }
    v = ring->frames[tail & RING_MASK];
    atomic_store_explicit(&ring->tail, tail + 1u, memory_order_release);
    memmove(d->hist[0], d->hist[1], sizeof(d->hist[0]) * 3u);
    d->hist[3][0] = (s16)(u16)(v & 0xFFFFu);
    d->hist[3][1] = (s16)(u16)(v >> 16);
    return 1;
}

/* The start of a block: the fill, the watermark and the prefill, then the control law (docs/pc-port.md, "Output timing (D9 S17)"). */
static void drc_block(PcAudioOut *out) {
    Drc *d = &out->drc;
    uint64_t tail = atomic_load_explicit(&out->ring.tail, memory_order_relaxed);
    u32 fill = (u32)(atomic_load_explicit(&out->ring.head, memory_order_acquire) - tail), lmin, smin, i;
    double el, es, x, r, dt = (double)DRC_BLOCK / (double)PC_SOUND_RATE;

    d->block_left = DRC_BLOCK;
    if (d->state == DRC_START || d->state == DRC_STALLED) {
        if (fill < out->target + DRC_PREFILL_EXTRA) {
            return; /* still filling: silence */
        }
        d->state = DRC_PLAY; /* the prefill is in: fade in at the learned rate 1, the windows empty */
        d->ramp = 0;
        d->rate_i = 1.0;
        d->nblocks = 0;
        d->fill_pos = 0;
    } else if (d->state == DRC_PLAY && fill < d->low) {
        d->state = DRC_FADEOUT; /* below the lower bound: a ramped stop (DRC_LOW leaves the fade its frames) */
        d->ramp = 0;
    }
    if (d->state == DRC_FADEOUT) {
        return; /* the fade keeps the ratio it had */
    }
    d->fills[d->fill_pos] = fill;
    d->fill_pos = (d->fill_pos + 1u) % DRC_LONG;
    d->nblocks++;
    lmin = smin = fill;
    for (i = 1; i < DRC_LONG && i < d->nblocks; i++) {
        u32 f = d->fills[(d->fill_pos + DRC_LONG - 1u - i) % DRC_LONG];

        lmin = f < lmin ? f : lmin;
        if (i < DRC_SHORT) {
            smin = lmin;
        }
    }
    el = ((double)lmin - (double)out->target) / (double)out->target;
    es = ((double)smin - (double)out->target) / (double)out->target;
    x = es < DRC_BAND_LO ? es - DRC_BAND_LO : es > DRC_BAND_HI ? es - DRC_BAND_HI : 0.0;
    d->rate_i += ((d->nblocks >= DRC_LONG ? DRC_KI * el : 0.0) + DRC_KI2 * x) * dt;
    d->rate_i = clampd(d->rate_i, DRC_R_MIN, DRC_R_MAX);
    r = clampd(d->rate_i + DRC_KP * el + DRC_KP2 * x, DRC_R_MIN, DRC_R_MAX);
    d->ratio = r;
    d->fill_sum += fill;
    d->fill_blocks++;
    atomic_store_explicit(&d->fill_mean, (u32)(d->fill_sum / d->fill_blocks), memory_order_relaxed);
    if (fill > atomic_load_explicit(&d->fill_max, memory_order_relaxed)) {
        atomic_store_explicit(&d->fill_max, fill, memory_order_relaxed);
    }
    atomic_store_explicit(&d->r_ppm, to_ppm(r), memory_order_relaxed);
    if (d->fill_blocks == 1u || to_ppm(r) < atomic_load_explicit(&d->rmin_ppm, memory_order_relaxed)) {
        atomic_store_explicit(&d->rmin_ppm, to_ppm(r), memory_order_relaxed);
    }
    if (to_ppm(r) > atomic_load_explicit(&d->rmax_ppm, memory_order_relaxed)) {
        atomic_store_explicit(&d->rmax_ppm, to_ppm(r), memory_order_relaxed);
    }
    d->ratio_sum += r;
    atomic_store_explicit(&d->rmean_ppm, to_ppm(d->ratio_sum / (double)d->fill_blocks), memory_order_relaxed);
    if (d->nblocks > DRC_STEADY) {
        /* the steady band: 10 s after the last (re)start, past the start's transient */
        if (d->steady_blocks++ == 0u || to_ppm(r) < atomic_load_explicit(&d->steady_min_ppm, memory_order_relaxed)) {
            atomic_store_explicit(&d->steady_min_ppm, to_ppm(r), memory_order_relaxed);
        }
        if (to_ppm(r) > atomic_load_explicit(&d->steady_max_ppm, memory_order_relaxed)) {
            atomic_store_explicit(&d->steady_max_ppm, to_ppm(r), memory_order_relaxed);
        }
    }
}

/* The device side: n device frames into lr (2 x n s16), always all of them (silence while filling or stalled). The one consumer. */
static void drc_pull(PcAudioOut *out, s16 *lr, u32 n) {
    Drc *d = &out->drc;
    u32 k;

    for (k = 0; k < n; k++) {
        double gain = 1.0;

        if (d->block_left == 0) {
            drc_block(out);
        }
        d->block_left--;
        if (d->state == DRC_START || d->state == DRC_STALLED) {
            lr[2u * k] = lr[2u * k + 1u] = 0;
            if (d->state == DRC_STALLED) {
                atomic_fetch_add_explicit(&d->silent, 1u, memory_order_relaxed);
            }
            continue;
        }
        if (d->state == DRC_FADEOUT) {
            gain = (double)(DRC_RAMP - d->ramp) / (double)DRC_RAMP;
        } else if (d->ramp < DRC_RAMP) {
            gain = (double)d->ramp / (double)DRC_RAMP;
        }
        lr[2u * k] = hermite(d->hist[0][0], d->hist[1][0], d->hist[2][0], d->hist[3][0], d->frac);
        lr[2u * k + 1u] = hermite(d->hist[0][1], d->hist[1][1], d->hist[2][1], d->hist[3][1], d->frac);
        if (gain != 1.0) {
            lr[2u * k] = (s16)(int)((double)lr[2u * k] * gain);
            lr[2u * k + 1u] = (s16)(int)((double)lr[2u * k + 1u] * gain);
        }
        atomic_fetch_add_explicit(&d->played, 1u, memory_order_relaxed);
        if (d->ratio < 1.0 - DRC_OFFBAND || d->ratio > 1.0 + DRC_OFFBAND) {
            atomic_fetch_add_explicit(&d->offband, 1u, memory_order_relaxed);
        }
        d->frac += d->ratio;
        while (d->frac >= 1.0) {
            d->frac -= 1.0;
            if (!drc_take(&out->ring, d)) {
                /* the ring ran dry outside the watermark's guarantee: counted; fade out from the frames held */
                if (d->state == DRC_PLAY) {
                    atomic_fetch_add_explicit(&d->underruns, 1u, memory_order_relaxed);
                    d->state = DRC_FADEOUT;
                    d->ramp = 0;
                }
                d->frac = 0.0;
                break;
            }
        }
        if (d->ramp < DRC_RAMP) {
            d->ramp++;
        }
        if (d->state == DRC_FADEOUT && d->ramp == DRC_RAMP) {
            d->state = DRC_STALLED; /* a stall: silence until the prefill is back */
            atomic_fetch_add_explicit(&d->stalls, 1u, memory_order_relaxed);
        }
    }
}

/* The stream callback, on SDL's audio thread with the stream locked: hands the device exactly what it asks for, through the rate
 * control. A refused put only raises device_failed: the stream is destroyed in pc_audio_close, never here. */
static void SDLCALL device_pull(void *userdata, SDL_AudioStream *stream, int additional_amount, int total_amount) {
    PcAudioOut *out = userdata;
    s16 buf[AUDIO_CHUNK_FRAMES * 2u];
    u32 want;

    (void)total_amount;
    if (additional_amount <= 0 || atomic_load_explicit(&out->device_failed, memory_order_relaxed)) {
        return;
    }
    want = ((u32)additional_amount + AUDIO_FRAME_BYTES - 1u) / AUDIO_FRAME_BYTES;
    while (want > 0) {
        u32 n = want > AUDIO_CHUNK_FRAMES ? AUDIO_CHUNK_FRAMES : want;

        drc_pull(out, buf, n);
        if (!SDL_PutAudioStreamData(stream, buf, (int)(n * AUDIO_FRAME_BYTES))) {
            snprintf(out->fail_msg, sizeof(out->fail_msg), "%s", SDL_GetError());
            atomic_store_explicit(&out->device_failed, 1, memory_order_release);
            return;
        }
        want -= n;
    }
}

static int open_device(PcAudioOut *out, float gain, char *warn, size_t warn_size) {
    SDL_AudioSpec spec;

#ifdef PC_IOS
    /* SDL's CoreAudio backend reads this hint when it configures AVAudioSession; keep playback (silent switch
     * ignored) and no mixing with other apps. pc_ios_audio_session_start below registers our observers before
     * SDL's own interruption listener. */
    SDL_SetHintWithPriority(SDL_HINT_AUDIO_CATEGORY, "playback", SDL_HINT_DEFAULT);
#endif
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        set_err(warn, warn_size, "SDL audio: %s", SDL_GetError());
        return -1;
    }
    spec.format = SDL_AUDIO_S16;
    spec.channels = 2;
    spec.freq = (int)PC_SOUND_RATE;
#ifdef PC_IOS
    if (pc_ios_audio_session_start() != 0) {
        fprintf(stderr, "pc_game: ios audio: AVAudioSession setup failed; the run goes on with SDL's session\n");
    }
#endif
    out->stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, device_pull, out);
    if (out->stream == NULL) {
        set_err(warn, warn_size, "cannot open the audio device: %s", SDL_GetError());
#ifdef PC_IOS
        pc_ios_audio_session_stop();
#endif
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return -1;
    }
    out->ring_on = 1;
    out->device_opened = 1;
#ifdef PC_IOS
    if (pc_ios_audio_session_set_active(1) != 0) {
        fprintf(stderr, "pc_game: ios audio: AVAudioSession activation failed\n");
    }
#endif
    if ((gain != 1.0f && !SDL_SetAudioStreamGain(out->stream, gain)) ||
        !SDL_ResumeAudioStreamDevice(out->stream)) {
        set_err(warn, warn_size, "cannot start the audio device: %s", SDL_GetError());
        SDL_DestroyAudioStream(out->stream);
        out->stream = NULL;
        out->ring_on = 0;
        out->device_opened = 0;
#ifdef PC_IOS
        pc_ios_audio_session_stop();
#endif
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return -1;
    }
#ifdef _WIN32
    /* the Windows first-look log (m7-winwindow1, docs/pc-windows.md): the driver SDL chose (wasapi expected) and the device */
    fprintf(stderr, "pc_game: audio=%s device=%s\n", SDL_GetCurrentAudioDriver(),
            SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(out->stream)));
#endif
    return 0;
}

/* calloc's output with the target and the cap set (0 = the default target; else clamped to the option's range) */
static PcAudioOut *alloc_out(u32 target_frames) {
    PcAudioOut *out = calloc(1, sizeof(*out));

    if (out != NULL) {
        out->target = target_frames == 0 ? PC_AUDIO_TARGET_FRAMES
                      : target_frames < TARGET_MIN ? TARGET_MIN : target_frames > TARGET_MAX ? TARGET_MAX : target_frames;
        out->cap = 4u * out->target;
        out->drc.low = DRC_LOW;
    }
    return out;
}

static void close_device(PcAudioOut *out) {
    if (out->stream != NULL) {
        SDL_DestroyAudioStream(out->stream); /* stops the callback before it returns */
        out->stream = NULL;
#ifdef PC_IOS
        pc_ios_audio_session_stop();
#endif
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
    out->ring_on = 0;
}

PcAudioOut *pc_audio_open_with_gain(int want_device, u32 target_frames, PcWavOut *wav, float gain, char *warn, size_t warn_size) {
    PcAudioOut *out;

    if (warn != NULL && warn_size > 0) {
        *warn = 0;
    }
    if (!want_device && wav == NULL) {
        return NULL;
    }
    out = alloc_out(target_frames);
    if (out == NULL) {
        set_err(warn, warn_size, "out of memory");
        (void)pc_wav_close(wav);
        return NULL;
    }
    out->wav = wav;
    if (want_device) {
        /* a device that cannot open (warned) with no WAV leaves out as the null output (no stream, no WAV, ring off), not NULL:
         * installed, it still ticks the sequencer, so SsIsEos turns and GAME OVER ends without sound (P19, m7-pcplay10) */
        (void)open_device(out, gain, warn, warn_size);
    }
    return out;
}

PcAudioOut *pc_audio_open(int want_device, u32 target_frames, PcWavOut *wav, char *warn, size_t warn_size) {
    return pc_audio_open_with_gain(want_device, target_frames, wav, 1.0f, warn, warn_size);
}

PcAudioOut *pc_audio_open_null(void) {
    return alloc_out(0); /* no stream, no WAV, ring off: pc_audio_put only counts */
}

/* The producer side: what fits under the cap goes into the ring, the newest rest is dropped and counted. No lock, no SDL call. */
static void put_ring(PcAudioOut *out, const s16 *lr, u32 nframes) {
    AudioRing *ring = &out->ring;
    uint64_t head, used;
    u32 room, i;

    if (atomic_load_explicit(&out->device_failed, memory_order_acquire)) {
        if (!out->failure_reported) {
            out->failure_reported = 1;
            fprintf(stderr, "pc_game: audio: the device refused frames (%s): the device stops, the game runs on\n", out->fail_msg);
        }
        out->dropped += nframes;
        return;
    }
    head = atomic_load_explicit(&ring->head, memory_order_relaxed);
    used = head - atomic_load_explicit(&ring->tail, memory_order_acquire);
    room = used >= out->cap ? 0u : out->cap - (u32)used;
    if (room > nframes) {
        room = nframes;
    }
    for (i = 0; i < room; i++) {
        ring->frames[(head + i) & RING_MASK] = pack_frame(lr[2u * i], lr[2u * i + 1u]);
    }
    atomic_store_explicit(&ring->head, head + room, memory_order_release);
    out->dropped += nframes - room;
}

void pc_audio_put(PcAudioOut *out, const s16 *lr, u32 nframes) {
    if (out == NULL || nframes == 0) {
        return;
    }
    out->frames_in += nframes;
    if (out->wav != NULL) {
        (void)pc_wav_write(out->wav, lr, nframes);
    }
    if (out->ring_on) {
        put_ring(out, lr, nframes);
    }
}

/* The sink (sound_clock.h). render: the frames due, mixed by the software SPU (pc_spu_render) in chunks of
 * AUDIO_CHUNK_FRAMES, each put as it is mixed: the frame count and the bytes are the clock's, unchanged. */
static void sink_render(void *ctx, u32 nframes) {
    s16 buf[AUDIO_CHUNK_FRAMES * 2u];
    PcAudioOut *out = ctx;

    while (nframes > 0) {
        u32 n = nframes > AUDIO_CHUNK_FRAMES ? AUDIO_CHUNK_FRAMES : nframes;

        pc_spu_render(buf, n);
        pc_audio_put(out, buf, n);
        nframes -= n;
    }
}

/* cd_input: the decoded CD frames into the SPU's CD FIFO at the SPU's own CD volume (D9 S8: SsSetSerialVol sets it), passed back
 * unchanged; the frames the full FIFO refuses are counted. */
static void sink_cd_input(void *ctx, const s16 *lr, u32 nframes) {
    PcAudioOut *out = ctx;
    int16_t vol[2];
    u32 accepted;

    pc_spu_cd_volume(vol);
    accepted = pc_spu_cd_input(lr, nframes, vol[0], vol[1]);

    out->cd_in += nframes;
    out->cd_dropped += nframes - accepted;
}

/* seq_tick: one pass of the libsnd HLE's sequencer. The clock calls it after the render of the vblank interval it ends
 * (sound_clock.h), so a tick's events change the frames from the next one on. */
static void sink_seq_tick(void *ctx) {
    (void)ctx;
    pc_snd_seq_tick();
}

void pc_audio_install(PcAudioOut *out) {
    PcSoundSink sink;

    if (out == NULL) {
        return;
    }
    sink.ctx = out;
    sink.render = sink_render;
    sink.cd_input = sink_cd_input;
    sink.seq_tick = sink_seq_tick;
    pc_sound_set_sink(&sink);
    out->anchor_ticks = pc_clock_now();
    out->anchor_vblanks = pc_clock_vblanks();
}

void pc_audio_install_xa(PcAudioOut *out) {
    if (out == NULL) {
        return;
    }
    pc_xa_resampler_reset(&out->xa_resampler);
    pc_xa_sink_init(&out->xa, pc_xa_to_sound, NULL, &out->xa_resampler);
    pc_xa_sink_install(&out->xa);
    out->xa_on = 1;
}

PcAudioStats pc_audio_stats(const PcAudioOut *out) {
    PcAudioStats s;
    uint64_t tail;

    memset(&s, 0, sizeof(s));
    if (out == NULL) {
        return s;
    }
    /* tail before head: head only grows, so head - tail is never negative */
    tail = atomic_load_explicit(&out->ring.tail, memory_order_acquire);
    s.frames_in = out->frames_in;
    s.frames_device = tail;
    s.dropped = out->dropped;
    s.cd_in = out->cd_in;
    s.cd_dropped = out->cd_dropped;
    s.xa_sectors = out->xa.sectors;
    s.xa_reserved = out->xa.reserved;
    s.xa_frames = out->xa.frames;
    s.queued_bytes = (u32)((atomic_load_explicit(&out->ring.head, memory_order_acquire) - tail) * AUDIO_FRAME_BYTES);
    s.device = out->stream != NULL && !atomic_load_explicit(&out->device_failed, memory_order_acquire);
    s.target_frames = out->target;
    s.underruns = atomic_load_explicit(&out->drc.underruns, memory_order_relaxed);
    s.stalls = atomic_load_explicit(&out->drc.stalls, memory_order_relaxed);
    s.silent_frames = atomic_load_explicit(&out->drc.silent, memory_order_relaxed);
    s.play_frames = atomic_load_explicit(&out->drc.played, memory_order_relaxed);
    s.offband_frames = atomic_load_explicit(&out->drc.offband, memory_order_relaxed);
    s.ratio_min_ppm = atomic_load_explicit(&out->drc.rmin_ppm, memory_order_relaxed);
    s.ratio_max_ppm = atomic_load_explicit(&out->drc.rmax_ppm, memory_order_relaxed);
    s.ratio_ppm = atomic_load_explicit(&out->drc.r_ppm, memory_order_relaxed);
    s.ratio_mean_ppm = atomic_load_explicit(&out->drc.rmean_ppm, memory_order_relaxed);
    s.steady_min_ppm = atomic_load_explicit(&out->drc.steady_min_ppm, memory_order_relaxed);
    s.steady_max_ppm = atomic_load_explicit(&out->drc.steady_max_ppm, memory_order_relaxed);
    s.fill_mean_frames = atomic_load_explicit(&out->drc.fill_mean, memory_order_relaxed);
    s.fill_max_frames = atomic_load_explicit(&out->drc.fill_max, memory_order_relaxed);
    return s;
}

int pc_audio_close(PcAudioOut *out, int summary) {
    PcAudioStats s;
    int rc;

    if (out == NULL) {
        return 0;
    }
    if (out->xa_on) {
        /* the drive's default sink again (it counts and drops): no sector reaches the freed sink */
        pc_xa_sink_remove();
        out->xa_on = 0;
    }
    pc_sound_set_sink(NULL);
    close_device(out);
    if (summary) {
        PcCdStats cd;

        s = pc_audio_stats(out);
        pc_cd_get_stats(&cd);
        fprintf(stderr,
                "pc_game: audio: %" PRIu64 " frames over %" PRIu64 " ticks from tick %" PRIu64 " (%u vblanks); WAV data %u bytes; device %"
                PRIu64 " frames, %" PRIu64 " dropped; xa_to_sink %u (%u without a sink, %u filtered out), %u decoded (%" PRIu64
                " frames), %u reserved; CD in %" PRIu64 " frames, cd_dropped %" PRIu64 "\n",
                s.frames_in, (uint64_t)(pc_clock_now() - out->anchor_ticks), out->anchor_ticks,
                (unsigned)(pc_clock_vblanks() - out->anchor_vblanks),
                (unsigned)pc_wav_data_bytes(out->wav), s.frames_device, s.dropped,
                (unsigned)cd.xa_to_sink, (unsigned)cd.xa_default_drops, (unsigned)cd.xa_filtered_out, (unsigned)s.xa_sectors,
                s.xa_frames, (unsigned)s.xa_reserved, s.cd_in, s.cd_dropped);
        if (out->device_opened) {
            /* D9 S17's output part (docs/pc-port.md, "Output timing (D9 S17)"); the frames to ms at 44.1 a ms */
            fprintf(stderr,
                    "pc_game: audio: output: underruns %" PRIu64 ", stalls %" PRIu64 " (%" PRIu64 " silent frames), ratio %.4f..%.4f mean %.4f"
                    " (steady %.4f..%.4f; %" PRIu64 " ms outside 1 +-0.5 %%), latency target %.1f ms, fill mean %.1f ms, max %.1f ms (%" PRIu64
                    " frames played)\n",
                    s.underruns, s.stalls, s.silent_frames, s.ratio_min_ppm / 1e6, s.ratio_max_ppm / 1e6, s.ratio_mean_ppm / 1e6,
                    s.steady_min_ppm / 1e6, s.steady_max_ppm / 1e6, s.offband_frames * 10u / 441u, s.target_frames / 44.1,
                    s.fill_mean_frames / 44.1, s.fill_max_frames / 44.1, s.play_frames);
        }
    }
    rc = pc_wav_close(out->wav);
    free(out);
    return rc;
}

PcWavOut *pc_audio_wav(const PcAudioOut *out) {
    return out != NULL ? out->wav : NULL;
}

void pc_audio_test_pause(PcAudioOut *out, int paused) {
    if (out == NULL || out->stream == NULL) {
        return;
    }
    if (paused) {
        (void)SDL_PauseAudioStreamDevice(out->stream);
    } else {
        (void)SDL_ResumeAudioStreamDevice(out->stream);
    }
}

/* Drops everything queued in the ring and returns the device side's rate control to its start state, so a resumed
 * stream waits for the fresh prefill/fade instead of playing stale audio or jumping through a stale control window. */
static void reset_ring_and_drc(PcAudioOut *out) {
    AudioRing *ring = &out->ring;
    Drc *d = &out->drc;
    uint64_t head = atomic_load_explicit(&ring->head, memory_order_acquire);

    /* The producer is the game thread; tail moves to head so the queued frames count as taken by the device side
     * (frames_in = frames_device + queued + dropped stays true). */
    atomic_store_explicit(&ring->tail, head, memory_order_release);
    d->state = DRC_START;
    d->block_left = 0;
    d->ramp = 0;
    d->nblocks = 0;
    memset(d->fills, 0, sizeof(d->fills));
    d->fill_pos = 0;
    d->frac = 0.0;
    d->rate_i = 1.0;
    d->ratio = 1.0;
    memset(d->hist, 0, sizeof(d->hist));
    d->fill_sum = 0;
    d->fill_blocks = 0;
    d->steady_blocks = 0;
    d->ratio_sum = 0.0;
    atomic_store_explicit(&d->rmin_ppm, 0, memory_order_relaxed);
    atomic_store_explicit(&d->rmax_ppm, 0, memory_order_relaxed);
    atomic_store_explicit(&d->r_ppm, 0, memory_order_relaxed);
    atomic_store_explicit(&d->rmean_ppm, 0, memory_order_relaxed);
    atomic_store_explicit(&d->steady_min_ppm, 0, memory_order_relaxed);
    atomic_store_explicit(&d->steady_max_ppm, 0, memory_order_relaxed);
    atomic_store_explicit(&d->fill_mean, 0, memory_order_relaxed);
    atomic_store_explicit(&d->fill_max, 0, memory_order_relaxed);
}

void pc_audio_set_suspended(PcAudioOut *out, int suspended) {
    int on = suspended != 0;

    if (out == NULL || out->suspended == on) {
        return;
    }
    out->suspended = on;
    if (out->stream != NULL) {
        if (on) {
            (void)SDL_PauseAudioStreamDevice(out->stream);
            if (SDL_LockAudioStream(out->stream)) {
                reset_ring_and_drc(out);
                SDL_UnlockAudioStream(out->stream);
            } else {
                reset_ring_and_drc(out);
            }
            (void)SDL_ClearAudioStream(out->stream);
        } else {
            if (SDL_LockAudioStream(out->stream)) {
                reset_ring_and_drc(out);
                SDL_UnlockAudioStream(out->stream);
            } else {
                reset_ring_and_drc(out);
            }
            (void)SDL_ClearAudioStream(out->stream);
            if (!SDL_ResumeAudioStreamDevice(out->stream)) {
                fprintf(stderr, "pc_game: audio: resume after suspend: %s\n", SDL_GetError());
            }
        }
    } else if (out->ring_on) {
        reset_ring_and_drc(out);
    }
}

int pc_audio_set_gain(PcAudioOut *out, float gain) {
    if (out == NULL || out->stream == NULL) {
        return 0;
    }
    if (gain < 0.0f) gain = 0.0f;
    if (gain > 1.0f) gain = 1.0f;
    return SDL_SetAudioStreamGain(out->stream, gain) ? 0 : -1;
}

PcAudioOut *pc_audio_test_open_ring(void) {
    PcAudioOut *out = alloc_out(0);

    if (out != NULL) {
        out->ring_on = 1;
    }
    return out;
}

u32 pc_audio_test_drain(PcAudioOut *out, s16 *lr, u32 max) {
    if (out == NULL || out->stream != NULL || !out->ring_on || out->drc_test) {
        return 0; /* a device (or pc_audio_test_pull) has its own consumer: a second one would break the single-consumer rule */
    }
    return ring_pull(&out->ring, lr, max);
}

PcAudioOut *pc_audio_test_open_drc(u32 target_frames) {
    PcAudioOut *out = alloc_out(target_frames);

    if (out != NULL) {
        out->ring_on = 1;
        out->drc_test = 1;
    }
    return out;
}

void pc_audio_test_set_watermark(PcAudioOut *out, u32 low) {
    if (out != NULL && out->drc_test) {
        out->drc.low = low;
    }
}

u32 pc_audio_test_pull(PcAudioOut *out, s16 *lr, u32 n) {
    if (out == NULL || !out->drc_test) {
        return 0;
    }
    drc_pull(out, lr, n);
    return n;
}
