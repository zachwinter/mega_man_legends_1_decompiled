/* Pure-C GPU capability/resource policy (cap_policy.h, issue #24). */
#include "cap_policy.h"

#include "gpu_front.h"

#include <stdio.h>
#include <string.h>

#define PC_GPU_MAX_TEXTURE_DIM_DEFAULT 16384u
#define PC_GPU_BUDGET_APPLE (512ull * 1024ull * 1024ull)
#define PC_GPU_BUDGET_INTEL (256ull * 1024ull * 1024ull)
#define PC_GPU_BUDGET_DISCRETE (384ull * 1024ull * 1024ull)
#define PC_GPU_DEFAULT_TARGET_BPP PC_GPU_R1_TARGET_BPP   /* color RGBA8 + raw RGBA8 + depth D32F */
#define PC_GPU_IOS_PHONE_MAX_SCALE 4
#define PC_GPU_IOS_PHONE_DEFAULT_SCALE 2
#define PC_GPU_IOS_PHONE_BUDGET_MAX (256ull * 1024ull * 1024ull)
#define PC_GPU_IOS_PHONE_LEGACY_BUDGET_MAX (192ull * 1024ull * 1024ull)
#define PC_GPU_IOS_TABLET_MAX_SCALE 6
#define PC_GPU_IOS_TABLET_DEFAULT_SCALE 3
#define PC_GPU_IOS_TABLET_BUDGET_MAX (384ull * 1024ull * 1024ull)
#define PC_GPU_IOS_TABLET_LEGACY_BUDGET_MAX (256ull * 1024ull * 1024ull)
#define PC_GPU_IOS_LEGACY_MAX_TEXTURE_DIM 8192u

const char *pc_gpu_arch_name(void) {
#if defined(__arm64__) || defined(__aarch64__)
    return "arm64";
#elif defined(__x86_64__) || defined(__amd64__)
    return "x86_64";
#else
    return "unknown";
#endif
}

const char *pc_gpu_vendor_name(PcGpuVendor vendor) {
    switch (vendor) {
    case PC_GPU_VENDOR_APPLE: return "apple";
    case PC_GPU_VENDOR_INTEL: return "intel";
    case PC_GPU_VENDOR_AMD: return "amd";
    default: return "unknown";
    }
}

static int contains_ci(const char *text, const char *needle) {
    size_t nlen = strlen(needle);
    if (text == NULL || nlen == 0) return 0;
    for (; *text != 0; text++) {
        size_t i = 0;
        for (i = 0; i < nlen; i++) {
            char a = text[i];
            char b = needle[i];
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
            if (a != b) break;
        }
        if (i == nlen) return 1;
    }
    return 0;
}

PcGpuVendor pc_gpu_vendor_parse(const char *device_name) {
    if (device_name == NULL) return PC_GPU_VENDOR_UNKNOWN;
    if (contains_ci(device_name, "apple")) return PC_GPU_VENDOR_APPLE;
    if (contains_ci(device_name, "intel")) return PC_GPU_VENDOR_INTEL;
    if (contains_ci(device_name, "amd") || contains_ci(device_name, "radeon") || contains_ci(device_name, "ati "))
        return PC_GPU_VENDOR_AMD;
    return PC_GPU_VENDOR_UNKNOWN;
}

u32 pc_gpu_default_max_texture_dim(PcGpuVendor vendor) {
    switch (vendor) {
    case PC_GPU_VENDOR_APPLE:
    case PC_GPU_VENDOR_AMD:
        return 16384u;
    case PC_GPU_VENDOR_INTEL:
    default:
        return 8192u;
    }
}

void pc_gpu_device_info_init(PcGpuDeviceInfo *info) {
    if (info == NULL) return;
    memset(info, 0, sizeof(*info));
    info->arch = pc_gpu_arch_name();
    info->unified_memory = 1;
}

static void append_reason(char *dst, size_t n, const char *more) {
    size_t len;

    if (dst == NULL || n == 0 || more == NULL || more[0] == 0) return;
    len = strlen(dst);
    if (len == 0) {
        snprintf(dst, n, "%s", more);
    } else if (len + 2 < n) {
        snprintf(dst + len, n - len, ", %s", more);
    }
}

void pc_gpu_scale_policy(const PcGpuDeviceInfo *dev_in, u32 bytes_per_pixel, PcGpuScalePolicy *out) {
    PcGpuDeviceInfo fallback;
    const PcGpuDeviceInfo *dev = dev_in;
    const char *arch;
    u32 max_dim;
    uint64_t ws;
    uint64_t budget;
    int max_scale = GPU_FRONT_SCALE_MAX;
    int default_scale = GPU_FRONT_DEFAULT_SCALE;
    char reason_buf[64] = "";
    const char *reason = "";

    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    if (dev == NULL) {
        pc_gpu_device_info_init(&fallback);
        fallback.available = 1;
        dev = &fallback;
    }
    if (bytes_per_pixel == 0) bytes_per_pixel = PC_GPU_DEFAULT_TARGET_BPP;
    arch = (dev->arch != NULL && dev->arch[0] != 0) ? dev->arch : pc_gpu_arch_name();
    max_dim = dev->max_texture_dim;
    ws = dev->recommended_working_set;
    if (dev->platform == PC_GPU_PLATFORM_IOS) {
        int legacy = dev->family == PC_GPU_FAMILY_UNKNOWN || dev->family == PC_GPU_FAMILY_LEGACY;
        u32 family_dim = legacy ? PC_GPU_IOS_LEGACY_MAX_TEXTURE_DIM : PC_GPU_MAX_TEXTURE_DIM_DEFAULT;

        if (max_dim == 0 || max_dim > family_dim) max_dim = family_dim;
    } else if (max_dim == 0 || max_dim > PC_GPU_MAX_TEXTURE_DIM_DEFAULT) {
        max_dim = PC_GPU_MAX_TEXTURE_DIM_DEFAULT;
    }

    if (dev->platform == PC_GPU_PLATFORM_IOS) {
        int tablet = dev->form_factor == PC_GPU_FORM_FACTOR_TABLET;
        int legacy = dev->family == PC_GPU_FAMILY_UNKNOWN || dev->family == PC_GPU_FAMILY_LEGACY;
        int thermal = dev->thermal_state;
        uint64_t fallback_budget = tablet ? (256ull * 1024ull * 1024ull) : (128ull * 1024ull * 1024ull);
        uint64_t cap = tablet ? PC_GPU_IOS_TABLET_BUDGET_MAX : PC_GPU_IOS_PHONE_BUDGET_MAX;
        unsigned div = tablet ? 6u : 8u;
        uint64_t pm;

        max_scale = tablet ? PC_GPU_IOS_TABLET_MAX_SCALE : PC_GPU_IOS_PHONE_MAX_SCALE;
        default_scale = tablet ? PC_GPU_IOS_TABLET_DEFAULT_SCALE : PC_GPU_IOS_PHONE_DEFAULT_SCALE;
        if (legacy) {
            max_scale = tablet ? 4 : 3;
            cap = tablet ? PC_GPU_IOS_TABLET_LEGACY_BUDGET_MAX : PC_GPU_IOS_PHONE_LEGACY_BUDGET_MAX;
            if (default_scale > max_scale) default_scale = max_scale;
        }
        budget = ws ? ws / div : fallback_budget;
        pm = dev->physical_memory;
        if (pm != 0) {
            uint64_t pm_budget = pm / div;
            if (pm_budget != 0 && pm_budget < budget) budget = pm_budget;
        }
        if (dev->low_power_mode) {
            if (max_scale > 3) max_scale = 3;
            if (default_scale > 2) default_scale = 2;
            if (cap > (tablet ? (256ull * 1024ull * 1024ull) : (128ull * 1024ull * 1024ull)))
                cap = tablet ? (256ull * 1024ull * 1024ull) : (128ull * 1024ull * 1024ull);
        }
        if (thermal >= 2) {
            if (max_scale > 3) max_scale = 3;
            if (default_scale > 2) default_scale = 2;
            if (cap > (tablet ? (256ull * 1024ull * 1024ull) : (128ull * 1024ull * 1024ull)))
                cap = tablet ? (256ull * 1024ull * 1024ull) : (128ull * 1024ull * 1024ull);
        }
        if (thermal >= 3) {
            if (max_scale > 2) max_scale = 2;
            default_scale = 1;
            cap = tablet ? (128ull * 1024ull * 1024ull) : (64ull * 1024ull * 1024ull);
        }
        if (budget > cap) budget = cap;
        if (dev->is_simulator) {
            snprintf(reason_buf, sizeof(reason_buf), "iOS Simulator conservative cap");
        } else if (tablet) {
            snprintf(reason_buf, sizeof(reason_buf), "%s", legacy ? "iOS iPad old GPU conservative cap"
                                                                  : "iOS iPad conservative cap");
        } else if (legacy) {
            snprintf(reason_buf, sizeof(reason_buf), "iOS old iPhone GPU conservative cap");
        } else {
            snprintf(reason_buf, sizeof(reason_buf), "iOS iPhone conservative cap");
        }
        if (thermal >= 3) append_reason(reason_buf, sizeof(reason_buf), "thermal critical");
        else if (thermal >= 2) append_reason(reason_buf, sizeof(reason_buf), "thermal pressure");
        if (dev->low_power_mode) append_reason(reason_buf, sizeof(reason_buf), "low power mode");
        reason = reason_buf;
    } else if (dev->vendor == PC_GPU_VENDOR_INTEL) {
        max_scale = 4;
        budget = ws ? ws / 8u : (128ull * 1024ull * 1024ull);
        if (budget > PC_GPU_BUDGET_INTEL) budget = PC_GPU_BUDGET_INTEL;
        reason = "Intel GPU conservative cap";
    } else if (dev->vendor == PC_GPU_VENDOR_AMD || !dev->unified_memory) {
        max_scale = 6;
        budget = ws ? ws / 4u : (256ull * 1024ull * 1024ull);
        if (budget > PC_GPU_BUDGET_DISCRETE) budget = PC_GPU_BUDGET_DISCRETE;
        reason = "discrete GPU conservative cap";
    } else {
        budget = ws ? ws / 4u : PC_GPU_BUDGET_APPLE;
        if (budget > PC_GPU_BUDGET_APPLE) budget = PC_GPU_BUDGET_APPLE;
        if (strcmp(arch, "arm64") != 0 && dev->vendor != PC_GPU_VENDOR_APPLE) {
            max_scale = 4;
            reason = "x86_64 conservative cap";
        }
    }
    if (budget == 0) budget = 1;   /* 0 would mean unlimited to gpu_front_scale_clamp */
    if (default_scale > max_scale) default_scale = max_scale;
    if (default_scale < GPU_FRONT_SCALE_MIN) default_scale = GPU_FRONT_SCALE_MIN;
    default_scale = gpu_front_scale_clamp(default_scale, max_dim, budget, bytes_per_pixel, NULL, 0);

    out->max_scale = max_scale;
    out->default_scale = default_scale;
    out->max_texture_dim = max_dim;
    out->budget_bytes = budget;
    snprintf(out->reason, sizeof(out->reason), "%s", reason);
}

int pc_gpu_scale_clamp_with_policy(int requested, const PcGpuDeviceInfo *dev, u32 bytes_per_pixel,
                                   PcGpuScalePolicy *policy_out, char *why, size_t why_size) {
    PcGpuScalePolicy local;
    PcGpuScalePolicy *policy = policy_out != NULL ? policy_out : &local;
    char base_why[64] = "";
    int n;

    pc_gpu_scale_policy(dev, bytes_per_pixel, policy);
    if (why != NULL && why_size != 0) why[0] = 0;
    n = gpu_front_scale_clamp(requested, policy->max_texture_dim, policy->budget_bytes, bytes_per_pixel,
                              base_why, sizeof(base_why));
    if (n > policy->max_scale) {
        n = policy->max_scale;
        if (why != NULL && why_size != 0)
            snprintf(why, why_size, "%s", policy->reason[0] ? policy->reason : "device policy cap");
    } else if (n != requested && why != NULL && why_size != 0 && base_why[0] != 0) {
        snprintf(why, why_size, "%s", base_why);
    }
    return n;
}

void pc_metal_fx_caps_policy(const PcGpuDeviceInfo *dev, const PcMetalFxProbe *probe, PcMetalFxCaps *out) {
    int spatial, temporal;

    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    if (dev == NULL || !dev->available) {
        snprintf(out->reason, sizeof(out->reason), "no Metal device");
        return;
    }
    if (dev->platform == PC_GPU_PLATFORM_IOS && dev->is_simulator) {
        snprintf(out->reason, sizeof(out->reason),
                 "MetalFX is not available in the iOS Simulator build (needs a physical iPhone/iPad)");
        return;
    }
    if (probe == NULL || !probe->os_supports) {
        snprintf(out->reason, sizeof(out->reason), "MetalFX needs macOS 13 / iOS 16 or later");
        return;
    }
    if (dev->vendor == PC_GPU_VENDOR_INTEL) {
        snprintf(out->reason, sizeof(out->reason), "MetalFX is not supported on Intel GPUs");
        return;
    }
    spatial = probe->device_supports_spatial > 0 ? 1 : 0;
    temporal = probe->device_supports_temporal > 0 ? 1 : 0;
    out->spatial = spatial;
    out->temporal = temporal;
    out->temporal_reactive = (temporal && probe->os_reactive_mask) ? 1 : 0;
    if (!spatial && !temporal) {
        snprintf(out->reason, sizeof(out->reason), "graphics device does not support MetalFX");
    } else if (!spatial) {
        snprintf(out->reason, sizeof(out->reason), "graphics device does not support MetalFX Spatial");
    } else if (!temporal) {
        snprintf(out->reason, sizeof(out->reason), "graphics device does not support MetalFX Temporal");
    }
}
