#ifndef PC_GPU_METAL_GPU_H
#define PC_GPU_METAL_GPU_H

#include "../gpu_front.h"
#include "../display.h"
#include "../flicker.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Provisional macOS Metal R1 GPU renderer (docs/design-2.0/renderer-macos.md, P3/R1). C-only interface: the
 * Objective-C++/Metal implementation is metal_gpu.mm. It keeps a 1 MiB 1x CPU VRAM shadow (uploads/fills/copies)
 * and N x N scaled VRAM textures (raw halfwords + rendered colour/mask); primitives render into the scaled colour
 * target from the GP0 stream. Compiled on macOS only. */

typedef struct PcMetalGpu PcMetalGpu;

typedef struct {
    int requested_scale;
    int scale;                  /* effective N after clamping */
    int policy_max_scale;       /* conservative device policy cap for gpu_scale, 1..8 */
    int default_scale;          /* conservative default gpu_scale when unset (4 desktop, 2 iPhone, 3 iPad) */
    char device_name[128];
    char clamp_reason[64];      /* why scale < requested, or empty */
    char policy_reason[64];     /* why the device policy is below 8, or empty */
} PcMetalGpuInfo;

/* R2 precise vertices/depth instrumentation (P4): the decoder's per-vertex lookups against the GTE vertex table
 * plus its depth attachment state. `lookups` counts vertices processed with precise vertices enabled; a miss falls
 * back to the integer screen word and depth 1.0 (far). */
typedef struct {
    int precise_vertices;       /* option: automatic on with the Metal R1 renderer, default 1 */
    float jitter_x, jitter_y;   /* sub-pixel jitter, PS1 screen pixels, applied in the renderer only */
    uint64_t lookups;
    uint64_t hits;
    uint64_t misses;
    uint32_t depth_width, depth_height; /* depth attachment size (scaled VRAM pixels) */
} PcMetalGpuR2Stats;

/* Creates the backend. mtl_device/mtl_queue are void* id<MTLDevice>/id<MTLCommandQueue> to share the presenter's
 * Metal device and queue (so display and drawing are ordered); both NULL creates its own. `requested_scale` is
 * clamped to 1..8, the device's 2D texture limit, a conservative device/working-set budget (cap_policy.h) and, if
 * Metal refuses a target allocation, retried at a lower scale (down to 1). NULL with a message on failure. */
PcMetalGpu *pc_metal_gpu_create(int requested_scale, void *mtl_device, void *mtl_queue, char *err, size_t err_size);
void pc_metal_gpu_info(const PcMetalGpu *g, PcMetalGpuInfo *out);
void pc_metal_gpu_close(PcMetalGpu *g);

/* Mirrors gpu_soft_reset: clears VRAM (scaled textures and 1x shadow), state and pending commands. */
void pc_metal_gpu_reset(PcMetalGpu *g);
/* GP0/GP1 words (the same stream the software GPU shadow receives); commands are queued until flush/present. */
void pc_metal_gpu_gp0(PcMetalGpu *g, const u32 *words, u32 count);
void pc_metal_gpu_gp1(PcMetalGpu *g, u32 word);
/* Encodes and commits the queued commands. wait_completed waits for the GPU (tests/capture); otherwise only until
 * scheduled so the shared presenter queue orders the display pass after the drawing. 0, or -1 with a message. */
int pc_metal_gpu_flush(PcMetalGpu *g, int wait_completed, char *err, size_t err_size);

/* For the presenter's GPU display pass: the scaled colour (RGBA8) and raw (RGBA8 halfword encoding) MTLTextures. */
void *pc_metal_gpu_color_texture(PcMetalGpu *g);
void *pc_metal_gpu_raw_texture(PcMetalGpu *g);
/* P6 temporal inputs (MetalFX Temporal): the R2 depth texture (Depth32Float, N x N VRAM) and the auxiliary
 * temporal texture (RGBA16Float, N x N VRAM: R reactive mask, G/B object-motion PS1-pixel delta, A has_motion).
 * The auxiliary texture is allocated only when temporal inputs are enabled (option-off keeps today's allocations).
 * On allocation failure set_temporal_inputs retries at a lower scale (down to 1x) and returns -1 if it still
 * cannot allocate; the caller then disables temporal upscaling. Returns 0 on success. */
void *pc_metal_gpu_depth_texture(PcMetalGpu *g);
void *pc_metal_gpu_aux_texture(PcMetalGpu *g);
int pc_metal_gpu_set_temporal_inputs(PcMetalGpu *g, int enabled);
int pc_metal_gpu_get_temporal_inputs(const PcMetalGpu *g);
/* Increments each time a flush submitted queued commands (one new game-pass picture), so the presenter can avoid
 * advancing a temporal scaler twice for the 60 Hz presentation of one 30 Hz game pass. */
uint64_t pc_metal_gpu_frame_serial(const PcMetalGpu *g);
/* The current GP1 display area in 1x VRAM coordinates (same rules as pc_display_area). */
void pc_metal_gpu_display_area(const PcMetalGpu *g, PcDisplayArea *out);

/* The 1x CPU shadow (1 MiB halfwords) and its FNV-1a hash (same as gpu_soft_vram_hash). Updates cover resets,
 * fills, uploads and copies (primitive draws live only in the GPU colour target). */
const u16 *pc_metal_gpu_shadow(const PcMetalGpu *g);
u32 pc_metal_gpu_shadow_hash(const PcMetalGpu *g);

/* R2 (P4): precise sub-pixel positions and per-vertex depth from the GTE vertex table (src/pc/gte/gte.c). The
 * option is automatic when the Metal R1 renderer is active (default 1); disabling it restores the integer-word
 * fallback for parity tests. Jitter is added to hit vertices only in this renderer path, never to GTE results.
 * The depth attachment is Depth32Float at N x N VRAM size; Metal NDC z is [0,1] with 0 = near and 1 = far,
 * mapped from per-vertex SZ3 / 65535, and fragments without a table hit write 1.0. The depth compare is Always
 * (colour keeps the game's painter order until the flicker options), depth writes are enabled. */
void pc_metal_gpu_set_precise_vertices(PcMetalGpu *g, int enabled);
int pc_metal_gpu_get_precise_vertices(const PcMetalGpu *g);

/* P5 flicker fixes (flicker.h): F1 near-plane clipping of rejected/saturated primitives and F2 depth-tested opaque
 * 3D. Off by default; disabled (effective mode 0) when R2 precise vertices are off, so a software/fallback path
 * keeps today's painter order and pixels. */
void pc_metal_gpu_set_fix_flicker(PcMetalGpu *g, u32 mode);
u32 pc_metal_gpu_get_fix_flicker(const PcMetalGpu *g);
/* Drain the PC-side captured-primitive list into the queued command list (called by DrawOTag's ot_end hook). */
void pc_metal_gpu_ot_end(PcMetalGpu *g);

typedef struct {
    u32 requested;
    u32 effective;
    uint64_t f1_captures;
    uint64_t f1_clipped;
    uint64_t f1_dropped;
    uint64_t f2_depth_tested;
    uint64_t f2_painter;
} PcMetalGpuFlickerStats;
void pc_metal_gpu_flicker_stats(const PcMetalGpu *g, PcMetalGpuFlickerStats *out);
void pc_metal_gpu_set_jitter(PcMetalGpu *g, float jx, float jy);
void pc_metal_gpu_get_jitter(const PcMetalGpu *g, float *jx, float *jy);
void pc_metal_gpu_r2_stats(const PcMetalGpu *g, PcMetalGpuR2Stats *out);
/* Offscreen depth readback for tests: flush/wait, then copy the N x N scaled depth attachment (gpu_front_scale_w/h
 * floats row-major) into out. `out_count` must be at least width*height. 0, or -1 with a message. */
int pc_metal_gpu_capture_depth(PcMetalGpu *g, float *out, size_t out_count, char *err, size_t err_size);

/* Offscreen display capture (tests): flush/wait, render the current display area stretched into out_w x out_h,
 * read it back and convert to RGB24. `rgb` holds out_w*out_h*3 bytes. 0, or -1 with a message. */
int pc_metal_gpu_capture_display(PcMetalGpu *g, u32 out_w, u32 out_h, int filter_linear, u8 *rgb, size_t rgb_size,
                                 char *err, size_t err_size);
/* Offscreen auxiliary temporal texture capture (tests): flush/wait, copy the N x N auxiliary texture (RGBA16Float,
 * decode half to float) into out, out_count must be at least width*height*4. 0, or -1 with a message. */
int pc_metal_gpu_capture_aux(PcMetalGpu *g, float *out, size_t out_count, char *err, size_t err_size);

#ifdef __cplusplus
}
#endif

#endif /* PC_GPU_METAL_GPU_H */
