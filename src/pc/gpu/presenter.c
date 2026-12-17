/* Presentation helpers shared by the SDL3 window and the macOS Metal presenter (presenter.h). */
#include "presenter.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

int pc_presenter_parse(const char *text, PcPresenterKind *out) {
    if (text == NULL) {
        return -1;
    }
    if (strcmp(text, "auto") == 0) {
        if (out != NULL) *out = PC_PRESENTER_AUTO;
        return 0;
    }
    if (strcmp(text, "sdl") == 0 || strcmp(text, "default") == 0) {
        if (out != NULL) *out = PC_PRESENTER_SDL;
        return 0;
    }
    if (strcmp(text, "metal") == 0) {
        if (out != NULL) *out = PC_PRESENTER_METAL;
        return 0;
    }
    return -1;
}

const char *pc_presenter_kind_name(PcPresenterKind kind) {
    switch (kind) {
        case PC_PRESENTER_AUTO: return "auto";
        case PC_PRESENTER_SDL: return "sdl";
        case PC_PRESENTER_METAL: return "metal";
    }
    return "auto";
}

const char *pc_presenter_filter_name(PcPresenterFilter filter) {
    return filter == PC_PRESENTER_FILTER_LINEAR ? "linear" : "nearest";
}

const char *pc_presenter_fit_name(PcPresenterFit fit) {
    switch (fit) {
        case PC_PRESENTER_FIT_4_3: return "4:3";
        case PC_PRESENTER_FIT_INTEGER: return "integer";
        case PC_PRESENTER_FIT_STRETCH: return "stretch";
    }
    return "4:3";
}

int pc_upscaler_parse(const char *text, PcUpscaler *out) {
    if (text == NULL) return -1;
    if (strcmp(text, "off") == 0) {
        if (out != NULL) *out = PC_UPSCALER_OFF;
        return 0;
    }
    if (strcmp(text, "fsr1") == 0) {
        if (out != NULL) *out = PC_UPSCALER_FSR1;
        return 0;
    }
    if (strcmp(text, "metalfx-spatial") == 0) {
        if (out != NULL) *out = PC_UPSCALER_METALFX_SPATIAL;
        return 0;
    }
    if (strcmp(text, "metalfx-temporal") == 0) {
        if (out != NULL) *out = PC_UPSCALER_METALFX_TEMPORAL;
        return 0;
    }
    return -1;
}

const char *pc_upscaler_name(PcUpscaler upscaler) {
    switch (upscaler) {
        case PC_UPSCALER_OFF: return "off";
        case PC_UPSCALER_FSR1: return "fsr1";
        case PC_UPSCALER_METALFX_SPATIAL: return "metalfx-spatial";
        case PC_UPSCALER_METALFX_TEMPORAL: return "metalfx-temporal";
    }
    return "off";
}

const char *pc_upscaler_label(PcUpscaler upscaler) {
    switch (upscaler) {
        case PC_UPSCALER_OFF: return "Off";
        case PC_UPSCALER_FSR1: return "FSR 1";
        case PC_UPSCALER_METALFX_SPATIAL: return "MetalFX Spatial";
        case PC_UPSCALER_METALFX_TEMPORAL: return "MetalFX Temporal";
    }
    return "Off";
}

int pc_upscaler_quality_parse(const char *text, PcUpscalerQuality *out) {
    if (text == NULL) return -1;
    if (strcmp(text, "native") == 0) {
        if (out != NULL) *out = PC_UPSCALER_QUALITY_NATIVE;
        return 0;
    }
    if (strcmp(text, "quality") == 0) {
        if (out != NULL) *out = PC_UPSCALER_QUALITY_QUALITY;
        return 0;
    }
    if (strcmp(text, "balanced") == 0) {
        if (out != NULL) *out = PC_UPSCALER_QUALITY_BALANCED;
        return 0;
    }
    if (strcmp(text, "performance") == 0) {
        if (out != NULL) *out = PC_UPSCALER_QUALITY_PERFORMANCE;
        return 0;
    }
    if (strcmp(text, "ultra-performance") == 0) {
        if (out != NULL) *out = PC_UPSCALER_QUALITY_ULTRA_PERFORMANCE;
        return 0;
    }
    return -1;
}

const char *pc_upscaler_quality_name(PcUpscalerQuality quality) {
    switch (quality) {
        case PC_UPSCALER_QUALITY_NATIVE: return "native";
        case PC_UPSCALER_QUALITY_QUALITY: return "quality";
        case PC_UPSCALER_QUALITY_BALANCED: return "balanced";
        case PC_UPSCALER_QUALITY_PERFORMANCE: return "performance";
        case PC_UPSCALER_QUALITY_ULTRA_PERFORMANCE: return "ultra-performance";
    }
    return "quality";
}

const char *pc_upscaler_quality_label(PcUpscalerQuality quality) {
    switch (quality) {
        case PC_UPSCALER_QUALITY_NATIVE: return "Native/AA";
        case PC_UPSCALER_QUALITY_QUALITY: return "Quality";
        case PC_UPSCALER_QUALITY_BALANCED: return "Balanced";
        case PC_UPSCALER_QUALITY_PERFORMANCE: return "Performance";
        case PC_UPSCALER_QUALITY_ULTRA_PERFORMANCE: return "Ultra Performance";
    }
    return "Quality";
}

PcUpscaler pc_upscaler_select(const char *config_value, const char *cli_value) {
    PcUpscaler upscaler = PC_UPSCALER_OFF;

    if (cli_value != NULL && *cli_value != 0) {
        if (pc_upscaler_parse(cli_value, &upscaler) == 0) return upscaler;
        return PC_UPSCALER_OFF;
    }
    if (config_value != NULL && *config_value != 0) {
        if (pc_upscaler_parse(config_value, &upscaler) == 0) return upscaler;
    }
    return PC_UPSCALER_OFF;
}

PcUpscalerQuality pc_upscaler_quality_select(const char *config_value, const char *cli_value) {
    PcUpscalerQuality quality = PC_UPSCALER_DEFAULT_QUALITY;

    if (cli_value != NULL && *cli_value != 0) {
        if (pc_upscaler_quality_parse(cli_value, &quality) == 0) return quality;
        return PC_UPSCALER_DEFAULT_QUALITY;
    }
    if (config_value != NULL && *config_value != 0) {
        if (pc_upscaler_quality_parse(config_value, &quality) == 0) return quality;
    }
    return PC_UPSCALER_DEFAULT_QUALITY;
}

float pc_upscaler_quality_scale(PcUpscalerQuality quality) {
    switch (quality) {
        case PC_UPSCALER_QUALITY_NATIVE: return 1.0f;
        case PC_UPSCALER_QUALITY_QUALITY: return 1.5f;
        case PC_UPSCALER_QUALITY_BALANCED: return 1.7f;
        case PC_UPSCALER_QUALITY_PERFORMANCE: return 2.0f;
        case PC_UPSCALER_QUALITY_ULTRA_PERFORMANCE: return 3.0f;
    }
    return 1.5f;
}

void pc_upscaler_quality_internal_size(u32 out_w, u32 out_h, PcUpscalerQuality quality, u32 *in_w, u32 *in_h) {
    float scale = pc_upscaler_quality_scale(quality);
    u32 w = 0, h = 0;

    if (out_w != 0 && out_h != 0 && scale > 0.0f) {
        w = (u32)((float)out_w / scale + 0.5f);
        h = (u32)((float)out_h / scale + 0.5f);
        if (w < 1) w = 1;
        if (h < 1) h = 1;
        if (w > out_w) w = out_w;
        if (h > out_h) h = out_h;
    }
    if (in_w != NULL) *in_w = w;
    if (in_h != NULL) *in_h = h;
}

static void caps_entry(PcUpscalerCaps *out, int option, const char *id, const char *label,
                       int selectable, int available, const char *reason) {
    PcUpscalerMenuEntry *e = &out->entries[out->count++];

    memset(e, 0, sizeof(*e));
    e->option = option;
    snprintf(e->id, sizeof(e->id), "%s", id != NULL ? id : "");
    snprintf(e->label, sizeof(e->label), "%s", label != NULL ? label : "");
    e->selectable = selectable;
    e->available = available;
    snprintf(e->reason, sizeof(e->reason), "%s", reason != NULL ? reason : "");
}

int pc_upscaler_needs_gpu_renderer(PcUpscaler upscaler) {
    return upscaler == PC_UPSCALER_METALFX_TEMPORAL;
}

void pc_upscaler_caps_init(PcUpscalerCaps *out, PcUpscaler selected, PcUpscalerQuality quality) {
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
#if defined(__arm64__) || defined(__aarch64__)
    snprintf(out->architecture, sizeof(out->architecture), "arm64");
#elif defined(__x86_64__) || defined(__amd64__)
    snprintf(out->architecture, sizeof(out->architecture), "x86_64");
#else
    snprintf(out->architecture, sizeof(out->architecture), "unknown");
#endif
    snprintf(out->gpu_kind, sizeof(out->gpu_kind), "none");
    out->selected = selected;
    out->quality = quality;
    out->quality_scale = pc_upscaler_quality_scale(quality);
    out->quality_fixed = selected == PC_UPSCALER_METALFX_TEMPORAL ? 0 : 1;
    if (out->quality_fixed) {
        snprintf(out->quality_reason, sizeof(out->quality_reason),
                 "the picture path has a fixed internal resolution; quality-based render scaling is a future options item");
    } else {
        snprintf(out->quality_reason, sizeof(out->quality_reason),
                 "quality selects the temporal internal render resolution against the output size");
    }
    caps_entry(out, PC_UPSCALER_OFF, "off", "Off", 1, 1, "");
#ifdef __APPLE__
    caps_entry(out, PC_UPSCALER_FSR1, "fsr1", "FSR 1", 1, 1, "");
#else
    caps_entry(out, PC_UPSCALER_FSR1, "fsr1", "FSR 1", 1, 0, "needs the Metal presenter (macOS/iOS only)");
#endif
    caps_entry(out, -1, "fsr2.3", "FSR 2.3", 0, 0,
               "requires the Vulkan renderer (AMD FSR has no Metal/macOS backend; not in this build)");
    caps_entry(out, -1, "fsr3.1", "FSR 3.1", 0, 0,
               "requires the Vulkan renderer (AMD FSR has no Metal/macOS backend; not in this build)");
    caps_entry(out, PC_UPSCALER_METALFX_SPATIAL, "metalfx-spatial", "MetalFX Spatial", 1, 0,
               "needs the Metal presenter and macOS 13 / iOS 16 or later");
    caps_entry(out, PC_UPSCALER_METALFX_TEMPORAL, "metalfx-temporal", "MetalFX Temporal", 1, 0,
               "needs the Metal GPU renderer with R1/R2 and macOS 13 / iOS 16 or later");
    caps_entry(out, -1, "dlss", "DLSS", 0, 0,
               "needs an NVIDIA RTX graphics card (not available on macOS)");
}

PcUpscalerMenuEntry *pc_upscaler_caps_entry(PcUpscalerCaps *caps, PcUpscaler option) {
    int i;

    if (caps == NULL) return NULL;
    for (i = 0; i < caps->count && i < PC_UPSCALER_MENU_MAX; i++) {
        if (caps->entries[i].option == (int)option) return &caps->entries[i];
    }
    return NULL;
}

const PcUpscalerMenuEntry *pc_upscaler_caps_entry_const(const PcUpscalerCaps *caps, PcUpscaler option) {
    int i;

    if (caps == NULL) return NULL;
    for (i = 0; i < caps->count && i < PC_UPSCALER_MENU_MAX; i++) {
        if (caps->entries[i].option == (int)option) return &caps->entries[i];
    }
    return NULL;
}

PcPresenterKind pc_presenter_select(const char *config_value, const char *cli_value) {
    PcPresenterKind kind = PC_PRESENTER_AUTO;

    if (cli_value != NULL && *cli_value != 0) {
        if (pc_presenter_parse(cli_value, &kind) == 0) {
            return kind;
        }
        return PC_PRESENTER_AUTO;
    }
    if (config_value != NULL && *config_value != 0) {
        if (pc_presenter_parse(config_value, &kind) == 0) {
            return kind;
        }
    }
    return PC_PRESENTER_AUTO;
}

PcPresenterKind pc_presenter_resolve(PcPresenterKind kind) {
    return kind == PC_PRESENTER_METAL ? PC_PRESENTER_METAL : PC_PRESENTER_SDL;
}

int pc_presenter_kind_supported(PcPresenterKind kind) {
    if (kind == PC_PRESENTER_METAL) {
#ifdef __APPLE__
        return 1;
#else
        return 0;
#endif
    }
    return kind == PC_PRESENTER_AUTO || kind == PC_PRESENTER_SDL;
}

PcPresenterRect pc_presenter_fit_rect(u32 pic_w, u32 pic_h, u32 draw_w, u32 draw_h, PcPresenterFit fit) {
    PcPresenterRect r = {0, 0, 0, 0};
    float want_aspect, real_aspect, scale;

    if (pic_w == 0 || pic_h == 0 || draw_w == 0 || draw_h == 0) {
        return r;
    }
    r.w = (int)draw_w;
    r.h = (int)draw_h;
    if (fit == PC_PRESENTER_FIT_STRETCH) {
        return r;
    }
    want_aspect = (float)pic_w / (float)pic_h;
    real_aspect = (float)draw_w / (float)draw_h;
    if (fit == PC_PRESENTER_FIT_INTEGER) {
        int factor = want_aspect > real_aspect ? (int)draw_w / (int)pic_w : (int)draw_h / (int)pic_h;
        if (factor < 1) factor = 1;
        r.w = (int)floorf((float)pic_w * (float)factor);
        r.h = (int)floorf((float)pic_h * (float)factor);
        r.x = (int)floorf(((float)draw_w - (float)r.w) / 2.0f);
        r.y = (int)floorf(((float)draw_h - (float)r.h) / 2.0f);
        return r;
    }
    if (fabsf(want_aspect - real_aspect) < 0.0001f) {
        return r;
    }
    if (want_aspect > real_aspect) {
        scale = (float)draw_w / (float)pic_w;
        r.w = (int)draw_w;
        r.h = (int)floorf((float)pic_h * scale);
        r.x = 0;
        r.y = (int)floorf(((float)draw_h - (float)r.h) / 2.0f);
    } else {
        scale = (float)draw_h / (float)pic_h;
        r.h = (int)draw_h;
        r.w = (int)floorf((float)pic_w * scale);
        r.x = (int)floorf(((float)draw_w - (float)r.w) / 2.0f);
        r.y = 0;
    }
    return r;
}

void pc_presenter_drawable_size(u32 window_w, u32 window_h, float scale, u32 *draw_w, u32 *draw_h) {
    float s = scale > 0.0f ? scale : 1.0f;
    float w = (float)window_w * s;
    float h = (float)window_h * s;

    if (w < 1.0f) w = 1.0f;
    if (h < 1.0f) h = 1.0f;
    if (draw_w != NULL) *draw_w = (u32)(w + 0.5f);
    if (draw_h != NULL) *draw_h = (u32)(h + 0.5f);
}

size_t pc_presenter_pack_rgba(const u8 *rgb, u32 w, u32 h, u8 *rgba, size_t size) {
    size_t pixels, i;

    if (rgb == NULL || rgba == NULL || w == 0 || h == 0 || w > SIZE_MAX / h) {
        return 0;
    }
    pixels = (size_t)w * h;
    if (pixels > SIZE_MAX / 4u || size < pixels * 4u) {
        return 0;
    }
    for (i = 0; i < pixels; i++) {
        rgba[i * 4u + 0] = rgb[i * 3u + 0];
        rgba[i * 4u + 1] = rgb[i * 3u + 1];
        rgba[i * 4u + 2] = rgb[i * 3u + 2];
        rgba[i * 4u + 3] = 255;
    }
    return pixels * 4u;
}

void pc_presenter_pacer_init(PcPresenterPacer *p, int pace, uint64_t now_ns) {
    memset(p, 0, sizeof(*p));
    p->paced = pace != 0;
    p->next_ns = now_ns;
}

uint64_t pc_presenter_pacer_delay_ns(const PcPresenterPacer *p, uint64_t now_ns) {
    uint64_t due, typical;

    if (!p->paced) {
        return 0;
    }
    due = p->next_ns;
    if (p->presented != 0) {
        typical = PC_PRESENTER_MIN_GAP_NS;
        for (u32 i = 0; i < PC_PRESENTER_HISTORY && i < p->presented; i++) {
            if (p->present_cost_ns[i] < typical) typical = p->present_cost_ns[i];
        }
        if (p->last_ns + (PC_PRESENTER_MIN_GAP_NS - typical) > due) {
            due = p->last_ns + (PC_PRESENTER_MIN_GAP_NS - typical);
        }
    }
    return due > now_ns ? due - now_ns : 0;
}

void pc_presenter_pacer_finish(PcPresenterPacer *p, uint64_t present_start_ns, uint64_t last_ns) {
    p->last_ns = last_ns;
    if (p->paced) {
        p->present_cost_ns[p->presented % PC_PRESENTER_HISTORY] = last_ns - present_start_ns;
    }
    p->presented++;
    /* Keep the absolute schedule through ordinary present cost and sleep jitter. */
    if (p->presented == 1 || p->late_ns != 0 || p->last_ns > p->next_ns + PC_PRESENTER_MAX_LAG_NS) {
        if (p->presented > 1) {
            p->reanchors++;
        }
        p->next_ns = p->last_ns + PC_PRESENTER_FRAME_NS;
    } else {
        p->next_ns += PC_PRESENTER_FRAME_NS;
    }
    p->late_ns = 0;
}
