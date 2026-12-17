#ifndef PC_GPU_METAL_PRESENTER_H
#define PC_GPU_METAL_PRESENTER_H

#include "../presenter.h"
#include "../display.h"
#include "../temporal.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Provisional macOS Metal presenter for the existing software GPU picture (issue #18;
 * docs/design-2.0/renderer-macos.md). C-only interface: Objective-C++/Metal types stay in metal_presenter.mm.
 * The existing SDL_Renderer path in src/pc/sdl/video.c remains the default; nothing here is compiled on
 * non-Apple platforms. */

typedef struct PcMetalPresenter PcMetalPresenter;

typedef struct {
    int available;                  /* a Metal device exists */
    char device_name[128];
    char family[64];                /* highest reported GPU family, e.g. "apple9", "metal3", "mac2" */
    char architecture[16];          /* executable slice: "arm64" or "x86_64" */
    char gpu_kind[16];              /* "apple", "intel", "amd", "unknown" or "none" */
    int unified_memory;
    uint64_t recommended_working_set;
    uint32_t max_texture_dim;       /* conservative 2D texture limit used by the R1 scale policy */
    int max_gpu_scale;              /* conservative R1 gpu_scale cap, 1..8 */
    int default_gpu_scale;          /* conservative default R1 gpu_scale (4 desktop, 2 iPhone, 3 iPad) */
    char scale_reason[64];          /* why the cap is conservative, or empty */
    int metal_fx_spatial;           /* MTLFXSpatialScalerDescriptor supportsDevice: */
    int metal_fx_temporal;          /* MTLFXTemporalScalerDescriptor supportsDevice: */
    int metal_fx_temporal_reactive; /* MetalFX Temporal reactive mask (macOS 14.4+ / iOS 17.4+) */
    char reason[256];               /* why unavailable, or why MetalFX is off */
} PcMetalCaps;

/* Pure Metal capability probe (no window): fills `out`; never fails. */
void pc_metal_query_caps(PcMetalCaps *out);
int pc_metal_available(void);
/* Upscaler capability/choice snapshot for the Metal presenter path (issue #19): FSR 1 is the on-device MSL pass;
 * MetalFX Spatial/Temporal need macOS 13+ / iOS 16+ with supportsDevice: (iOS Simulator SDK has no MetalFX
 * framework, so the simulator build greys them); FSR 2.3/3.1, MetalFX Temporal and DLSS are listed greyed with
 * their reasons (docs/design-2.0/renderer-macos.md). Callable without a window; never fails. */
void pc_metal_query_upscaler_caps(PcUpscalerCaps *out, PcUpscaler selected, PcUpscalerQuality quality);

/* Creates the CAMetalLayer view on an SDL_WINDOW_METAL window through SDL_Metal_CreateView/GetLayer, its render
 * pipeline (precompiled presenter.metallib if present, else the embedded MSL source) and sampler. NULL with a
 * message on failure; the caller destroys the window. */
PcMetalPresenter *pc_metal_presenter_create(void *sdl_window, const PcPresenterConfig *config, char *err, size_t err_size);
/* Sets the CAMetalLayer drawableSize in backing pixels (window resize / Retina scale change). 0, or -1. */
int pc_metal_presenter_resize(PcMetalPresenter *p, u32 width, u32 height, char *err, size_t err_size);
/* Desktop fullscreen (SDL_SetWindowFullscreen) and drawable-size sync. 0, or -1 with SDL's error. */
int pc_metal_presenter_set_fullscreen(PcMetalPresenter *p, int fullscreen, char *err, size_t err_size);
/* Uploads the RGB24 picture to a Metal texture and encodes the fullscreen-quad draw into the next drawable
 * (black clear for letterbox bars). No CPU readback. When the window has no drawable (minimised/occluded)
 * returns 0 with nothing pending and present does nothing. */
int pc_metal_presenter_render(PcMetalPresenter *p, const u8 *rgb, u32 w, u32 h, char *err, size_t err_size);
/* R1 GPU display path: draws the display area of the Metal GPU renderer's scaled VRAM textures (color is RGBA8
 * expanded 15-bit colour, raw is the RGBA8-encoded halfword image for 24-bit modes) with the same fit/filter and
 * black letterbox as the software picture path, without any CPU upload/readback. The textures are void*
 * id<MTLTexture> handles from metal_gpu.h. 0, or -1 with a message. */
int pc_metal_presenter_render_gpu(PcMetalPresenter *p, void *color_texture, void *raw_texture, const PcDisplayArea *area,
                                  char *err, size_t err_size);
/* P6 GPU display path with the R2 depth and R1 temporal auxiliary textures for MetalFX Temporal. frame_serial is
 * pc_metal_gpu_frame_serial(): an unchanged serial reuses the previous temporal output for the second 60 Hz
 * presentation of one game pass. Missing depth/aux or unavailability of MetalFX Temporal falls back safely. */
int pc_metal_presenter_render_gpu_ex(PcMetalPresenter *p, void *color_texture, void *raw_texture, void *depth_texture,
                                     void *aux_texture, const PcDisplayArea *area, uint64_t frame_serial,
                                     char *err, size_t err_size);
/* P6 temporal state: the latest game-pass camera/jitter/reset snapshot, and changes of the selected upscaler
 * (safe invalidation of history). set_upscaler returns 0, or -1 with a message. */
void pc_metal_presenter_set_temporal_frame(PcMetalPresenter *p, const PcTemporalFrame *frame);
int pc_metal_presenter_set_upscaler(PcMetalPresenter *p, PcUpscaler upscaler, char *err, size_t err_size);
/* P6 quality/resize policy: compute the internal temporal render size for a display area and the current drawable,
 * and convert a normalized input-pixel jitter offset to PS1 screen pixels for pc_metal_gpu_set_jitter. */
int pc_metal_presenter_temporal_layout(const PcMetalPresenter *p, const PcDisplayArea *area, u32 *in_w, u32 *in_h,
                                        u32 *out_w, u32 *out_h);
void pc_metal_presenter_temporal_jitter_ps1(const PcMetalPresenter *p, const PcDisplayArea *area, double jx,
                                            double jy, double *ps1_x, double *ps1_y);
/* P6 diagnostics: whether the created temporal scaler could enable the reactive mask (macOS 14.4+). */
int pc_metal_presenter_temporal_reactive_mask(const PcMetalPresenter *p);
/* Lifecycle suspend/resume (issue #26): suspended releases any pending drawable/command buffer and makes render/
 * present no-ops until resumed; resume releases stale state and resyncs the drawable size for the next frame. */
void pc_metal_presenter_set_suspended(PcMetalPresenter *p, int suspended);
/* Drops the software-path RGBA upload scratch buffer (rebuilt on demand) for an iOS memory warning. */
void pc_metal_presenter_low_memory(PcMetalPresenter *p);
/* Commits the command buffer encoded by render and presents its drawable; waits only until scheduled. 0 or -1. */
int pc_metal_presenter_present(PcMetalPresenter *p, char *err, size_t err_size);
const char *pc_metal_presenter_device(const PcMetalPresenter *p);
/* Metal handles (void* id<MTLDevice> / id<MTLCommandQueue>) so the R1 GPU renderer can share the presenter's device
 * and queue: drawing and the display pass are then ordered on one queue. NULL when unavailable. */
void *pc_metal_presenter_device_handle(PcMetalPresenter *p);
void *pc_metal_presenter_queue_handle(PcMetalPresenter *p);
/* Releases the Metal objects and destroys the SDL Metal view (before SDL_DestroyWindow). NULL is fine. */
void pc_metal_presenter_close(PcMetalPresenter *p);

#ifdef __cplusplus
}
#endif

#endif /* PC_GPU_METAL_PRESENTER_H */
