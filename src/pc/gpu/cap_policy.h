#ifndef PC_GPU_CAP_POLICY_H
#define PC_GPU_CAP_POLICY_H

#include "common.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Pure-C GPU capability and resource policy (issue #24): host architecture, GPU vendor, MetalFX availability and the
 * R1 gpu_scale cap as a function of the device's texture limit and working-set memory. No Metal headers here, so the
 * policy is unit-testable on any host with mocked and inverted device parameters; the macOS Metal queries fill a
 * PcGpuDeviceInfo from the real MTLDevice and call these helpers. */

typedef enum {
    PC_GPU_VENDOR_UNKNOWN = 0,
    PC_GPU_VENDOR_APPLE,
    PC_GPU_VENDOR_INTEL,
    PC_GPU_VENDOR_AMD
} PcGpuVendor;

/* Platform / device class for the iOS-aware R1 scale and MetalFX policy (issue #28). Existing callers that
 * only fill the desktop fields leave these zero (UNKNOWN/UNKNOWN) and keep the macOS/Linux/Windows policy. */
typedef enum {
    PC_GPU_PLATFORM_UNKNOWN = 0,
    PC_GPU_PLATFORM_MACOS,
    PC_GPU_PLATFORM_IOS
} PcGpuPlatform;

typedef enum {
    PC_GPU_FORM_FACTOR_UNKNOWN = 0,
    PC_GPU_FORM_FACTOR_PHONE,
    PC_GPU_FORM_FACTOR_TABLET,
    PC_GPU_FORM_FACTOR_DESKTOP
} PcGpuFormFactor;

/* Apple GPU family class (ordered from oldest/conservative to newest). LEGACY covers pre-Apple7 / Common GPUs. */
typedef enum {
    PC_GPU_FAMILY_UNKNOWN = 0,
    PC_GPU_FAMILY_LEGACY,
    PC_GPU_FAMILY_APPLE7,
    PC_GPU_FAMILY_APPLE8,
    PC_GPU_FAMILY_APPLE9,
    PC_GPU_FAMILY_METAL3,
    PC_GPU_FAMILY_METAL4,
    PC_GPU_FAMILY_MAC2
} PcGpuFamily;

/* R1 target bytes per scaled pixel: color RGBA8 + raw RGBA8 + depth Depth32Float = 12. Temporal inputs (P6) add
 * the RGBA16Float auxiliary texture (8 bytes) for 20 bytes total; iOS creation budgets for both so aux/upscaler
 * allocations fit beside the VRAM targets. */
#define PC_GPU_R1_TARGET_BPP 12u
#define PC_GPU_R1_TEMPORAL_BPP 20u

/* "arm64" / "x86_64" for the running executable slice (this is compiled once per universal slice). */
const char *pc_gpu_arch_name(void);
const char *pc_gpu_vendor_name(PcGpuVendor vendor);
/* Vendor from the MTLDevice name (case-insensitive: Apple, Intel, AMD/Radeon/ATI; otherwise unknown). */
PcGpuVendor pc_gpu_vendor_parse(const char *device_name);
/* Conservative default 2D texture dimension for a vendor when the Metal API exposes no direct property:
 * Apple/AMD 16384 (Metal 3 / Mac2), Intel/unknown 8192 (Mac1-era limit). 1024*8 x 512*8 fits both. */
u32 pc_gpu_default_max_texture_dim(PcGpuVendor vendor);

typedef struct {
    int available;                    /* a Metal device exists */
    const char *arch;                 /* "arm64" or "x86_64"; NULL = pc_gpu_arch_name() */
    PcGpuVendor vendor;
    int unified_memory;               /* 1 unified (Apple silicon / Intel iGPU), 0 discrete */
    u32 max_texture_dim;              /* maximum 2D texture dimension; 0 = unknown */
    uint64_t recommended_working_set; /* recommendedMaxWorkingSetSize bytes; 0 = unknown */
    PcGpuPlatform platform;           /* IOS enables the conservative iPhone/iPad policy below */
    PcGpuFormFactor form_factor;      /* phone / tablet / desktop */
    PcGpuFamily family;               /* GPU family class (old devices keep an 8K texture cap) */
    int is_simulator;                 /* iOS Simulator: host memory/GPU does not represent a phone */
    uint64_t physical_memory;         /* NSProcessInfo.physicalMemory bytes; 0 = unknown */
    int thermal_state;                /* 0 nominal, 1 fair, 2 serious, 3 critical (NSProcessInfo.thermalState) */
    int low_power_mode;               /* iOS Low Power Mode */
} PcGpuDeviceInfo;

typedef struct {
    int max_scale;                    /* conservative device policy cap, 1..8 */
    int default_scale;                /* conservative default when gpu_scale is unset (0/auto) */
    u32 max_texture_dim;              /* sanitized 2D texture limit used */
    uint64_t budget_bytes;            /* target allocation budget for the scaled VRAM textures */
    char reason[64];                  /* why the cap is conservative, or empty on the normal Apple path */
} PcGpuScalePolicy;

void pc_gpu_device_info_init(PcGpuDeviceInfo *info);
/* Policy for the R1 scaled VRAM targets. bytes_per_pixel is the allocated target bytes per scaled pixel
 * (PC_GPU_R1_TARGET_BPP 12 by default; iOS creation reserves PC_GPU_R1_TEMPORAL_BPP 20 for temporal aux).
 * Desktop Apple silicon keeps the existing 8x cap/default 4x and min(recommended/4, 512 MiB) budget; Intel is capped
 * at 4x with min(recommended/8, 256 MiB); discrete / AMD is capped at 6x with min(recommended/4, 384 MiB); unknown
 * x86_64 is capped at 4x. iOS phones default to 2x (max 4x) and iPads to 3x (max 6x) with a working-set/device-memory
 * budget (capped 256/384 MiB); old GPUs (pre-Apple7/unknown) cap at 3x/4x and an 8K texture limit; Low Power Mode or
 * serious/critical thermal pressure reduces default/max/budget. A zero/absurd working set or texture dimension
 * (inverted/mocked parameters) gets a safe conservative budget/limit instead of overflow or OOM. */
void pc_gpu_scale_policy(const PcGpuDeviceInfo *dev, u32 bytes_per_pixel, PcGpuScalePolicy *out);
/* The effective scale N (1..8) after the device policy, texture limit and memory budget; *policy (optional) receives
 * the policy that was applied and `why` (optional) the short clamp reason (empty when unchanged). */
int pc_gpu_scale_clamp_with_policy(int requested, const PcGpuDeviceInfo *dev, u32 bytes_per_pixel,
                                   PcGpuScalePolicy *policy, char *why, size_t why_size);

/* Plain booleans the Objective-C++ side reads from @available / supportsDevice: (or a unit test mocks). */
typedef struct {
    int os_supports;                  /* macOS 13+ and the weak-linked MetalFX framework available */
    int device_supports_spatial;      /* [MTLFXSpatialScalerDescriptor supportsDevice:] */
    int device_supports_temporal;     /* [MTLFXTemporalScalerDescriptor supportsDevice:] */
    int os_reactive_mask;             /* macOS 14.4+ reactive mask support */
} PcMetalFxProbe;

typedef struct {
    int spatial;
    int temporal;
    int temporal_reactive;
    char reason[128];
} PcMetalFxCaps;

/* MetalFX capability policy: the iOS Simulator (no MetalFX.framework in its SDK), unsupported OS (macOS 11/12 or
 * iOS <16), unsupported device and Intel GPUs are greyed with a reason even if a mocked/inverted supportsDevice bool
 * says yes; temporal reactive mask requires macOS 14.4+ / iOS 17.4+. */
void pc_metal_fx_caps_policy(const PcGpuDeviceInfo *dev, const PcMetalFxProbe *probe, PcMetalFxCaps *out);

#ifdef __cplusplus
}
#endif

#endif /* PC_GPU_CAP_POLICY_H */
