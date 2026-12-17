#ifndef PC_SDL_AUDIO_H
#define PC_SDL_AUDIO_H

/* The sound output of pc_game (D9 S7; docs/pc-port.md, "Sound output (D9 S7)"): one 44,100 Hz s16 stereo sink with two optional
 * destinations, an SDL3 audio device stream (--window without --no-audio) and a WAV file (--audio-wav, src/pc/runtime/wav_out.c,
 * SDL-free). It is installed as the sound clock's sink (sound_clock.h): the game thread renders the frames due under the virtual
 * clock and puts them here. Virtual time never waits on the device: a put never blocks and never calls SDL audio.
 *
 * [A] The game thread and the device share one lock-free single-producer/single-consumer ring (C11 atomics, no mutex). The game
 * thread writes frames into it; the device side is the SDL stream callback, on SDL's audio thread, which hands the device what it
 * asks for. Chosen over a device-side pump thread: SDL already runs a thread that knows how much it needs, and the callback adds
 * no thread of ours. A stream that refuses frames in the callback only raises a flag: the game thread reports it once and drops
 * from then on; the stream is destroyed in pc_audio_close, never in the callback.
 *
 * [A] D9 S17, output timing (docs/pc-port.md, "Output timing (D9 S17)"): the device side resamples the ring by a ratio that follows
 * the ring's fill level (dynamic rate control), so a slow game gives slower, lower audio instead of gaps; the trough of the fill is
 * held at a target (default PC_AUDIO_TARGET_FRAMES), playing starts at the prefill (target + 2 vblanks), the ratio stays in
 * 0.5..1.05, and below that (a long stall) the output fades out and back in around a counted, silent stall. Nothing of it reaches
 * the game thread, the sink or the WAV: virtual time never waits on the device.
 *
 * [A] A full ring drops the newest frames: the ring holds at most its cap (4 x the target; PC_AUDIO_QUEUE_CAP_FRAMES at the
 * default), a put adds only what fits under the cap and the rest is counted (pc_audio_stats().dropped) and not played. The WAV is
 * written before the ring and always gets every frame. Dropping the newest keeps the queued audio continuous and the latency
 * bounded by the cap.
 *
 * No SDL type in this header (video.h's rule). The output is native state (C3). */

#include "common.h"
#include "ps1ptr.h"
#include "wav_out.h"

#ifdef PC_IOS
#include "ios_runtime.h"
#endif

#include <stddef.h>
#include <stdint.h>

#define PC_AUDIO_TARGET_FRAMES 2940u         /* the default trough target: 4 vblanks, 66.7 ms at 44,100 Hz */
#define PC_AUDIO_QUEUE_CAP_FRAMES (4u * PC_AUDIO_TARGET_FRAMES) /* the default cap: 11,760 frames, 267 ms */
#define PC_AUDIO_LATENCY_MS_MIN 20u          /* pc_game --audio-latency MS: the target as MS x 44.1 frames */
#define PC_AUDIO_LATENCY_MS_MAX 180u

typedef struct PcAudioOut PcAudioOut;

typedef struct PcAudioStats {
    uint64_t frames_in;     /* frames put (rendered by the sink) */
    uint64_t frames_device; /* frames the device side took off the ring */
    uint64_t dropped;       /* frames the full ring (or a failed device) had no room for */
    uint64_t cd_in;         /* CD input frames offered to the SPU CD FIFO (pc_sound_cd_input through this sink) */
    uint64_t cd_dropped;    /* of cd_in: the frames the SPU CD FIFO refused (it was full) */
    uint64_t xa_frames;     /* XA frames decoded (per channel, at the sector's rate) by pc_audio_install_xa's sink */
    u32 xa_sectors;         /* XA sectors that sink decoded */
    u32 xa_reserved;        /* XA sectors it skipped: reserved coding byte */
    u32 queued_bytes;       /* the ring now: frames put and not yet taken, x 4 (frames_in = frames_device + queued + dropped
                             * while a device is open and has not failed) */
    int device;             /* 1 while a device is open and has not failed */
    /* D9 S17, the device side (written by the consumer; 0 while nothing has played) */
    u32 target_frames;      /* the trough target; the cap is 4 x it and the prefill it + 1,470 (2 vblanks) */
    uint64_t underruns;     /* times the resampler needed an input frame and the ring had none, outside a fade (each then fades
                             * out like a stall and is counted in stalls too) */
    uint64_t stalls;        /* ramped stops: the ring under the watermark, a fade out, silence until the prefill */
    uint64_t silent_frames; /* device frames of silence in those stalls (the start's prefill not counted) */
    uint64_t play_frames;   /* device frames played (fades included) */
    uint64_t offband_frames;/* of play_frames: those played at a ratio below 0.995 or above 1.005 */
    u32 ratio_min_ppm;      /* the ratio's minimum and maximum over the playing blocks, in millionths */
    u32 ratio_max_ppm;
    u32 ratio_ppm;          /* the ratio of the last block */
    u32 ratio_mean_ppm;     /* the mean over the playing blocks: the game's rate over the device's when nothing stalled */
    u32 steady_min_ppm;     /* the steady band: minimum and maximum over the blocks 10 s or more after the last (re)start */
    u32 steady_max_ppm;
    u32 fill_mean_frames;   /* the fill at the playing blocks' starts: mean and maximum */
    u32 fill_max_frames;
} PcAudioStats;
NATIVE_ONLY(PcAudioStats);

/* Opens the device when want_device is set (SDL's audio subsystem; SDL_HINT_AUDIO_DRIVER picks the driver) and takes ownership of
 * wav (NULL = no WAV). target_frames is the device side's trough target (0 = PC_AUDIO_TARGET_FRAMES; else at least 882, at most
 * 7,938: --audio-latency's range). A device that cannot open is reported in warn (when warn_size > 0) and the output runs on
 * without it; with no WAV either, that is the null output (pc_audio_open_null's state), so the sequencer still ticks once it is
 * installed (P19: SsIsEos turns, GAME OVER ends). Returns NULL, owning nothing, when neither a device nor a WAV was asked for
 * (no sink to install), or when out of memory. */
PcAudioOut *pc_audio_open(int want_device, u32 target_frames, PcWavOut *wav, char *warn, size_t warn_size);
/* Apply gain to the SDL output stream only; WAV and sequencer use the original samples. */
PcAudioOut *pc_audio_open_with_gain(int want_device, u32 target_frames, PcWavOut *wav, float gain, char *warn, size_t warn_size);

/* The null output (pc_game --no-audio; docs/pc-port.md, "Sound output (D9 S7)"): neither a device nor a WAV. Installed like any
 * output, it renders the frames due through pc_spu_render, counts them and discards them, and ticks the sequencer at the same
 * points as a WAV or a device would, so a run without sound keeps the sound clock's pace (SsIsEos turns, the game-over jingle
 * ends). NULL only when out of memory. */
PcAudioOut *pc_audio_open_null(void);

/* Puts nframes frames (2 x nframes s16): all to the WAV, as many as fit under the cap into the ring. Never blocks; game thread
 * only (the one producer). */
void pc_audio_put(PcAudioOut *out, const s16 *lr, u32 nframes);

/* Installs out as the sound clock's sink: render = the frames due, mixed by pc_spu_render, into pc_audio_put; cd_input =
 * pc_spu_cd_input at the SPU's current CD volume (pc_spu_cd_volume: as SsSetSerialVol last set it, 0 after pc_spu_reset), the
 * refused frames counted in cd_dropped; seq_tick = pc_snd_seq_tick (after the render
 * of its vblank interval: sound_clock.h). The summary's ticks and vblanks count from here: after pc_sound_reset() just
 * before, the frames put are exactly floor(ticks x 49 / 10). */
void pc_audio_install(PcAudioOut *out);

/* D9 S15: installs out's own XA sink as the drive's (pc_cd_set_xa_sink): a PcXaSink (xa.h) with no raw callback, out =
 * pc_xa_to_sound with out's own PcXaResampler (reset here). So an audio sector the drive routes is decoded, mixed by the CdMix
 * volumes (pc_xa_mix), resampled to 44,100 Hz and given to pc_sound_cd_input, i.e. this output's cd_input (pc_audio_install):
 * the SPU's CD FIFO at the SPU's CD volume. psx-spx: the CD audio reaches the mix through the SPU's CD input volume; no other
 * level is applied. pc_audio_close puts the drive's default sink back first. Call after pc_audio_install; NULL is allowed. */
void pc_audio_install_xa(PcAudioOut *out);

/* Removes the sink (the frames due are rendered first), closes the device (its callback has stopped when this returns) and the
 * WAV (its final sizes), frees out. When summary is set, prints one line to stderr: frames, virtual ticks since the install, the
 * install tick (its remainder mod 150 is the vblank phase), vblanks since the install, WAV data bytes, device frames, dropped
 * frames, then the XA counters (D9 S15): the drive's xa_to_sink (pc_cd_get_stats, since the last CdInit) with its default-sink
 * drops and filtered-out sectors, the sectors and frames the XA sink decoded and the reserved ones, and the CD input frames
 * offered to the SPU with cd_dropped; then, when a device was opened, a second line, the output (D9 S17): underruns, stalls with
 * their silent frames, the ratio's minimum, maximum and mean, its steady band, the time played outside 1 +-0.5 %, the latency
 * target and the fill's mean and maximum. 0, or -1 if the WAV close failed. NULL is allowed. */
int pc_audio_close(PcAudioOut *out, int summary);

PcAudioStats pc_audio_stats(const PcAudioOut *out);
PcWavOut *pc_audio_wav(const PcAudioOut *out);

/* Test hooks (pc_selftest). pause / resume the device so the ring does not drain (the never-block check). open_ring: an output
 * with the ring and no device (free it with pc_audio_close); drain is then its one consumer, run on a thread of the test, and
 * takes up to max frames into lr (2 x max s16); 0 for an output with a device (its callback is the consumer).
 * open_drc: an output with the ring and the device side's rate control but no device (target_frames as pc_audio_open's); pull is
 * then its one consumer, exactly the callback's work for a request of n frames: always n frames into lr (2 x n s16), silence
 * included. Deterministic: no clock, no SDL. drain on it returns 0, pull on any other output 0. set_watermark replaces its
 * watermark (DRC_LOW) so the test can reach the underrun path, which the watermark otherwise rules out. */
void pc_audio_test_pause(PcAudioOut *out, int paused);
/* Lifecycle suspension (iOS background/interruption, issue #26): pauses the device stream, drops queued ring/stream
 * data and resets the rate control; resuming clears stale data and unpauses the stream. Safe on the null/test
 * outputs too (the ring is cleared); idempotent. */
void pc_audio_set_suspended(PcAudioOut *out, int suspended);
/* Live gain change on the device stream (iOS settings volume/mute, issue #34): 1.0 is full volume, 0.0 silent.
 * Safe on the null/WAV sinks (no device stream: no-op); returns 0 or -1 with SDL's error. */
int pc_audio_set_gain(PcAudioOut *out, float gain);
PcAudioOut *pc_audio_test_open_ring(void);
u32 pc_audio_test_drain(PcAudioOut *out, s16 *lr, u32 max);
PcAudioOut *pc_audio_test_open_drc(u32 target_frames);
u32 pc_audio_test_pull(PcAudioOut *out, s16 *lr, u32 n);
void pc_audio_test_set_watermark(PcAudioOut *out, u32 low);

#endif
