#ifndef PC_GPU_PRESENTER_H
#define PC_GPU_PRESENTER_H

#include "common.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Presentation helpers shared by the SDL3 window and the provisional macOS Metal presenter (issue #18;
 * docs/design-2.0/renderer-macos.md). Pure C, no SDL or Metal types: the tests exercise selection, fit, sizing,
 * filtering, pacing and RGB packing directly. The default remains the existing SDL_Renderer path. */

typedef enum {
    PC_PRESENTER_AUTO = 0,      /* the default: the existing SDL_Renderer path */
    PC_PRESENTER_SDL = 1,       /* explicitly the existing SDL_Renderer path */
    PC_PRESENTER_METAL = 2      /* provisional opt-in macOS Metal presenter (--presenter metal / presenter=metal) */
} PcPresenterKind;

typedef enum {
    PC_PRESENTER_FILTER_NEAREST = 0,
    PC_PRESENTER_FILTER_LINEAR = 1
} PcPresenterFilter;

typedef enum {
    PC_PRESENTER_FIT_4_3 = 0,   /* SDL letterbox: preserve the picture's aspect ratio, black bars */
    PC_PRESENTER_FIT_INTEGER = 1,
    PC_PRESENTER_FIT_STRETCH = 2
} PcPresenterFit;

typedef enum {
    PC_UPSCALER_OFF = 0,
    PC_UPSCALER_FSR1 = 1,               /* FSR 1 EASU + RCAS full-screen pass (Metal presenter) */
    PC_UPSCALER_METALFX_SPATIAL = 2,    /* macOS 13+ MTLFXSpatialScaler (Metal presenter) */
    PC_UPSCALER_METALFX_TEMPORAL = 3    /* macOS 13+ MTLFXTemporalScaler (Metal R1/R2 path, reactive mask 14.4+) */
} PcUpscaler;

typedef enum {
    PC_UPSCALER_QUALITY_NATIVE = 0,     /* Native/AA: 1.0x, render at output resolution */
    PC_UPSCALER_QUALITY_QUALITY = 1,    /* 1.5x */
    PC_UPSCALER_QUALITY_BALANCED = 2,   /* 1.7x */
    PC_UPSCALER_QUALITY_PERFORMANCE = 3,/* 2.0x */
    PC_UPSCALER_QUALITY_ULTRA_PERFORMANCE = 4 /* 3.0x */
} PcUpscalerQuality;

#define PC_UPSCALER_DEFAULT_QUALITY PC_UPSCALER_QUALITY_QUALITY

typedef struct {
    PcPresenterKind kind;
    PcPresenterFilter filter;
    PcPresenterFit fit;
    PcUpscaler upscaler;                /* default off: the Metal presenter draws the picture unchanged */
    PcUpscalerQuality upscaler_quality; /* render-resolution scale; meaningful with the scaled GPU renderer (R1) */
} PcPresenterConfig;

typedef struct {
    int x, y;
    int w, h;
} PcPresenterRect;

/* "auto" (default), "sdl" (also "default") or "metal"; 0, or -1 for an unknown name. NULL is invalid. */
int pc_presenter_parse(const char *text, PcPresenterKind *out);
const char *pc_presenter_kind_name(PcPresenterKind kind);
const char *pc_presenter_filter_name(PcPresenterFilter filter);
const char *pc_presenter_fit_name(PcPresenterFit fit);

/* A non-empty CLI value wins over the config value; an absent/empty configuration selects auto (the SDL path).
 * Unknown values fall back to auto, as the config parser does for invalid entries. */
PcPresenterKind pc_presenter_select(const char *config_value, const char *cli_value);
/* The backend actually opened: auto and sdl both mean the existing SDL_Renderer path; metal is the new path. */
PcPresenterKind pc_presenter_resolve(PcPresenterKind kind);
/* Whether this build/platform can even try the choice: metal is compiled on macOS only. */
int pc_presenter_kind_supported(PcPresenterKind kind);

/* Destination rectangle in drawable (backing) pixels for a picture scaled into a drawable. Mirrors SDL's logical
 * presentation math: 4:3 letterbox preserves the picture's aspect ratio and centres it with bars, integer scales
 * in whole multiples (at least 1, overflowing and clipping when the drawable is smaller than the picture), and
 * stretch fills the drawable. No area for an empty picture or drawable. */
PcPresenterRect pc_presenter_fit_rect(u32 pic_w, u32 pic_h, u32 draw_w, u32 draw_h, PcPresenterFit fit);
/* Backing-pixel size from window points and a backing scale (Retina: 2.0); each axis is at least 1. */
void pc_presenter_drawable_size(u32 window_w, u32 window_h, float scale, u32 *draw_w, u32 *draw_h);

/* Pack the frontend's RGB24 rows into RGBA8 (alpha 255) for Metal's texture upload; returns w*h*4, or 0 if the
 * destination is too small. */
size_t pc_presenter_pack_rgba(const u8 *rgb, u32 w, u32 h, u8 *rgba, size_t size);

/* Upscaler selection (CLI/config, provisional issue #19/#23). Off is the default and keeps the existing path unchanged.
 * "off", "fsr1", "metalfx-spatial" or "metalfx-temporal"; 0, or -1 for an unknown name. NULL is invalid. */
int pc_upscaler_parse(const char *text, PcUpscaler *out);
const char *pc_upscaler_name(PcUpscaler upscaler);
const char *pc_upscaler_label(PcUpscaler upscaler);
/* "native", "quality", "balanced", "performance" or "ultra-performance"; 0, or -1. NULL is invalid. */
int pc_upscaler_quality_parse(const char *text, PcUpscalerQuality *out);
const char *pc_upscaler_quality_name(PcUpscalerQuality quality);
const char *pc_upscaler_quality_label(PcUpscalerQuality quality);
/* CLI (non-empty, valid) wins over config; invalid values fall back to off or PC_UPSCALER_DEFAULT_QUALITY. */
PcUpscaler pc_upscaler_select(const char *config_value, const char *cli_value);
PcUpscalerQuality pc_upscaler_quality_select(const char *config_value, const char *cli_value);
/* Internal render scale of a quality level (Native/AA 1.0, Quality 1.5, Balanced 1.7, Performance 2.0,
 * Ultra Performance 3.0) and the internal resolution an output size implies, at least 1 and at most the output. */
float pc_upscaler_quality_scale(PcUpscalerQuality quality);
void pc_upscaler_quality_internal_size(u32 out_w, u32 out_h, PcUpscalerQuality quality, u32 *in_w, u32 *in_h);

/* Capability/choice snapshot for the future in-game options menu: every entry stays listed, unsupported ones greyed
 * with a reason (docs/design-2.0/renderer-macos.md). Host probes refine availability; pc_upscaler_caps_init fills
 * the build-level defaults and the always-greyed entries. */
#define PC_UPSCALER_REASON_MAX 256
#define PC_UPSCALER_MENU_MAX 8

typedef struct {
    int option;                         /* PcUpscaler value, or -1 when listed greyed only */
    char id[24];                        /* config/CLI name, where selectable */
    char label[32];                     /* menu label */
    int selectable;                     /* compiled into this build */
    int available;                      /* this host/device can run it now */
    char reason[PC_UPSCALER_REASON_MAX];/* why unavailable, or empty */
} PcUpscalerMenuEntry;

typedef struct {
    int count;
    PcUpscalerMenuEntry entries[PC_UPSCALER_MENU_MAX];
    PcUpscaler selected;                /* caller's requested upscaler */
    PcUpscalerQuality quality;
    float quality_scale;                /* selected quality's scale */
    int quality_fixed;                  /* 1: current picture path has a fixed internal resolution */
    char quality_reason[PC_UPSCALER_REASON_MAX];
    int metalfx_temporal_reactive;      /* host probe: MetalFX Temporal reactive mask available (macOS 14.4+) */
    /* Host capability info exposed for the menu/diagnostics (issue #24): arch/GPU kind and the R1 gpu_scale cap. */
    char architecture[16];              /* "arm64" or "x86_64" */
    char gpu_kind[16];                  /* "apple", "intel", "amd", "unknown" or "none" */
    int unified_memory;
    unsigned long long recommended_working_set;
    unsigned int max_texture_dim;
    int max_gpu_scale;                  /* conservative R1 gpu_scale cap, 1..8 (0 = not probed) */
    int default_gpu_scale;              /* conservative default R1 gpu_scale when unset (0 = not probed) */
    char gpu_scale_reason[64];
} PcUpscalerCaps;

/* 1 when the upscaler needs the R1 Metal GPU renderer with R2 depth/motion inputs (MetalFX Temporal). */
int pc_upscaler_needs_gpu_renderer(PcUpscaler upscaler);
void pc_upscaler_caps_init(PcUpscalerCaps *out, PcUpscaler selected, PcUpscalerQuality quality);
/* Entry for a selectable option, or NULL when it is not in the list (caps may be NULL). */
PcUpscalerMenuEntry *pc_upscaler_caps_entry(PcUpscalerCaps *caps, PcUpscaler option);
const PcUpscalerMenuEntry *pc_upscaler_caps_entry_const(const PcUpscalerCaps *caps, PcUpscaler option);

/* The absolute 60 Hz presentation pacing of pc_video_present, shared with the Metal path. The caller sleeps
 * pc_presenter_pacer_delay_ns (plus late_ns when set), samples present_start_ns, presents, samples last_ns and calls
 * pc_presenter_pacer_finish. The arithmetic is the existing video.c schedule unchanged. */
#define PC_PRESENTER_FRAME_NS (1000000000ull / 60u)
#define PC_PRESENTER_MIN_GAP_NS 15000000ull
#define PC_PRESENTER_MAX_LAG_NS (2 * PC_PRESENTER_FRAME_NS)
#define PC_PRESENTER_HISTORY 8

typedef struct {
    int paced;
    uint64_t next_ns, last_ns;
    uint64_t present_cost_ns[PC_PRESENTER_HISTORY];
    u32 presented;
    u32 reanchors;
    uint64_t late_ns;
    int measure;
} PcPresenterPacer;

void pc_presenter_pacer_init(PcPresenterPacer *p, int pace, uint64_t now_ns);
/* How long to wait before the next present (0 when unpaced or already due). */
uint64_t pc_presenter_pacer_delay_ns(const PcPresenterPacer *p, uint64_t now_ns);
/* After a successful present: update the absolute schedule, present-cost history, late hook and re-anchor count. */
void pc_presenter_pacer_finish(PcPresenterPacer *p, uint64_t present_start_ns, uint64_t last_ns);

#ifdef __cplusplus
}
#endif

#endif /* PC_GPU_PRESENTER_H */
