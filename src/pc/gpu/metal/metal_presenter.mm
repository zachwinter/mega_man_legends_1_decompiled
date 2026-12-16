/* Objective-C++ Metal presenter for the software GPU picture (metal_presenter.h). */
#import <Foundation/Foundation.h>
#import <TargetConditionals.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>
#endif

/* MetalFX ships in the iPhoneOS and macOS SDKs but not in the iPhoneSimulator SDK (Xcode 27), so the simulator
 * build compiles the presenter without MetalFX and reports it unavailable in the caps probe. */
#ifndef PC_METALFX
#if TARGET_OS_OSX || (TARGET_OS_IPHONE && !TARGET_OS_SIMULATOR)
#if defined(__has_include)
#if __has_include(<MetalFX/MetalFX.h>)
#define PC_METALFX 1
#else
#define PC_METALFX 0
#endif
#else
#define PC_METALFX 1
#endif
#else
#define PC_METALFX 0
#endif
#endif
#if PC_METALFX
#import <MetalFX/MetalFX.h>
#endif

#include <SDL3/SDL.h>
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_metal.h>

#include "metal_presenter.h"
#include "cap_policy.h"

extern "C" {
#include "pc_log.h"
}

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Exact copy of presenter.metal (used when the precompiled presenter.metallib is absent; test_pc_metal_macos checks sync). */
static const char kMetalShaderSource[] =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "\n"
    "struct PresenterRect {\n"
    "    float x0, y0, x1, y1; /* NDC corners: (x0,y0) bottom-left, (x1,y1) top-right */\n"
    "};\n"
    "\n"
    "struct PresenterVertex {\n"
    "    float4 position [[position]];\n"
    "    float2 ndc;\n"
    "};\n"
    "\n"
    "vertex PresenterVertex pc_presenter_vertex(uint vid [[vertex_id]]) {\n"
    "    /* Fullscreen triangle; the fragment shader maps NDC through PresenterRect into the picture and blacks the bars. */\n"
    "    float2 p = float2((vid << 1) & 2, vid & 2);\n"
    "    PresenterVertex out;\n"
    "    out.position = float4(p * 2.0 - 1.0, 0.0, 1.0);\n"
    "    out.ndc = out.position.xy;\n"
    "    return out;\n"
    "}\n"
    "\n"
    "fragment float4 pc_presenter_fragment(PresenterVertex in [[stage_in]],\n"
    "                                      constant PresenterRect &rect [[buffer(1)]],\n"
    "                                      texture2d<float> picture [[texture(0)]],\n"
    "                                      sampler filter [[sampler(0)]]) {\n"
    "    float2 span = float2(rect.x1 - rect.x0, rect.y1 - rect.y0);\n"
    "    if (span.x <= 0.0 || span.y <= 0.0) {\n"
    "        return float4(0.0, 0.0, 0.0, 1.0);\n"
    "    }\n"
    "    float2 t = (in.ndc - float2(rect.x0, rect.y0)) / span;\n"
    "    if (t.x < 0.0 || t.x > 1.0 || t.y < 0.0 || t.y > 1.0) {\n"
    "        return float4(0.0, 0.0, 0.0, 1.0);\n"
    "    }\n"
    "    return float4(picture.sample(filter, float2(t.x, 1.0 - t.y)).rgb, 1.0);\n"
    "}\n"
    "\n"
    "/* R1 GPU display pass: sample the scaled VRAM display area (color texture holds expanded 15-bit RGB; raw texture\n"
    " * holds the 16-bit halfwords for 24-bit packed display modes, same RGBA8 encoding as gpu.metal). */\n"
    "struct GpuDisplayParams {\n"
    "    float uv0_x, uv0_y, uv1_x, uv1_y;\n"
    "    uint start_x, start_y, area_w, area_h;\n"
    "    uint blank, depth24;\n"
    "};\n"
    "\n"
    "static uint pc_presenter_fetch_hw(texture2d<float> raw, uint x, uint y) {\n"
    "    constexpr sampler s(coord::normalized, address::clamp_to_edge, filter::nearest);\n"
    "    float2 p = (float2(float(x & 1023u), float(y & 511u)) + 0.5) / float2(1024.0, 512.0);\n"
    "    float4 v = raw.sample(s, p);\n"
    "    return uint(round(v.r * 255.0)) | (uint(round(v.g * 255.0)) << 8);\n"
    "}\n"
    "\n"
    "fragment float4 pc_presenter_gpu_fragment(PresenterVertex in [[stage_in]],\n"
    "                                          constant PresenterRect &rect [[buffer(1)]],\n"
    "                                          constant GpuDisplayParams &info [[buffer(2)]],\n"
    "                                          texture2d<float> color [[texture(0)]],\n"
    "                                          texture2d<float> raw [[texture(1)]],\n"
    "                                          sampler filter [[sampler(0)]]) {\n"
    "    float2 span = float2(rect.x1 - rect.x0, rect.y1 - rect.y0);\n"
    "    if (span.x <= 0.0 || span.y <= 0.0) {\n"
    "        return float4(0.0, 0.0, 0.0, 1.0);\n"
    "    }\n"
    "    float2 t = (in.ndc - float2(rect.x0, rect.y0)) / span;\n"
    "    if (t.x < 0.0 || t.x > 1.0 || t.y < 0.0 || t.y > 1.0) {\n"
    "        return float4(0.0, 0.0, 0.0, 1.0);\n"
    "    }\n"
    "    if (info.blank != 0u) {\n"
    "        return float4(0.0, 0.0, 0.0, 1.0);\n"
    "    }\n"
    "    float2 up = float2(t.x, 1.0 - t.y);\n"
    "    if (info.depth24 != 0u && info.area_w != 0u && info.area_h != 0u) {\n"
    "        uint col = min(uint(floor(up.x * float(info.area_w))), info.area_w - 1u);\n"
    "        uint row = min(uint(floor(up.y * float(info.area_h))), info.area_h - 1u);\n"
    "        uint bi0 = col * 3u;\n"
    "        uint bi1 = bi0 + 1u;\n"
    "        uint bi2 = bi0 + 2u;\n"
    "        uint hw0 = pc_presenter_fetch_hw(raw, info.start_x + bi0 / 2u, info.start_y + row);\n"
    "        uint hw1 = pc_presenter_fetch_hw(raw, info.start_x + bi1 / 2u, info.start_y + row);\n"
    "        uint hw2 = pc_presenter_fetch_hw(raw, info.start_x + bi2 / 2u, info.start_y + row);\n"
    "        uint b0 = (bi0 & 1u) != 0u ? hw0 >> 8 : hw0 & 0xFFu;\n"
    "        uint b1 = (bi1 & 1u) != 0u ? hw1 >> 8 : hw1 & 0xFFu;\n"
    "        uint b2 = (bi2 & 1u) != 0u ? hw2 >> 8 : hw2 & 0xFFu;\n"
    "        return float4(float(b0) / 255.0, float(b1) / 255.0, float(b2) / 255.0, 1.0);\n"
    "    }\n"
    "    float2 uv = float2(info.uv0_x, info.uv0_y) + up * float2(info.uv1_x, info.uv1_y);\n"
    "    float3 c = color.sample(filter, uv).rgb;\n"
    "    return float4(c, 1.0);\n"
    "}\n"
;

/* Exact copy of upscaler.metal (used when the precompiled upscaler.metallib is absent; test_pc_metal_macos checks sync). */
static const char kMetalUpscalerShaderSource[] =
    "/* FSR 1 EASU + RCAS Metal Shading Language implementation for the provisional macOS Metal presenter.\n"
    " *\n"
    " * This is the project's own MSL port of the EASU (Edge-Adaptive Spatial Upsampling) and RCAS (Robust Contrast\n"
    " * Adaptive Sharpening) algorithms from AMD FidelityFX Super Resolution 1 (FSR 1). No AMD file is fetched, copied\n"
    " * or committed; the algorithm and this notice follow AMD's MIT-licensed FidelityFX FSR 1 header:\n"
    " *\n"
    " * Copyright (c) 2021 Advanced Micro Devices, Inc. All rights reserved.\n"
    " *\n"
    " * Permission is hereby granted, free of charge, to any person obtaining a copy\n"
    " * of this software and associated documentation files (the \"Software\"), to deal\n"
    " * in the Software without restriction, including without limitation the rights\n"
    " * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell\n"
    " * copies of the Software, and to permit persons to whom the Software is\n"
    " * furnished to do so, subject to the following conditions:\n"
    " *\n"
    " * The above copyright notice and this permission notice shall be included in\n"
    " * all copies or substantial portions of the Software.\n"
    " *\n"
    " * THE SOFTWARE IS PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR\n"
    " * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,\n"
    " * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE\n"
    " * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER\n"
    " * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,\n"
    " * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN\n"
    " * THE SOFTWARE.\n"
    " */\n"
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "\n"
    "struct UpscalerParams {\n"
    "    float2 input_size;   /* source picture (EASU input, RCAS input/output) in pixels */\n"
    "    float2 output_size;  /* destination rectangle in drawable pixels */\n"
    "    float sharpness;     /* RCAS linear sharpness: exp2(-stops), 1.0 = 0 stops */\n"
    "    float pad;\n"
    "};\n"
    "\n"
    "struct UpscalerVertex {\n"
    "    float4 position [[position]];\n"
    "};\n"
    "\n"
    "vertex UpscalerVertex pc_upscaler_vertex(uint vid [[vertex_id]]) {\n"
    "    /* Fullscreen triangle; fragment [[position]] is the top-left-origin output pixel coordinate. */\n"
    "    float2 p = float2((vid << 1) & 2, vid & 2);\n"
    "    UpscalerVertex out;\n"
    "    out.position = float4(p * 2.0 - 1.0, 0.0, 1.0);\n"
    "    return out;\n"
    "}\n"
    "\n"
    "static float fsr_luma(float3 c) {\n"
    "    return c.b * 0.5 + (c.r * 0.5 + c.g);\n"
    "}\n"
    "\n"
    "static float fsr_saturate(float x) {\n"
    "    return clamp(x, 0.0f, 1.0f);\n"
    "}\n"
    "\n"
    "static float fsr_safe_rcp(float x) {\n"
    "    return fabs(x) > 1e-8f ? 1.0f / x : 0.0f;\n"
    "}\n"
    "\n"
    "static float3 fsr_load_texel(texture2d<float> tex, sampler s, float2 size, int2 coord) {\n"
    "    float2 c = clamp(float2(coord), float2(0.0f), size - 1.0f);\n"
    "    return tex.sample(s, (c + 0.5f) / size).rgb;\n"
    "}\n"
    "\n"
    "struct EasuDirLen {\n"
    "    float2 dir;\n"
    "    float len;\n"
    "};\n"
    "\n"
    "static EasuDirLen fsr_easu_set(EasuDirLen st, float weight, float lA, float lB, float lC, float lD, float lE) {\n"
    "    /* Direction is the '+' difference around the bilinear centre; length is the shaped gradient magnitude. */\n"
    "    float dc = lD - lC;\n"
    "    float cb = lC - lB;\n"
    "    float lengthX = max(fabs(dc), fabs(cb));\n"
    "    lengthX = fsr_safe_rcp(lengthX);\n"
    "    float directionX = lD - lB;\n"
    "    st.dir.x += directionX * weight;\n"
    "    lengthX = fsr_saturate(fabs(directionX) * lengthX);\n"
    "    lengthX *= lengthX;\n"
    "    st.len += lengthX * weight;\n"
    "\n"
    "    float ec = lE - lC;\n"
    "    float ca = lC - lA;\n"
    "    float lengthY = max(fabs(ec), fabs(ca));\n"
    "    lengthY = fsr_safe_rcp(lengthY);\n"
    "    float directionY = lE - lA;\n"
    "    st.dir.y += directionY * weight;\n"
    "    lengthY = fsr_saturate(fabs(directionY) * lengthY);\n"
    "    lengthY *= lengthY;\n"
    "    st.len += lengthY * weight;\n"
    "    return st;\n"
    "}\n"
    "\n"
    "struct EasuAcc {\n"
    "    float3 color;\n"
    "    float weight;\n"
    "};\n"
    "\n"
    "static EasuAcc fsr_easu_tap(EasuAcc acc, float2 pixel_offset, float2 dir, float2 len, float negative_lobe,\n"
    "                            float clipping_point, float3 color) {\n"
    "    float2 rotated;\n"
    "    rotated.x = pixel_offset.x * dir.x + pixel_offset.y * dir.y;\n"
    "    rotated.y = pixel_offset.x * (-dir.y) + pixel_offset.y * dir.x;\n"
    "    rotated *= len;\n"
    "\n"
    "    float distance_squared = rotated.x * rotated.x + rotated.y * rotated.y;\n"
    "    distance_squared = min(distance_squared, clipping_point);\n"
    "\n"
    "    /* Approximation of lanczos2 without sin()/sqrt(): (25/16*(2/5*x^2-1)^2-(25/16-1)) * (1/4*x^2-1)^2. */\n"
    "    float weight_b = (2.0f / 5.0f) * distance_squared - 1.0f;\n"
    "    float weight_a = negative_lobe * distance_squared - 1.0f;\n"
    "    weight_b *= weight_b;\n"
    "    weight_a *= weight_a;\n"
    "    weight_b = (25.0f / 16.0f) * weight_b - (25.0f / 16.0f - 1.0f);\n"
    "    float weight = weight_b * weight_a;\n"
    "\n"
    "    acc.color += color * weight;\n"
    "    acc.weight += weight;\n"
    "    return acc;\n"
    "}\n"
    "\n"
    "fragment float4 pc_fsr_easu_fragment(UpscalerVertex in [[stage_in]],\n"
    "                                     constant UpscalerParams &params [[buffer(0)]],\n"
    "                                     texture2d<float> source [[texture(0)]],\n"
    "                                     sampler clamp_point [[sampler(0)]]) {\n"
    "    int2 ip = int2(floor(in.position.xy));\n"
    "    float2 in_size = params.input_size;\n"
    "    float2 out_size = params.output_size;\n"
    "\n"
    "    /* Position of the 'f' tap in input texel coordinates. */\n"
    "    float2 pp = (float2(ip) + 0.5f) * (in_size / out_size) - 0.5f;\n"
    "    float2 fp = floor(pp);\n"
    "    float2 frac = pp - fp;\n"
    "    int2 base = int2(fp);\n"
    "\n"
    "    /* 12-tap kernel:\n"
    "     *     b c\n"
    "     *   e f g h\n"
    "     *   i j k l\n"
    "     *     n o\n"
    "     */\n"
    "    float3 b = fsr_load_texel(source, clamp_point, in_size, base + int2(0, -1));\n"
    "    float3 c = fsr_load_texel(source, clamp_point, in_size, base + int2(1, -1));\n"
    "    float3 e = fsr_load_texel(source, clamp_point, in_size, base + int2(-1, 0));\n"
    "    float3 f = fsr_load_texel(source, clamp_point, in_size, base + int2(0, 0));\n"
    "    float3 g = fsr_load_texel(source, clamp_point, in_size, base + int2(1, 0));\n"
    "    float3 h = fsr_load_texel(source, clamp_point, in_size, base + int2(2, 0));\n"
    "    float3 i = fsr_load_texel(source, clamp_point, in_size, base + int2(-1, 1));\n"
    "    float3 j = fsr_load_texel(source, clamp_point, in_size, base + int2(0, 1));\n"
    "    float3 k = fsr_load_texel(source, clamp_point, in_size, base + int2(1, 1));\n"
    "    float3 l = fsr_load_texel(source, clamp_point, in_size, base + int2(2, 1));\n"
    "    float3 n = fsr_load_texel(source, clamp_point, in_size, base + int2(0, 2));\n"
    "    float3 o = fsr_load_texel(source, clamp_point, in_size, base + int2(1, 2));\n"
    "\n"
    "    float bL = fsr_luma(b), cL = fsr_luma(c), eL = fsr_luma(e), fL = fsr_luma(f), gL = fsr_luma(g);\n"
    "    float hL = fsr_luma(h), iL = fsr_luma(i), jL = fsr_luma(j), kL = fsr_luma(k), lL = fsr_luma(l);\n"
    "    float nL = fsr_luma(n), oL = fsr_luma(o);\n"
    "\n"
    "    EasuDirLen st;\n"
    "    st.dir = float2(0.0f);\n"
    "    st.len = 0.0f;\n"
    "    st = fsr_easu_set(st, (1.0f - frac.x) * (1.0f - frac.y), bL, eL, fL, gL, jL);\n"
    "    st = fsr_easu_set(st, frac.x * (1.0f - frac.y), cL, fL, gL, hL, kL);\n"
    "    st = fsr_easu_set(st, (1.0f - frac.x) * frac.y, fL, iL, jL, kL, nL);\n"
    "    st = fsr_easu_set(st, frac.x * frac.y, gL, jL, kL, lL, oL);\n"
    "\n"
    "    float2 dir = st.dir;\n"
    "    float len = st.len;\n"
    "    float2 dir2 = dir * dir;\n"
    "    float dir_r = dir2.x + dir2.y;\n"
    "    bool zero = dir_r < (1.0f / 32768.0f);\n"
    "    if (zero) {\n"
    "        dir = float2(1.0f, 0.0f);\n"
    "    } else {\n"
    "        dir *= 1.0f / sqrt(dir_r);\n"
    "    }\n"
    "\n"
    "    len *= 0.5f;\n"
    "    len *= len;\n"
    "\n"
    "    float stretch = (dir.x * dir.x + dir.y * dir.y) * fsr_safe_rcp(max(fabs(dir.x), fabs(dir.y)));\n"
    "    float2 len2 = float2(1.0f + (stretch - 1.0f) * len, 1.0f - 0.5f * len);\n"
    "    float lob = 0.5f + ((1.0f / 4.0f - 0.04f) - 0.5f) * len;\n"
    "    float clp = fsr_safe_rcp(lob);\n"
    "\n"
    "    float3 min4 = min(min(min(f, g), j), k);\n"
    "    float3 max4 = max(max(max(f, g), j), k);\n"
    "\n"
    "    EasuAcc acc;\n"
    "    acc.color = float3(0.0f);\n"
    "    acc.weight = 0.0f;\n"
    "    acc = fsr_easu_tap(acc, float2(0.0f, -1.0f) - frac, dir, len2, lob, clp, b);\n"
    "    acc = fsr_easu_tap(acc, float2(1.0f, -1.0f) - frac, dir, len2, lob, clp, c);\n"
    "    acc = fsr_easu_tap(acc, float2(-1.0f, 1.0f) - frac, dir, len2, lob, clp, i);\n"
    "    acc = fsr_easu_tap(acc, float2(0.0f, 1.0f) - frac, dir, len2, lob, clp, j);\n"
    "    acc = fsr_easu_tap(acc, float2(0.0f, 0.0f) - frac, dir, len2, lob, clp, f);\n"
    "    acc = fsr_easu_tap(acc, float2(-1.0f, 0.0f) - frac, dir, len2, lob, clp, e);\n"
    "    acc = fsr_easu_tap(acc, float2(1.0f, 1.0f) - frac, dir, len2, lob, clp, k);\n"
    "    acc = fsr_easu_tap(acc, float2(2.0f, 1.0f) - frac, dir, len2, lob, clp, l);\n"
    "    acc = fsr_easu_tap(acc, float2(2.0f, 0.0f) - frac, dir, len2, lob, clp, h);\n"
    "    acc = fsr_easu_tap(acc, float2(1.0f, 0.0f) - frac, dir, len2, lob, clp, g);\n"
    "    acc = fsr_easu_tap(acc, float2(1.0f, 2.0f) - frac, dir, len2, lob, clp, o);\n"
    "    acc = fsr_easu_tap(acc, float2(0.0f, 2.0f) - frac, dir, len2, lob, clp, n);\n"
    "\n"
    "    float3 pix = min(max4, max(min4, acc.color * fsr_safe_rcp(acc.weight)));\n"
    "    return float4(pix, 1.0f);\n"
    "}\n"
    "\n"
    "fragment float4 pc_fsr_rcas_fragment(UpscalerVertex in [[stage_in]],\n"
    "                                     constant UpscalerParams &params [[buffer(0)]],\n"
    "                                     texture2d<float> source [[texture(0)]],\n"
    "                                     sampler clamp_point [[sampler(0)]]) {\n"
    "    int2 sp = int2(floor(in.position.xy));\n"
    "    float2 size = params.input_size;\n"
    "\n"
    "    float3 b = fsr_load_texel(source, clamp_point, size, sp + int2(0, -1));\n"
    "    float3 d = fsr_load_texel(source, clamp_point, size, sp + int2(-1, 0));\n"
    "    float3 e = fsr_load_texel(source, clamp_point, size, sp);\n"
    "    float3 f = fsr_load_texel(source, clamp_point, size, sp + int2(1, 0));\n"
    "    float3 h = fsr_load_texel(source, clamp_point, size, sp + int2(0, 1));\n"
    "\n"
    "    float3 mn4 = min(min(min(b, d), f), h);\n"
    "    float3 mx4 = max(max(max(b, d), f), h);\n"
    "\n"
    "    /* Limiters: where the sharpened value would clip beyond {0,1}, solve for the largest lobe that does not.\n"
    "     * A zero denominator has a zero numerator here (a black ring max or a white ring min), so the guarded reciprocal\n"
    "     * keeps the exact limit. */\n"
    "    float3 hit_min;\n"
    "    hit_min.r = min(mn4.r, e.r) * fsr_safe_rcp(4.0f * mx4.r);\n"
    "    hit_min.g = min(mn4.g, e.g) * fsr_safe_rcp(4.0f * mx4.g);\n"
    "    hit_min.b = min(mn4.b, e.b) * fsr_safe_rcp(4.0f * mx4.b);\n"
    "    float3 hit_max;\n"
    "    hit_max.r = (1.0f - max(mx4.r, e.r)) * fsr_safe_rcp(4.0f * mn4.r - 4.0f);\n"
    "    hit_max.g = (1.0f - max(mx4.g, e.g)) * fsr_safe_rcp(4.0f * mn4.g - 4.0f);\n"
    "    hit_max.b = (1.0f - max(mx4.b, e.b)) * fsr_safe_rcp(4.0f * mn4.b - 4.0f);\n"
    "\n"
    "    float3 lobe = max(-hit_min, hit_max);\n"
    "    float limit = 0.25f - 1.0f / 16.0f;\n"
    "    float lobe_scalar = max(-limit, min(max(lobe.r, max(lobe.g, lobe.b)), 0.0f)) * params.sharpness;\n"
    "\n"
    "    /* 5-tap cross filter: e + lobe*(b+d+f+h), normalised by 4*lobe+1. */\n"
    "    float rcp_l = fsr_safe_rcp(4.0f * lobe_scalar + 1.0f);\n"
    "    float3 pix = (lobe_scalar * (b + d + h + f) + e) * rcp_l;\n"
    "    return float4(pix, 1.0f);\n"
    "}\n"
    "\n"
    "/* P6 temporal inputs (docs/design-2.0/renderer-macos.md): builds the MetalFX Temporal scaler's color, depth,\n"
    " * motion-vector and reactive-mask textures for one game pass. The motion vector is per-pixel camera reprojection\n"
    " * from the R2 depth and the current/previous GTE camera matrices, overridden by the R1 aux texture where a model\n"
    " * vertex carried a moving-object key (previous screen pixel minus current, in PS1 screen pixels). The layout of\n"
    " * TemporalInParams matches PcTemporalUniforms (src/pc/gpu/temporal.h). */\n"
    "struct TemporalInParams {\n"
    "    float cur_rot[9];\n"
    "    float cur_tr[3];\n"
    "    float cur_proj[3];\n"
    "    float prev_rot[9];\n"
    "    float prev_tr[3];\n"
    "    float prev_proj[3];\n"
    "    float area_x, area_y, area_w, area_h;\n"
    "    float vram_w, vram_h;\n"
    "    float in_w, in_h;\n"
    "    float jitter_x, jitter_y;\n"
    "    uint reset;\n"
    "    uint flags;\n"
    "    float pad0, pad1;\n"
    "};\n"
    "\n"
    "struct TemporalInOut {\n"
    "    float4 color [[color(0)]];\n"
    "    float4 motion [[color(1)]];\n"
    "    float4 reactive [[color(2)]];\n"
    "    float depth [[depth(any)]];\n"
    "};\n"
    "\n"
    "fragment TemporalInOut pc_temporal_input_fragment(UpscalerVertex in [[stage_in]],\n"
    "                                                  constant TemporalInParams &p [[buffer(0)]],\n"
    "                                                  texture2d<float> color_src [[texture(0)]],\n"
    "                                                  depth2d<float> depth_src [[texture(1)]],\n"
    "                                                  texture2d<float> aux_src [[texture(2)]],\n"
    "                                                  sampler color_sampler [[sampler(0)]],\n"
    "                                                  sampler point_sampler [[sampler(1)]]) {\n"
    "    TemporalInOut out;\n"
    "    float2 inv = float2(1.0) / max(float2(p.in_w, p.in_h), float2(1.0));\n"
    "    float2 uv = in.position.xy * inv;\n"
    "    float3 c = color_src.sample(color_sampler, uv).rgb;\n"
    "    float2 vram_uv = (float2(p.area_x, p.area_y) + uv * float2(p.area_w, p.area_h)) /\n"
    "                     max(float2(p.vram_w, p.vram_h), float2(1.0));\n"
    "    float depth01 = clamp(depth_src.sample(point_sampler, vram_uv), 0.0, 1.0);\n"
    "    float4 aux = aux_src.sample(point_sampler, vram_uv);\n"
    "    float reactive = clamp(aux.r, 0.0, 1.0);\n"
    "    float2 motion_px = float2(0.0);\n"
    "    float sx = p.area_x + uv.x * p.area_w;\n"
    "    float sy = p.area_y + uv.y * p.area_h;\n"
    "    /* The R1 geometry was jittered by p.jitter_x/y input pixels; motion vectors are in the unjittered reference\n"
    "     * frame and the scaler receives jitterOffsetX/Y separately. */\n"
    "    float cxs = sx - p.jitter_x * p.area_w / max(p.in_w, 1.0);\n"
    "    float cys = sy - p.jitter_y * p.area_h / max(p.in_h, 1.0);\n"
    "\n"
    "    if (aux.a > 0.5 && (p.flags & 2u) != 0u) {\n"
    "        motion_px.x = aux.g * p.in_w / max(p.area_w, 1.0);\n"
    "        motion_px.y = aux.b * p.in_h / max(p.area_h, 1.0);\n"
    "    } else if (depth01 > 0.0 && depth01 < 0.9995 && p.cur_proj[0] > 0.0 && p.prev_proj[0] > 0.0) {\n"
    "        float z = depth01 * 65535.0;\n"
    "        float cx = (cxs - p.cur_proj[1]) / p.cur_proj[0] * z;\n"
    "        float cy = (cys - p.cur_proj[2]) / p.cur_proj[0] * z;\n"
    "        float dx = cx - p.cur_tr[0];\n"
    "        float dy = cy - p.cur_tr[1];\n"
    "        float dz = z - p.cur_tr[2];\n"
    "        float wx = p.cur_rot[0] * dx + p.cur_rot[3] * dy + p.cur_rot[6] * dz;\n"
    "        float wy = p.cur_rot[1] * dx + p.cur_rot[4] * dy + p.cur_rot[7] * dz;\n"
    "        float wz = p.cur_rot[2] * dx + p.cur_rot[5] * dy + p.cur_rot[8] * dz;\n"
    "        float px = p.prev_rot[0] * wx + p.prev_rot[1] * wy + p.prev_rot[2] * wz + p.prev_tr[0];\n"
    "        float py = p.prev_rot[3] * wx + p.prev_rot[4] * wy + p.prev_rot[5] * wz + p.prev_tr[1];\n"
    "        float pz = p.prev_rot[6] * wx + p.prev_rot[7] * wy + p.prev_rot[8] * wz + p.prev_tr[2];\n"
    "        if (pz > 0.5) {\n"
    "            float psx = p.prev_proj[1] + p.prev_proj[0] * px / pz;\n"
    "            float psy = p.prev_proj[2] + p.prev_proj[0] * py / pz;\n"
    "            if (psx < p.area_x - p.area_w || psx > p.area_x + 2.0 * p.area_w ||\n"
    "                psy < p.area_y - p.area_h || psy > p.area_y + 2.0 * p.area_h) {\n"
    "                reactive = 1.0;\n"
    "            } else {\n"
    "                motion_px.x = (psx - cxs) * p.in_w / max(p.area_w, 1.0);\n"
    "                motion_px.y = (psy - cys) * p.in_h / max(p.area_h, 1.0);\n"
    "            }\n"
    "        } else {\n"
    "            reactive = 1.0;\n"
    "        }\n"
    "    } else {\n"
    "        reactive = 1.0;\n"
    "    }\n"
    "    out.color = float4(c, 1.0);\n"
    "    out.motion = float4(motion_px, 0.0, 0.0);\n"
    "    out.reactive = float4(reactive, 0.0, 0.0, 0.0);\n"
    "    out.depth = depth01;\n"
    "    return out;\n"
    "}\n"
;

struct PcMetalPresenter;

struct PcMetalPresenter {
    SDL_Window *window;
    SDL_MetalView view;
    CAMetalLayer *layer;
    id<MTLDevice> device;
    id<MTLCommandQueue> queue;
    id<MTLRenderPipelineState> pipeline;
    id<MTLRenderPipelineState> gpu_pipeline;
    id<MTLSamplerState> sampler;
    id<MTLTexture> texture;
    u32 tex_w, tex_h;
    u8 *rgba;
    size_t rgba_size;
    PcPresenterConfig config;
    u32 drawable_w, drawable_h;
    id<MTLCommandBuffer> pending;
    id<CAMetalDrawable> pending_drawable;
    /* FSR 1 (only when config.upscaler == PC_UPSCALER_FSR1) */
    id<MTLRenderPipelineState> fsr_easu_pipeline;
    id<MTLRenderPipelineState> fsr_rcas_pipeline;
    id<MTLSamplerState> clamp_sampler;
    id<MTLTexture> easu_tex, rcas_tex;
    u32 easu_w, easu_h, rcas_w, rcas_h;
    /* R1 GPU renderer display source (only when an upscaler is active on the GPU path) */
    id<MTLTexture> gpu_src_tex;
    u32 gpu_src_w, gpu_src_h;
    /* MetalFX Spatial (only when config.upscaler == PC_UPSCALER_METALFX_SPATIAL) */
    id mfx_scaler;
    id<MTLTexture> mfx_tex;
    u32 mfx_in_w, mfx_in_h, mfx_out_w, mfx_out_h;
    /* MetalFX Temporal (P6, only when config.upscaler == PC_UPSCALER_METALFX_TEMPORAL) */
    id mfx_temporal_scaler;
    id<MTLTexture> mfx_temporal_tex;
    id<MTLTexture> temporal_color_tex, temporal_depth_tex, temporal_motion_tex, temporal_reactive_tex;
    u32 t_col_w, t_col_h, t_depth_w, t_depth_h, t_motion_w, t_motion_h, t_reactive_w, t_reactive_h;
    id<MTLRenderPipelineState> temporal_input_pipeline;
    id<MTLSamplerState> clamp_linear_sampler;
    PcTemporalFrame temporal_frame;
    int temporal_have_frame;
    int temporal_pending_reset;
    int temporal_reactive_mask;
    int temporal_fallback_logged;
    uint64_t temporal_last_serial;
    u32 temporal_last_draw_w, temporal_last_draw_h, temporal_last_out_w, temporal_last_out_h;
    int suspended;              /* lifecycle inactive: release pending drawable, skip encoding until resumed */
};

struct PcMetalRect {
    float x0, y0, x1, y1;
};

struct PcMetalGpuDisplayParams {
    float uv0_x, uv0_y, uv1_x, uv1_y;
    u32 start_x, start_y, area_w, area_h;
    u32 blank, depth24;
};

struct PcMetalUpscalerParams {
    float input_w, input_h;
    float output_w, output_h;
    float sharpness, pad;
};

_Static_assert(sizeof(struct PcMetalUpscalerParams) == 24, "MSL UpscalerParams layout");
_Static_assert(sizeof(PcTemporalUniforms) == 176, "MSL TemporalInParams layout");

static void drain_metal_queue(PcMetalPresenter *p);

static void set_err(char *err, size_t n, const char *fmt, ...) {
    va_list ap;

    if (err != NULL && n != 0) {
        va_start(ap, fmt);
        vsnprintf(err, n, fmt, ap);
        va_end(ap);
    }
}

static const char *ns_error(NSError *e, char *buf, size_t n) {
    const char *text = e != nil ? [[e localizedDescription] UTF8String] : "unknown error";

    if (text == NULL) text = "unknown error";
    snprintf(buf, n, "%s", text);
    return buf;
}

static void sync_drawable_size(PcMetalPresenter *p) {
    int w = 0, h = 0;

    if (p == NULL || p->layer == nil) return;
    if (SDL_GetWindowSizeInPixels(p->window, &w, &h) && w > 0 && h > 0) {
        if ((u32)w != p->drawable_w || (u32)h != p->drawable_h) {
            p->drawable_w = (u32)w;
            p->drawable_h = (u32)h;
            p->layer.drawableSize = CGSizeMake((CGFloat)w, (CGFloat)h);
            p->temporal_pending_reset = 1;
            p->temporal_last_serial = 0;
            PC_LOG_INFO("metal", "drawable %ux%u layer=%.0fx%.0f bounds=%.0fx%.0f scale=%.1f", w, h,
                        p->layer.drawableSize.width, p->layer.drawableSize.height, p->layer.bounds.size.width,
                        p->layer.bounds.size.height, p->layer.contentsScale);
        }
    }
}

static PcGpuFamily query_family_enum(id<MTLDevice> device) {
#if TARGET_OS_OSX || !TARGET_OS_SIMULATOR
    if (@available(iOS 26.0, macOS 26.0, *)) {
        if ([device supportsFamily:MTLGPUFamilyMetal4]) return PC_GPU_FAMILY_METAL4;
    }
#endif
    if (@available(iOS 16.0, macOS 13.0, *)) {
        if ([device supportsFamily:MTLGPUFamilyMetal3]) return PC_GPU_FAMILY_METAL3;
    }
    if ([device supportsFamily:MTLGPUFamilyApple9]) return PC_GPU_FAMILY_APPLE9;
    if ([device supportsFamily:MTLGPUFamilyApple8]) return PC_GPU_FAMILY_APPLE8;
    if ([device supportsFamily:MTLGPUFamilyApple7]) return PC_GPU_FAMILY_APPLE7;
#if TARGET_OS_OSX
    if ([device supportsFamily:MTLGPUFamilyMac2]) return PC_GPU_FAMILY_MAC2;
#endif
    return PC_GPU_FAMILY_LEGACY;
}

static void query_family(id<MTLDevice> device, char *out, size_t n) {
    switch (query_family_enum(device)) {
    case PC_GPU_FAMILY_METAL4: snprintf(out, n, "metal4"); break;
    case PC_GPU_FAMILY_METAL3: snprintf(out, n, "metal3"); break;
    case PC_GPU_FAMILY_APPLE9: snprintf(out, n, "apple9"); break;
    case PC_GPU_FAMILY_APPLE8: snprintf(out, n, "apple8"); break;
    case PC_GPU_FAMILY_APPLE7: snprintf(out, n, "apple7"); break;
    case PC_GPU_FAMILY_MAC2: snprintf(out, n, "mac2"); break;
    default: snprintf(out, n, "common"); break;
    }
}

static u32 policy_bpp(const PcGpuDeviceInfo *info) {
#if TARGET_OS_IPHONE
    if (info != NULL && info->platform == PC_GPU_PLATFORM_IOS) return PC_GPU_R1_TEMPORAL_BPP;
#else
    (void)info;
#endif
    return PC_GPU_R1_TARGET_BPP;
}

static void fill_device_info(id<MTLDevice> device, PcGpuDeviceInfo *info) {
    pc_gpu_device_info_init(info);
    if (device == nil) return;
    info->available = 1;
    info->arch = pc_gpu_arch_name();
    {
        const char *name = [[device name] UTF8String];
        info->vendor = pc_gpu_vendor_parse(name);
        if (info->vendor == PC_GPU_VENDOR_UNKNOWN && [device supportsFamily:MTLGPUFamilyApple7])
            info->vendor = PC_GPU_VENDOR_APPLE;
    }
    info->family = query_family_enum(device);
    info->unified_memory = [device hasUnifiedMemory] ? 1 : 0;
    info->recommended_working_set = (uint64_t)[device recommendedMaxWorkingSetSize];
    info->max_texture_dim = pc_gpu_default_max_texture_dim(info->vendor);
#if TARGET_OS_IPHONE
    info->platform = PC_GPU_PLATFORM_IOS;
    info->is_simulator = TARGET_OS_SIMULATOR ? 1 : 0;
    info->form_factor = ([[UIDevice currentDevice] userInterfaceIdiom] == UIUserInterfaceIdiomPad)
                            ? PC_GPU_FORM_FACTOR_TABLET : PC_GPU_FORM_FACTOR_PHONE;
    info->physical_memory = (uint64_t)[[NSProcessInfo processInfo] physicalMemory];
    info->thermal_state = (int)[[NSProcessInfo processInfo] thermalState];
    info->low_power_mode = [[NSProcessInfo processInfo] isLowPowerModeEnabled] ? 1 : 0;
    if (info->family == PC_GPU_FAMILY_UNKNOWN || info->family == PC_GPU_FAMILY_LEGACY)
        info->max_texture_dim = 8192u;
#elif TARGET_OS_OSX
    info->platform = PC_GPU_PLATFORM_MACOS;
    info->form_factor = PC_GPU_FORM_FACTOR_DESKTOP;
#endif
}

static void fill_metalfx_probe(id<MTLDevice> device, PcMetalFxProbe *probe) {
    memset(probe, 0, sizeof(*probe));
    if (device == nil) return;
#if PC_METALFX
    if (@available(iOS 16.0, macOS 13.0, *)) {
        probe->os_supports = 1;
        probe->device_supports_spatial = [MTLFXSpatialScalerDescriptor supportsDevice:device] ? 1 : 0;
        probe->device_supports_temporal = [MTLFXTemporalScalerDescriptor supportsDevice:device] ? 1 : 0;
        if (@available(iOS 17.4, macOS 14.4, *)) probe->os_reactive_mask = 1;
    }
#endif
}

void pc_metal_query_caps(PcMetalCaps *out) {
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    snprintf(out->architecture, sizeof(out->architecture), "%s", pc_gpu_arch_name());
    snprintf(out->gpu_kind, sizeof(out->gpu_kind), "none");
    @autoreleasepool {
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        PcGpuDeviceInfo info;
        PcGpuScalePolicy policy;
        PcMetalFxProbe probe;
        PcMetalFxCaps mfx;

        if (device == nil) {
            snprintf(out->reason, sizeof(out->reason), "no Metal device");
            return;
        }
        out->available = 1;
        {
            const char *name = [[device name] UTF8String];
            snprintf(out->device_name, sizeof(out->device_name), "%s", name != NULL ? name : "Metal device");
        }
        fill_device_info(device, &info);
        query_family(device, out->family, sizeof(out->family));
        fill_metalfx_probe(device, &probe);
        pc_gpu_scale_policy(&info, policy_bpp(&info), &policy);
        pc_metal_fx_caps_policy(&info, &probe, &mfx);
        snprintf(out->architecture, sizeof(out->architecture), "%s", info.arch != NULL ? info.arch : pc_gpu_arch_name());
        snprintf(out->gpu_kind, sizeof(out->gpu_kind), "%s", pc_gpu_vendor_name(info.vendor));
        out->unified_memory = info.unified_memory;
        out->recommended_working_set = info.recommended_working_set;
        out->max_texture_dim = policy.max_texture_dim;
        out->max_gpu_scale = policy.max_scale;
        out->default_gpu_scale = policy.default_scale;
        snprintf(out->scale_reason, sizeof(out->scale_reason), "%s", policy.reason);
        out->metal_fx_spatial = mfx.spatial;
        out->metal_fx_temporal = mfx.temporal;
        out->metal_fx_temporal_reactive = mfx.temporal_reactive;
        if (mfx.reason[0] != 0) snprintf(out->reason, sizeof(out->reason), "%s", mfx.reason);
        [device release];
    }
}

void pc_metal_query_upscaler_caps(PcUpscalerCaps *out, PcUpscaler selected, PcUpscalerQuality quality) {
    if (out == NULL) return;
    pc_upscaler_caps_init(out, selected, quality);
    @autoreleasepool {
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        PcUpscalerMenuEntry *fsr = pc_upscaler_caps_entry(out, PC_UPSCALER_FSR1);
        PcUpscalerMenuEntry *spatial = pc_upscaler_caps_entry(out, PC_UPSCALER_METALFX_SPATIAL);
        PcUpscalerMenuEntry *temporal = pc_upscaler_caps_entry(out, PC_UPSCALER_METALFX_TEMPORAL);
        PcGpuDeviceInfo info;
        PcGpuScalePolicy policy;
        PcMetalFxProbe probe;
        PcMetalFxCaps mfx;

        if (device == nil) {
            snprintf(out->gpu_kind, sizeof(out->gpu_kind), "none");
            snprintf(out->gpu_scale_reason, sizeof(out->gpu_scale_reason), "no Metal device");
            if (fsr != NULL) {
                fsr->available = 0;
                snprintf(fsr->reason, sizeof(fsr->reason), "no Metal device");
            }
            if (spatial != NULL) {
                spatial->available = 0;
                snprintf(spatial->reason, sizeof(spatial->reason), "no Metal device");
            }
            if (temporal != NULL) {
                temporal->available = 0;
                snprintf(temporal->reason, sizeof(temporal->reason), "no Metal device");
            }
            return;
        }
        fill_device_info(device, &info);
        fill_metalfx_probe(device, &probe);
        pc_gpu_scale_policy(&info, policy_bpp(&info), &policy);
        pc_metal_fx_caps_policy(&info, &probe, &mfx);
        snprintf(out->architecture, sizeof(out->architecture), "%s", info.arch != NULL ? info.arch : pc_gpu_arch_name());
        snprintf(out->gpu_kind, sizeof(out->gpu_kind), "%s", pc_gpu_vendor_name(info.vendor));
        out->unified_memory = info.unified_memory;
        out->recommended_working_set = (unsigned long long)info.recommended_working_set;
        out->max_texture_dim = policy.max_texture_dim;
        out->max_gpu_scale = policy.max_scale;
        out->default_gpu_scale = policy.default_scale;
        snprintf(out->gpu_scale_reason, sizeof(out->gpu_scale_reason), "%s", policy.reason);
        if (fsr != NULL) {
            fsr->available = 1;
            fsr->reason[0] = 0;
        }
        if (spatial != NULL) {
            spatial->available = mfx.spatial;
            if (mfx.spatial) spatial->reason[0] = 0;
            else snprintf(spatial->reason, sizeof(spatial->reason), "%s", mfx.reason);
        }
        if (temporal != NULL) {
            temporal->available = mfx.temporal;
            if (mfx.temporal) temporal->reason[0] = 0;
            else snprintf(temporal->reason, sizeof(temporal->reason), "%s", mfx.reason);
            out->metalfx_temporal_reactive = mfx.temporal && mfx.temporal_reactive ? 1 : 0;
        }
        [device release];
    }
}

int pc_metal_available(void) {
    int available = 0;
    @autoreleasepool {
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        if (device != nil) {
            available = 1;
            [device release];
        }
    }
    return available;
}

static id<MTLLibrary> make_library_named(PcMetalPresenter *p, const char *source, const char *metallib_name,
                                        char *err, size_t err_size) {
    id<MTLLibrary> library = nil;
    NSError *e = nil;
    char base_buf[4096];

    base_buf[0] = 0;
    const char *base = SDL_GetBasePath();  /* SDL3 caches this const string; do not free it */
    if (base != NULL) {
        snprintf(base_buf, sizeof(base_buf), "%s", base);
    }
    if (base_buf[0] != 0) {
        const char *prefixes[] = {"", "../", "../Resources/"};
        for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]) && library == nil; i++) {
            char path[4096];
            snprintf(path, sizeof(path), "%s%s%s", base_buf, prefixes[i], metallib_name);
            NSString *file = [NSString stringWithUTF8String:path];
            if (file != nil && [[NSFileManager defaultManager] fileExistsAtPath:file]) {
                library = [p->device newLibraryWithURL:[NSURL fileURLWithPath:file] error:&e];
            }
        }
    }
    if (library == nil) {
        e = nil;
        library = [p->device newLibraryWithSource:[NSString stringWithUTF8String:source] options:nil error:&e];
    }
    if (library == nil) {
        char why[256];
        set_err(err, err_size, "cannot compile the Metal shader %s: %s", metallib_name, ns_error(e, why, sizeof(why)));
    }
    return library;
}

static id<MTLLibrary> make_library(PcMetalPresenter *p, char *err, size_t err_size) {
    return make_library_named(p, kMetalShaderSource, "presenter.metallib", err, err_size);
}

static id<MTLLibrary> make_upscaler_library(PcMetalPresenter *p, char *err, size_t err_size) {
    return make_library_named(p, kMetalUpscalerShaderSource, "upscaler.metallib", err, err_size);
}

static id<MTLRenderPipelineState> make_pipeline(PcMetalPresenter *p, id<MTLLibrary> library, const char *vs_name,
                                                const char *fs_name, MTLPixelFormat format, char *err, size_t err_size) {
    id<MTLFunction> vs = [library newFunctionWithName:[NSString stringWithUTF8String:vs_name]];
    id<MTLFunction> fs = [library newFunctionWithName:[NSString stringWithUTF8String:fs_name]];
    id<MTLRenderPipelineState> pipeline = nil;
    NSError *pe = nil;
    char why[256];

    if (vs == nil || fs == nil) {
        set_err(err, err_size, "the Metal shader has no %s/%s entry points", vs_name, fs_name);
        if (vs != nil) [vs release];
        if (fs != nil) [fs release];
        return nil;
    }
    MTLRenderPipelineDescriptor *pd = [[MTLRenderPipelineDescriptor alloc] init];
    pd.vertexFunction = vs;
    pd.fragmentFunction = fs;
    pd.colorAttachments[0].pixelFormat = format;
    pipeline = [p->device newRenderPipelineStateWithDescriptor:pd error:&pe];
    [pd release];
    [vs release];
    [fs release];
    if (pipeline == nil) {
        set_err(err, err_size, "cannot create the Metal %s pipeline: %s", fs_name, ns_error(pe, why, sizeof(why)));
    }
    return pipeline;
}

static id<MTLRenderPipelineState> make_temporal_pipeline(PcMetalPresenter *p, id<MTLLibrary> library, char *err,
                                                        size_t err_size) {
    id<MTLFunction> vs = [library newFunctionWithName:@"pc_upscaler_vertex"];
    id<MTLFunction> fs = [library newFunctionWithName:@"pc_temporal_input_fragment"];
    id<MTLRenderPipelineState> pipeline = nil;
    NSError *pe = nil;
    char why[256];

    if (vs == nil || fs == nil) {
        set_err(err, err_size, "the Metal upscaler shader has no temporal input entry points");
        if (vs != nil) [vs release];
        if (fs != nil) [fs release];
        return nil;
    }
    MTLRenderPipelineDescriptor *pd = [[MTLRenderPipelineDescriptor alloc] init];
    pd.vertexFunction = vs;
    pd.fragmentFunction = fs;
    pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    pd.colorAttachments[1].pixelFormat = MTLPixelFormatRGBA16Float;
    pd.colorAttachments[2].pixelFormat = MTLPixelFormatR8Unorm;
    pd.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
    pipeline = [p->device newRenderPipelineStateWithDescriptor:pd error:&pe];
    [pd release];
    [vs release];
    [fs release];
    if (pipeline == nil) {
        set_err(err, err_size, "cannot create the Metal temporal input pipeline: %s",
                ns_error(pe, why, sizeof(why)));
    }
    return pipeline;
}

PcMetalPresenter *pc_metal_presenter_create(void *sdl_window, const PcPresenterConfig *config, char *err, size_t err_size) {
    PcMetalPresenter *p = (PcMetalPresenter *)calloc(1, sizeof(*p));

    if (p == NULL) {
        set_err(err, err_size, "out of memory");
        return NULL;
    }
    if (sdl_window == NULL) {
        set_err(err, err_size, "no SDL window");
        free(p);
        return NULL;
    }
    if (config != NULL) p->config = *config;
    if (p->config.kind == PC_PRESENTER_AUTO) p->config.kind = PC_PRESENTER_METAL;
    p->window = (SDL_Window *)sdl_window;
    @autoreleasepool {
        p->device = MTLCreateSystemDefaultDevice();
        if (p->device == nil) {
            set_err(err, err_size, "no Metal device");
            free(p);
            return NULL;
        }
        if (p->config.upscaler != PC_UPSCALER_OFF) {
            PcUpscalerCaps caps;
            PcUpscalerMenuEntry *entry;
            if (p->config.upscaler != PC_UPSCALER_FSR1 && p->config.upscaler != PC_UPSCALER_METALFX_SPATIAL &&
                p->config.upscaler != PC_UPSCALER_METALFX_TEMPORAL) {
                set_err(err, err_size, "unknown Metal upscaler option %d", (int)p->config.upscaler);
                [p->device release];
                free(p);
                return NULL;
            }
            pc_metal_query_upscaler_caps(&caps, p->config.upscaler, p->config.upscaler_quality);
            entry = pc_upscaler_caps_entry(&caps, p->config.upscaler);
            if (entry == NULL || !entry->selectable || !entry->available) {
                set_err(err, err_size, "upscaler %s unavailable: %s", pc_upscaler_name(p->config.upscaler),
                        entry != NULL && entry->reason[0] ? entry->reason : "not supported");
                [p->device release];
                free(p);
                return NULL;
            }
        }
        p->view = SDL_Metal_CreateView(p->window);
        if (p->view == NULL) {
            set_err(err, err_size, "SDL_Metal_CreateView: %s", SDL_GetError());
            [p->device release];
            free(p);
            return NULL;
        }
        p->layer = (CAMetalLayer *)SDL_Metal_GetLayer(p->view);
        if (p->layer == nil) {
            set_err(err, err_size, "SDL_Metal_GetLayer: %s", SDL_GetError());
            SDL_Metal_DestroyView(p->view);
            [p->device release];
            free(p);
            return NULL;
        }
        p->layer.device = p->device;
        p->layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        p->layer.framebufferOnly = YES;
        p->queue = [p->device newCommandQueue];
        if (p->queue == nil) {
            set_err(err, err_size, "cannot create the Metal command queue");
            goto fail;
        }
        {
            id<MTLLibrary> library = make_library(p, err, err_size);
            if (library == nil) goto fail;
            p->pipeline = make_pipeline(p, library, "pc_presenter_vertex", "pc_presenter_fragment",
                                        MTLPixelFormatBGRA8Unorm, err, err_size);
            p->gpu_pipeline = make_pipeline(p, library, "pc_presenter_vertex", "pc_presenter_gpu_fragment",
                                            MTLPixelFormatBGRA8Unorm, err, err_size);
            [library release];
            if (p->pipeline == nil || p->gpu_pipeline == nil) goto fail;
        }
        if (p->config.upscaler == PC_UPSCALER_FSR1 || p->config.upscaler == PC_UPSCALER_METALFX_TEMPORAL) {
            id<MTLLibrary> library;
            MTLSamplerDescriptor *sd = [[MTLSamplerDescriptor alloc] init];
            sd.minFilter = MTLSamplerMinMagFilterNearest;
            sd.magFilter = MTLSamplerMinMagFilterNearest;
            sd.mipFilter = MTLSamplerMipFilterNotMipmapped;
            sd.sAddressMode = MTLSamplerAddressModeClampToEdge;
            sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
            p->clamp_sampler = [p->device newSamplerStateWithDescriptor:sd];
            if (p->config.upscaler == PC_UPSCALER_METALFX_TEMPORAL) {
                sd.minFilter = MTLSamplerMinMagFilterLinear;
                sd.magFilter = MTLSamplerMinMagFilterLinear;
                p->clamp_linear_sampler = [p->device newSamplerStateWithDescriptor:sd];
            }
            [sd release];
            if (p->clamp_sampler == nil || (p->config.upscaler == PC_UPSCALER_METALFX_TEMPORAL &&
                                            p->clamp_linear_sampler == nil)) {
                set_err(err, err_size, "cannot create the Metal clamp sampler state");
                goto fail;
            }
            library = make_upscaler_library(p, err, err_size);
            if (library == nil) goto fail;
            if (p->config.upscaler == PC_UPSCALER_FSR1) {
                p->fsr_easu_pipeline = make_pipeline(p, library, "pc_upscaler_vertex", "pc_fsr_easu_fragment",
                                                     MTLPixelFormatRGBA8Unorm, err, err_size);
                p->fsr_rcas_pipeline = make_pipeline(p, library, "pc_upscaler_vertex", "pc_fsr_rcas_fragment",
                                                     MTLPixelFormatRGBA8Unorm, err, err_size);
                if (p->fsr_easu_pipeline == nil || p->fsr_rcas_pipeline == nil) {
                    [library release];
                    goto fail;
                }
            } else {
                p->temporal_input_pipeline = make_temporal_pipeline(p, library, err, err_size);
                if (p->temporal_input_pipeline == nil) {
                    [library release];
                    goto fail;
                }
            }
            [library release];
        }
        if (p->config.upscaler == PC_UPSCALER_METALFX_TEMPORAL) p->temporal_pending_reset = 1;
        {
            MTLSamplerDescriptor *sd = [[MTLSamplerDescriptor alloc] init];
            BOOL linear = p->config.filter == PC_PRESENTER_FILTER_LINEAR;
            sd.minFilter = linear ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
            sd.magFilter = linear ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
            sd.mipFilter = MTLSamplerMipFilterNotMipmapped;
            sd.sAddressMode = MTLSamplerAddressModeClampToEdge;
            sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
            p->sampler = [p->device newSamplerStateWithDescriptor:sd];
            [sd release];
            if (p->sampler == nil) {
                set_err(err, err_size, "cannot create the Metal sampler state");
                goto fail;
            }
        }
        {
            int w = 0, h = 0;
            if (SDL_GetWindowSizeInPixels(p->window, &w, &h) && w > 0 && h > 0) {
                p->drawable_w = (u32)w;
                p->drawable_h = (u32)h;
                p->layer.drawableSize = CGSizeMake((CGFloat)w, (CGFloat)h);
            }
        }
        return p;
fail:
        if (p->pending_drawable != nil) [p->pending_drawable release];
        if (p->pending != nil) [p->pending release];
        p->pending = nil;
        p->pending_drawable = nil;
        if (p->mfx_scaler != nil) [(id)p->mfx_scaler release];
        if (p->mfx_tex != nil) [p->mfx_tex release];
        /* MetalFX Temporal's MPSGraph-backed V4 scaler aborts in its destructor when deallocated from an atexit
         * handler (Apple ANEHelper mutex); leave the process-lifetime scaler to process teardown. Resizes and
         * option changes still release it normally in release_mfx_temporal_scaler. */
        if (p->mfx_temporal_scaler != nil) p->mfx_temporal_scaler = nil;
        if (p->mfx_temporal_tex != nil) [p->mfx_temporal_tex release];
        if (p->temporal_color_tex != nil) [p->temporal_color_tex release];
        if (p->temporal_depth_tex != nil) [p->temporal_depth_tex release];
        if (p->temporal_motion_tex != nil) [p->temporal_motion_tex release];
        if (p->temporal_reactive_tex != nil) [p->temporal_reactive_tex release];
        if (p->temporal_input_pipeline != nil) [p->temporal_input_pipeline release];
        if (p->clamp_linear_sampler != nil) [p->clamp_linear_sampler release];
        if (p->easu_tex != nil) [p->easu_tex release];
        if (p->rcas_tex != nil) [p->rcas_tex release];
        if (p->gpu_src_tex != nil) [p->gpu_src_tex release];
        if (p->clamp_sampler != nil) [p->clamp_sampler release];
        if (p->fsr_easu_pipeline != nil) [p->fsr_easu_pipeline release];
        if (p->fsr_rcas_pipeline != nil) [p->fsr_rcas_pipeline release];
        if (p->texture != nil) [p->texture release];
        if (p->sampler != nil) [p->sampler release];
        if (p->pipeline != nil) [p->pipeline release];
        if (p->gpu_pipeline != nil) [p->gpu_pipeline release];
        if (p->queue != nil) [p->queue release];
        SDL_Metal_DestroyView(p->view);
        [p->device release];
        free(p->rgba);
        free(p);
        return NULL;
    }
}

int pc_metal_presenter_resize(PcMetalPresenter *p, u32 width, u32 height, char *err, size_t err_size) {
    if (p == NULL || p->layer == nil) {
        set_err(err, err_size, "no Metal presenter");
        return -1;
    }
    if (width == 0 || height == 0) {
        set_err(err, err_size, "an empty drawable size");
        return -1;
    }
    p->drawable_w = width;
    p->drawable_h = height;
    p->layer.drawableSize = CGSizeMake((CGFloat)width, (CGFloat)height);
    p->temporal_pending_reset = 1;    /* safe invalidation of temporal history on resize */
    p->temporal_last_serial = 0;
    return 0;
}

int pc_metal_presenter_set_fullscreen(PcMetalPresenter *p, int fullscreen, char *err, size_t err_size) {
    if (p == NULL) {
        set_err(err, err_size, "no Metal presenter");
        return -1;
    }
    if (!SDL_SetWindowFullscreen(p->window, fullscreen != 0)) {
        set_err(err, err_size, "cannot change fullscreen: %s", SDL_GetError());
        return -1;
    }
    sync_drawable_size(p);
    return 0;
}

static int ensure_texture(PcMetalPresenter *p, u32 w, u32 h, char *err, size_t err_size) {
    if (p->texture != nil && p->tex_w == w && p->tex_h == h) return 0;
    if (p->texture != nil) {
        [p->texture release];
        p->texture = nil;
        p->tex_w = p->tex_h = 0;
    }
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                 width:w
                                                                                height:h
                                                                             mipmapped:NO];
    td.usage = MTLTextureUsageShaderRead;
    td.storageMode = MTLStorageModeShared;
    p->texture = [p->device newTextureWithDescriptor:td];
    if (p->texture == nil) {
        set_err(err, err_size, "cannot create the %ux%u Metal texture", w, h);
        return -1;
    }
    p->tex_w = w;
    p->tex_h = h;
    return 0;
}

static int ensure_target_texture(PcMetalPresenter *p, id<MTLTexture> *tex, u32 *tw, u32 *th, u32 w, u32 h,
                                 char *err, size_t err_size) {
    MTLTextureDescriptor *td;

    if (*tex != nil && *tw == w && *th == h) return 0;
    if (*tex != nil) {
        [*tex release];
        *tex = nil;
    }
    *tw = *th = 0;
    td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                             width:w
                                                            height:h
                                                         mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    td.storageMode = MTLStorageModePrivate;
    *tex = [p->device newTextureWithDescriptor:td];
    if (*tex == nil) {
        set_err(err, err_size, "cannot create the %ux%u Metal upscaler target", w, h);
        return -1;
    }
    *tw = w;
    *th = h;
    return 0;
}

static int ensure_mfx_scaler(PcMetalPresenter *p, u32 in_w, u32 in_h, u32 out_w, u32 out_h,
                             char *err, size_t err_size) {
    if (p->mfx_scaler != nil && p->mfx_tex != nil && p->mfx_in_w == in_w && p->mfx_in_h == in_h &&
        p->mfx_out_w == out_w && p->mfx_out_h == out_h) {
        return 0;
    }
    if (p->mfx_scaler != nil) {
        [(id)p->mfx_scaler release];
        p->mfx_scaler = nil;
    }
    if (p->mfx_tex != nil) {
        [p->mfx_tex release];
        p->mfx_tex = nil;
    }
    p->mfx_in_w = p->mfx_in_h = p->mfx_out_w = p->mfx_out_h = 0;
#if !PC_METALFX
    set_err(err, err_size, "MetalFX is not available in this build (the iOS Simulator SDK has no MetalFX framework)");
    return -1;
#else
    if (@available(iOS 16.0, macOS 13.0, *)) {
        if (![MTLFXSpatialScalerDescriptor supportsDevice:p->device]) {
            set_err(err, err_size, "graphics device does not support MetalFX");
            return -1;
        }
        MTLFXSpatialScalerDescriptor *d = [[MTLFXSpatialScalerDescriptor alloc] init];
        d.colorTextureFormat = MTLPixelFormatRGBA8Unorm;
        d.outputTextureFormat = MTLPixelFormatRGBA8Unorm;
        d.inputWidth = in_w;
        d.inputHeight = in_h;
        d.outputWidth = out_w;
        d.outputHeight = out_h;
        d.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual;
        id<MTLFXSpatialScaler> scaler = [d newSpatialScalerWithDevice:p->device];
        [d release];
        if (scaler == nil) {
            set_err(err, err_size, "cannot create the %ux%u -> %ux%u MetalFX spatial scaler", in_w, in_h, out_w, out_h);
            return -1;
        }
        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                         width:out_w
                                                                                        height:out_h
                                                                                     mipmapped:NO];
        td.usage = (MTLTextureUsage)scaler.outputTextureUsage | MTLTextureUsageShaderRead;
        td.storageMode = MTLStorageModePrivate;
        p->mfx_tex = [p->device newTextureWithDescriptor:td];
        if (p->mfx_tex == nil) {
            [scaler release];
            set_err(err, err_size, "cannot create the %ux%u MetalFX output texture", out_w, out_h);
            return -1;
        }
        p->mfx_scaler = scaler;
        p->mfx_in_w = in_w;
        p->mfx_in_h = in_h;
        p->mfx_out_w = out_w;
        p->mfx_out_h = out_h;
        return 0;
    }
    set_err(err, err_size, "MetalFX needs macOS 13 / iOS 16 or later");
    return -1;
#endif
}

static int ensure_tex_generic(PcMetalPresenter *p, id<MTLTexture> *tex, u32 *tw, u32 *th, u32 w, u32 h,
                              MTLPixelFormat fmt, MTLTextureUsage usage, char *err, size_t err_size) {
    MTLTextureDescriptor *td;

    if (*tex != nil && *tw == w && *th == h) return 0;
    if (*tex != nil) {
        [*tex release];
        *tex = nil;
    }
    *tw = *th = 0;
    td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt width:w height:h mipmapped:NO];
    td.usage = usage;
    td.storageMode = MTLStorageModePrivate;
    *tex = [p->device newTextureWithDescriptor:td];
    if (*tex == nil) {
        set_err(err, err_size, "cannot create the %ux%u Metal temporal target", w, h);
        return -1;
    }
    *tw = w;
    *th = h;
    return 0;
}

static void drain_metal_queue(PcMetalPresenter *p) {
    id<MTLCommandBuffer> drain;

    if (p == NULL || p->queue == nil) return;
    drain = [p->queue commandBuffer];
    if (drain == nil) return;
    [drain commit];
    [drain waitUntilCompleted];
}

static void release_mfx_temporal_scaler(PcMetalPresenter *p) {
    if (p->mfx_temporal_scaler != nil) drain_metal_queue(p);
    if (p->mfx_temporal_scaler != nil) {
        [(id)p->mfx_temporal_scaler release];
        p->mfx_temporal_scaler = nil;
    }
    if (p->mfx_temporal_tex != nil) {
        [p->mfx_temporal_tex release];
        p->mfx_temporal_tex = nil;
    }
    p->mfx_out_w = p->mfx_in_w = p->mfx_in_h = p->mfx_out_h = 0;
    if (p->temporal_color_tex != nil) { [p->temporal_color_tex release]; p->temporal_color_tex = nil; }
    if (p->temporal_depth_tex != nil) { [p->temporal_depth_tex release]; p->temporal_depth_tex = nil; }
    if (p->temporal_motion_tex != nil) { [p->temporal_motion_tex release]; p->temporal_motion_tex = nil; }
    if (p->temporal_reactive_tex != nil) { [p->temporal_reactive_tex release]; p->temporal_reactive_tex = nil; }
    p->t_col_w = p->t_col_h = p->t_depth_w = p->t_depth_h = 0;
    p->t_motion_w = p->t_motion_h = p->t_reactive_w = p->t_reactive_h = 0;
}

static int ensure_mfx_temporal_scaler(PcMetalPresenter *p, u32 in_w, u32 in_h, u32 out_w, u32 out_h,
                                      char *err, size_t err_size) {
    if (p->mfx_temporal_scaler != nil && p->mfx_temporal_tex != nil && p->mfx_in_w == in_w &&
        p->mfx_in_h == in_h && p->mfx_out_w == out_w && p->mfx_out_h == out_h) {
        return 0;
    }
    release_mfx_temporal_scaler(p);
#if !PC_METALFX
    set_err(err, err_size, "MetalFX is not available in this build (the iOS Simulator SDK has no MetalFX framework)");
    return -1;
#else
    if (@available(iOS 16.0, macOS 13.0, *)) {
        if (![MTLFXTemporalScalerDescriptor supportsDevice:p->device]) {
            set_err(err, err_size, "graphics device does not support MetalFX temporal scaling");
            return -1;
        }
        {
            int attempt;
            id<MTLFXTemporalScaler> scaler = nil;
            int reactive_ok = 0;

            for (attempt = 0; attempt < 2 && scaler == nil; attempt++) {
                MTLFXTemporalScalerDescriptor *d = [[MTLFXTemporalScalerDescriptor alloc] init];
                BOOL try_reactive = attempt == 0;
                d.colorTextureFormat = MTLPixelFormatRGBA8Unorm;
                d.outputTextureFormat = MTLPixelFormatRGBA8Unorm;
                d.depthTextureFormat = MTLPixelFormatDepth32Float;
                d.motionTextureFormat = MTLPixelFormatRGBA16Float;
                d.inputWidth = in_w;
                d.inputHeight = in_h;
                d.outputWidth = out_w;
                d.outputHeight = out_h;
                d.autoExposureEnabled = NO;
                if (@available(iOS 17.4, macOS 14.4, *)) {
                    if (try_reactive) {
                        d.reactiveMaskTextureEnabled = YES;
                        d.reactiveMaskTextureFormat = MTLPixelFormatR8Unorm;
                    }
                } else {
                    try_reactive = NO;
                }
                scaler = [d newTemporalScalerWithDevice:p->device];
                [d release];
                if (scaler != nil) reactive_ok = try_reactive ? 1 : 0;
            }
            if (scaler == nil) {
                set_err(err, err_size, "cannot create the %ux%u -> %ux%u MetalFX temporal scaler", in_w, in_h, out_w,
                        out_h);
                return -1;
            }
            p->temporal_reactive_mask = reactive_ok;
            {
                MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                             width:out_w
                                                                                            height:out_h
                                                                                         mipmapped:NO];
                td.usage = (MTLTextureUsage)scaler.outputTextureUsage | MTLTextureUsageShaderRead;
                td.storageMode = MTLStorageModePrivate;
                p->mfx_temporal_tex = [p->device newTextureWithDescriptor:td];
                if (p->mfx_temporal_tex == nil) {
                    [scaler release];
                    set_err(err, err_size, "cannot create the %ux%u MetalFX temporal output texture", out_w, out_h);
                    return -1;
                }
            }
            p->mfx_temporal_scaler = scaler;
            p->mfx_in_w = in_w;
            p->mfx_in_h = in_h;
            p->mfx_out_w = out_w;
            p->mfx_out_h = out_h;
            p->temporal_pending_reset = 1;
            return 0;
        }
    }
    set_err(err, err_size, "MetalFX needs macOS 13 / iOS 16 or later");
    return -1;
#endif
}

static int encode_temporal_inputs(PcMetalPresenter *p, id<MTLCommandBuffer> cmd, const PcDisplayArea *area,
                                  void *depth_texture, void *aux_texture, id<MTLTexture> color_src, u32 src_w, u32 src_h,
                                  u32 in_w, u32 in_h, int reset, int reactive_mask, char *err, size_t err_size) {
    PcTemporalUniforms u;
    PcTemporalState state;
    MTLRenderPassDescriptor *pass;
    id<MTLRenderCommandEncoder> enc;
    MTLTextureUsage rt_read = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;

    if (ensure_tex_generic(p, &p->temporal_color_tex, &p->t_col_w, &p->t_col_h, in_w, in_h, MTLPixelFormatRGBA8Unorm,
                           rt_read, err, err_size) != 0) return -1;
    if (ensure_tex_generic(p, &p->temporal_depth_tex, &p->t_depth_w, &p->t_depth_h, in_w, in_h,
                           MTLPixelFormatDepth32Float, rt_read, err, err_size) != 0) return -1;
    if (ensure_tex_generic(p, &p->temporal_motion_tex, &p->t_motion_w, &p->t_motion_h, in_w, in_h,
                           MTLPixelFormatRGBA16Float, rt_read, err, err_size) != 0) return -1;
    if (ensure_tex_generic(p, &p->temporal_reactive_tex, &p->t_reactive_w, &p->t_reactive_h, in_w, in_h,
                           MTLPixelFormatR8Unorm, rt_read, err, err_size) != 0) return -1;

    memset(&state, 0, sizeof(state));
    if (p->temporal_have_frame) {
        state.current = p->temporal_frame.current;
        state.previous = p->temporal_frame.previous;
        state.jitter_x = p->temporal_frame.jitter_x;
        state.jitter_y = p->temporal_frame.jitter_y;
    }
    pc_temporal_fill_uniforms(&u, p->temporal_have_frame ? &state : NULL, reset, area->x, area->y, area->w, area->h,
                              in_w, in_h, reactive_mask);
    pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = p->temporal_color_tex;
    pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    pass.colorAttachments[1].texture = p->temporal_motion_tex;
    pass.colorAttachments[1].loadAction = MTLLoadActionDontCare;
    pass.colorAttachments[1].storeAction = MTLStoreActionStore;
    pass.colorAttachments[2].texture = p->temporal_reactive_tex;
    pass.colorAttachments[2].loadAction = MTLLoadActionDontCare;
    pass.colorAttachments[2].storeAction = MTLStoreActionStore;
    pass.depthAttachment.texture = p->temporal_depth_tex;
    pass.depthAttachment.loadAction = MTLLoadActionClear;
    pass.depthAttachment.clearDepth = 1.0;
    pass.depthAttachment.storeAction = MTLStoreActionStore;
    enc = [cmd renderCommandEncoderWithDescriptor:pass];
    if (enc == nil) {
        set_err(err, err_size, "cannot encode the Metal temporal input pass");
        return -1;
    }
    [enc setRenderPipelineState:p->temporal_input_pipeline];
    [enc setFragmentBytes:&u length:sizeof(u) atIndex:0];
    [enc setFragmentTexture:color_src atIndex:0];
    [enc setFragmentTexture:(id<MTLTexture>)depth_texture atIndex:1];
    [enc setFragmentTexture:(id<MTLTexture>)aux_texture atIndex:2];
    [enc setFragmentSamplerState:((p->config.filter == PC_PRESENTER_FILTER_LINEAR || src_w != in_w || src_h != in_h) ?
                                  p->clamp_linear_sampler : p->clamp_sampler) atIndex:0];
    [enc setFragmentSamplerState:p->clamp_sampler atIndex:1];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    return 0;
}

static int encode_mfx_temporal(PcMetalPresenter *p, id<MTLCommandBuffer> cmd, const PcDisplayArea *area,
                               void *depth_texture, void *aux_texture, id<MTLTexture> color_src, u32 src_w, u32 src_h,
                               PcPresenterRect r, id<MTLTexture> *out_tex, char *err, size_t err_size) {
    u32 in_w = 0, in_h = 0;
    int reset;

    if (r.w <= 0 || r.h <= 0) {
        set_err(err, err_size, "an empty MetalFX temporal picture");
        return -1;
    }
    pc_upscaler_quality_internal_size((u32)r.w, (u32)r.h, p->config.upscaler_quality, &in_w, &in_h);
    if (in_w == 0 || in_h == 0) {
        set_err(err, err_size, "an empty MetalFX temporal input size");
        return -1;
    }
    if (ensure_mfx_temporal_scaler(p, in_w, in_h, (u32)r.w, (u32)r.h, err, err_size) != 0) return -1;
    reset = p->temporal_pending_reset || !p->temporal_have_frame ||
            (p->temporal_have_frame && p->temporal_frame.reset);
    if (encode_temporal_inputs(p, cmd, area, depth_texture, aux_texture, color_src, src_w, src_h, in_w, in_h, reset,
                               p->temporal_reactive_mask, err, err_size) != 0) {
        return -1;
    }
#if !PC_METALFX
    (void)reset;
    (void)out_tex;
    set_err(err, err_size, "MetalFX is not available in this build (the iOS Simulator SDK has no MetalFX framework)");
    return -1;
#else
    if (@available(iOS 16.0, macOS 13.0, *)) {
        id<MTLFXTemporalScaler> scaler = (id<MTLFXTemporalScaler>)p->mfx_temporal_scaler;
        scaler.colorTexture = p->temporal_color_tex;
        scaler.depthTexture = p->temporal_depth_tex;
        scaler.motionTexture = p->temporal_motion_tex;
        if (@available(iOS 17.4, macOS 14.4, *)) {
            if (p->temporal_reactive_mask) scaler.reactiveMaskTexture = p->temporal_reactive_tex;
        }
        scaler.inputContentWidth = in_w;
        scaler.inputContentHeight = in_h;
        scaler.outputTexture = p->mfx_temporal_tex;
        scaler.jitterOffsetX = (float)(p->temporal_have_frame ? p->temporal_frame.jitter_x : 0.0);
        scaler.jitterOffsetY = (float)(p->temporal_have_frame ? p->temporal_frame.jitter_y : 0.0);
        scaler.motionVectorScaleX = 1.0f;
        scaler.motionVectorScaleY = 1.0f;
        scaler.preExposure = 1.0f;
        scaler.depthReversed = NO;
        scaler.reset = reset ? YES : NO;
        [scaler encodeToCommandBuffer:cmd];
        *out_tex = p->mfx_temporal_tex;
        p->temporal_pending_reset = 0;
        p->temporal_frame.reset = 0;
        return 0;
    }
    set_err(err, err_size, "MetalFX needs macOS 13 / iOS 16 or later");
    return -1;
#endif
}

/* FSR 1 EASU + RCAS from an RGBA8 Metal texture (the software picture or the R1 GPU display source) into the
 * drawable's fit rectangle (r). On success *out_tex is the rcas target; the caller draws it 1:1 into r. */
static int encode_fsr1(PcMetalPresenter *p, id<MTLCommandBuffer> cmd, id<MTLTexture> input, u32 in_w, u32 in_h,
                       PcPresenterRect r, id<MTLTexture> *out_tex, char *err, size_t err_size) {
    PcMetalUpscalerParams up;

    if (in_w == 0 || in_h == 0 || r.w <= 0 || r.h <= 0) {
        set_err(err, err_size, "an empty FSR 1 picture");
        return -1;
    }
    if (ensure_target_texture(p, &p->easu_tex, &p->easu_w, &p->easu_h, (u32)r.w, (u32)r.h, err, err_size) != 0) {
        return -1;
    }
    if (ensure_target_texture(p, &p->rcas_tex, &p->rcas_w, &p->rcas_h, (u32)r.w, (u32)r.h, err, err_size) != 0) {
        return -1;
    }
    up.input_w = (float)in_w;
    up.input_h = (float)in_h;
    up.output_w = (float)r.w;
    up.output_h = (float)r.h;
    up.sharpness = 1.0f;
    up.pad = 0.0f;
    {
        MTLRenderPassDescriptor *epass = [MTLRenderPassDescriptor renderPassDescriptor];
        epass.colorAttachments[0].texture = p->easu_tex;
        epass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
        epass.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> enc = [cmd renderCommandEncoderWithDescriptor:epass];
        if (enc == nil) {
            set_err(err, err_size, "cannot encode the FSR 1 EASU pass");
            return -1;
        }
        [enc setRenderPipelineState:p->fsr_easu_pipeline];
        [enc setFragmentBytes:&up length:sizeof(up) atIndex:0];
        [enc setFragmentTexture:input atIndex:0];
        [enc setFragmentSamplerState:p->clamp_sampler atIndex:0];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
    }
    up.input_w = (float)r.w;
    up.input_h = (float)r.h;
    {
        MTLRenderPassDescriptor *rpass = [MTLRenderPassDescriptor renderPassDescriptor];
        rpass.colorAttachments[0].texture = p->rcas_tex;
        rpass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
        rpass.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> enc = [cmd renderCommandEncoderWithDescriptor:rpass];
        if (enc == nil) {
            set_err(err, err_size, "cannot encode the FSR 1 RCAS pass");
            return -1;
        }
        [enc setRenderPipelineState:p->fsr_rcas_pipeline];
        [enc setFragmentBytes:&up length:sizeof(up) atIndex:0];
        [enc setFragmentTexture:p->easu_tex atIndex:0];
        [enc setFragmentSamplerState:p->clamp_sampler atIndex:0];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
    }
    *out_tex = p->rcas_tex;
    return 0;
}

static int encode_mfx(PcMetalPresenter *p, id<MTLCommandBuffer> cmd, id<MTLTexture> input, u32 in_w, u32 in_h,
                      PcPresenterRect r, id<MTLTexture> *out_tex, char *err, size_t err_size) {
    if (in_w == 0 || in_h == 0 || r.w <= 0 || r.h <= 0) {
        set_err(err, err_size, "an empty MetalFX picture");
        return -1;
    }
    if (ensure_mfx_scaler(p, in_w, in_h, (u32)r.w, (u32)r.h, err, err_size) != 0) return -1;
#if !PC_METALFX
    (void)cmd;
    (void)input;
    (void)out_tex;
    set_err(err, err_size, "MetalFX is not available in this build (the iOS Simulator SDK has no MetalFX framework)");
    return -1;
#else
    if (@available(iOS 16.0, macOS 13.0, *)) {
        id<MTLFXSpatialScaler> scaler = (id<MTLFXSpatialScaler>)p->mfx_scaler;
        scaler.colorTexture = input;
        scaler.inputContentWidth = in_w;
        scaler.inputContentHeight = in_h;
        scaler.outputTexture = p->mfx_tex;
        [scaler encodeToCommandBuffer:cmd];
        *out_tex = p->mfx_tex;
        return 0;
    }
    set_err(err, err_size, "MetalFX needs macOS 13 / iOS 16 or later");
    return -1;
#endif
}

/* R1 GPU display resolved to an N x N (the scaled VRAM factor) texture of the display area: what an upscaler consumes. */
static int encode_gpu_source(PcMetalPresenter *p, id<MTLCommandBuffer> cmd, void *color_texture, void *raw_texture,
                             const PcDisplayArea *area, u32 scale, u32 *out_w, u32 *out_h, char *err, size_t err_size) {
    u32 w = area->w * scale, h = area->h * scale;

    if (ensure_target_texture(p, &p->gpu_src_tex, &p->gpu_src_w, &p->gpu_src_h, w, h, err, err_size) != 0) return -1;
    {
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
        PcMetalRect full = {-1.0f, -1.0f, 1.0f, 1.0f};
        PcMetalGpuDisplayParams info;
        id<MTLRenderCommandEncoder> enc;

        pass.colorAttachments[0].texture = p->gpu_src_tex;
        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        pass.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 1.0);
        enc = [cmd renderCommandEncoderWithDescriptor:pass];
        if (enc == nil) {
            set_err(err, err_size, "cannot encode the Metal GPU display source pass");
            return -1;
        }
        memset(&info, 0, sizeof(info));
        info.uv0_x = (float)area->x / 1024.0f;
        info.uv0_y = (float)area->y / 512.0f;
        info.uv1_x = (float)area->w / 1024.0f;
        info.uv1_y = (float)area->h / 512.0f;
        info.start_x = area->x;
        info.start_y = area->y;
        info.area_w = area->w;
        info.area_h = area->h;
        info.blank = area->blank ? 1u : 0u;
        info.depth24 = area->depth24 ? 1u : 0u;
        [enc setRenderPipelineState:p->gpu_pipeline];
        [enc setFragmentBytes:&full length:sizeof(full) atIndex:1];
        [enc setFragmentBytes:&info length:sizeof(info) atIndex:2];
        [enc setFragmentTexture:(id<MTLTexture>)color_texture atIndex:0];
        [enc setFragmentTexture:(id<MTLTexture>)raw_texture atIndex:1];
        [enc setFragmentSamplerState:p->sampler atIndex:0];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
    }
    *out_w = w;
    *out_h = h;
    return 0;
}

int pc_metal_presenter_render(PcMetalPresenter *p, const u8 *rgb, u32 w, u32 h, char *err, size_t err_size) {
    if (p == NULL) {
        set_err(err, err_size, "no Metal presenter");
        return -1;
    }
    if (p->suspended) {
        return 0;   /* lifecycle inactive: nothing is drawn or presented until resumed */
    }
    if (rgb == NULL || w == 0 || h == 0) {
        set_err(err, err_size, "an empty picture");
        return -1;
    }
    @autoreleasepool {
        if (w > SIZE_MAX / 4u / h) {
            set_err(err, err_size, "the picture is too large");
            return -1;
        }
        size_t bytes = (size_t)w * h * 4u;
        if (p->rgba_size < bytes) {
            u8 *copy = (u8 *)realloc(p->rgba, bytes);
            if (copy == NULL) {
                set_err(err, err_size, "out of memory");
                return -1;
            }
            p->rgba = copy;
            p->rgba_size = bytes;
        }
        if (pc_presenter_pack_rgba(rgb, w, h, p->rgba, p->rgba_size) == 0) {
            set_err(err, err_size, "cannot pack the picture for Metal");
            return -1;
        }
        if (ensure_texture(p, w, h, err, err_size) != 0) return -1;
        [p->texture replaceRegion:MTLRegionMake2D(0, 0, w, h)
                      mipmapLevel:0
                        withBytes:p->rgba
                      bytesPerRow:(NSUInteger)w * 4u];
        sync_drawable_size(p);
        if (p->pending != nil) {
            if (p->pending_drawable != nil) {
                [p->pending_drawable release];
                p->pending_drawable = nil;
            }
            [p->pending release];
            p->pending = nil;
        }
        id<CAMetalDrawable> drawable = [p->layer nextDrawable];
        if (drawable == nil) {
            static int nil_logged;
            if (!nil_logged) {
                nil_logged = 1;
                PC_LOG_WARN("metal", "nextDrawable nil layer=%.0fx%.0f bounds=%.0fx%.0f", p->layer.drawableSize.width,
                            p->layer.drawableSize.height, p->layer.bounds.size.width, p->layer.bounds.size.height);
            }
            return 0;  /* occluded/minimised: no frame to present */
        }
        id<MTLCommandBuffer> cmd = [p->queue commandBuffer];
        if (cmd == nil) {
            set_err(err, err_size, "cannot create a Metal command buffer");
            return -1;
        }
        u32 draw_w = (u32)drawable.texture.width, draw_h = (u32)drawable.texture.height;
        PcPresenterRect r = pc_presenter_fit_rect(p->tex_w, p->tex_h, draw_w, draw_h, p->config.fit);
        float dw = (float)draw_w, dh = (float)draw_h;
        PcMetalRect u;
        id<MTLTexture> present_tex = p->texture;

        u.x0 = -1.0f + 2.0f * (float)r.x / dw;
        u.x1 = -1.0f + 2.0f * (float)(r.x + r.w) / dw;
        u.y1 = 1.0f - 2.0f * (float)r.y / dh;
        u.y0 = 1.0f - 2.0f * (float)(r.y + r.h) / dh;

        if (p->config.upscaler == PC_UPSCALER_FSR1 && r.w > 0 && r.h > 0) {
            if (encode_fsr1(p, cmd, p->texture, p->tex_w, p->tex_h, r, &present_tex, err, err_size) != 0) return -1;
        } else if ((p->config.upscaler == PC_UPSCALER_METALFX_SPATIAL ||
                    p->config.upscaler == PC_UPSCALER_METALFX_TEMPORAL) && r.w > 0 && r.h > 0) {
            /* MetalFX Temporal needs the R1 GPU renderer; on the software picture path fall back to spatial. */
            if (encode_mfx(p, cmd, p->texture, p->tex_w, p->tex_h, r, &present_tex, err, err_size) != 0) return -1;
        }
        {
            MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
            pass.colorAttachments[0].texture = drawable.texture;
            pass.colorAttachments[0].loadAction = MTLLoadActionClear;
            pass.colorAttachments[0].storeAction = MTLStoreActionStore;
            pass.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 1.0);
            id<MTLRenderCommandEncoder> encoder = [cmd renderCommandEncoderWithDescriptor:pass];
            if (encoder == nil) {
                set_err(err, err_size, "cannot encode the Metal presenter pass");
                return -1;
            }
            [encoder setRenderPipelineState:p->pipeline];
            [encoder setFragmentBytes:&u length:sizeof(u) atIndex:1];
            [encoder setFragmentTexture:present_tex atIndex:0];
            [encoder setFragmentSamplerState:p->sampler atIndex:0];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [encoder endEncoding];
        }
        p->pending = cmd;
        p->pending_drawable = drawable;
        [cmd retain];
        [drawable retain];
        return 0;
    }
}

static int mfx_spatial_supported(PcMetalPresenter *p) {
#if !PC_METALFX
    (void)p;
    return 0;
#else
    if (@available(iOS 16.0, macOS 13.0, *)) {
        return [MTLFXSpatialScalerDescriptor supportsDevice:p->device] ? 1 : 0;
    }
    return 0;
#endif
}

int pc_metal_presenter_render_gpu_ex(PcMetalPresenter *p, void *color_texture, void *raw_texture, void *depth_texture,
                                     void *aux_texture, const PcDisplayArea *area, uint64_t frame_serial,
                                     char *err, size_t err_size) {
    if (p == NULL) {
        set_err(err, err_size, "no Metal presenter");
        return -1;
    }
    if (p->suspended) {
        return 0;   /* lifecycle inactive: no drawable acquisition while backgrounded */
    }
    if (color_texture == NULL || raw_texture == NULL || area == NULL || area->w == 0 || area->h == 0) {
        set_err(err, err_size, "an empty GPU display area");
        return -1;
    }
    @autoreleasepool {
        PcUpscaler upscaler = p->config.upscaler;
        PcPresenterRect r;
        id<MTLTexture> present_tex = nil;
        u32 draw_w, draw_h;
        int temporal_ready = upscaler == PC_UPSCALER_METALFX_TEMPORAL;

        sync_drawable_size(p);
        if (temporal_ready && (depth_texture == NULL || aux_texture == NULL || p->temporal_input_pipeline == nil)) {
            if (!p->temporal_fallback_logged) {
                fprintf(stderr, "pc_game: upscaler=metalfx-temporal needs the R1 GPU renderer with R2 depth/motion; "
                                "falling back to %s\n",
                        mfx_spatial_supported(p) ? "MetalFX Spatial" : "plain presentation");
                p->temporal_fallback_logged = 1;
            }
            upscaler = mfx_spatial_supported(p) ? PC_UPSCALER_METALFX_SPATIAL : PC_UPSCALER_OFF;
            temporal_ready = 0;
        }
        if (p->pending != nil) {
            if (p->pending_drawable != nil) {
                [p->pending_drawable release];
                p->pending_drawable = nil;
            }
            [p->pending release];
            p->pending = nil;
        }
        id<CAMetalDrawable> drawable = [p->layer nextDrawable];
        if (drawable == nil) {
            static int nil_gpu_logged;
            if (!nil_gpu_logged) {
                nil_gpu_logged = 1;
                PC_LOG_WARN("metal", "GPU nextDrawable nil layer=%.0fx%.0f bounds=%.0fx%.0f",
                            p->layer.drawableSize.width, p->layer.drawableSize.height, p->layer.bounds.size.width,
                            p->layer.bounds.size.height);
            }
            return 0;
        }
        id<MTLCommandBuffer> cmd = [p->queue commandBuffer];
        if (cmd == nil) {
            set_err(err, err_size, "cannot create a Metal command buffer");
            return -1;
        }
        draw_w = (u32)drawable.texture.width;
        draw_h = (u32)drawable.texture.height;
        r = pc_presenter_fit_rect(area->w, area->h, draw_w, draw_h, p->config.fit);
        float dw = (float)draw_w, dh = (float)draw_h;
        PcMetalRect u;
        PcMetalGpuDisplayParams info;
        u.x0 = -1.0f + 2.0f * (float)r.x / dw;
        u.x1 = -1.0f + 2.0f * (float)(r.x + r.w) / dw;
        u.y1 = 1.0f - 2.0f * (float)r.y / dh;
        u.y0 = 1.0f - 2.0f * (float)(r.y + r.h) / dh;
        info.uv0_x = (float)area->x / 1024.0f;
        info.uv0_y = (float)area->y / 512.0f;
        info.uv1_x = (float)area->w / 1024.0f;
        info.uv1_y = (float)area->h / 512.0f;
        info.start_x = area->x;
        info.start_y = area->y;
        info.area_w = area->w;
        info.area_h = area->h;
        info.blank = area->blank ? 1u : 0u;
        info.depth24 = area->depth24 ? 1u : 0u;

        if (temporal_ready && r.w > 0 && r.h > 0) {
            int force_reset = p->temporal_pending_reset || !p->temporal_have_frame ||
                              (p->temporal_have_frame && p->temporal_frame.reset);
            int reused = 0;

            if (frame_serial != 0 && frame_serial == p->temporal_last_serial && p->mfx_temporal_tex != nil &&
                p->temporal_last_draw_w == draw_w && p->temporal_last_draw_h == draw_h &&
                p->temporal_last_out_w == (u32)r.w && p->temporal_last_out_h == (u32)r.h && !force_reset) {
                present_tex = p->mfx_temporal_tex;
                reused = 1;
            } else {
                u32 scale = (u32)((id<MTLTexture>)color_texture).width / 1024u;
                u32 src_w = 0, src_h = 0;
                char terr[256] = "";
                id<MTLTexture> tout = nil;

                if (scale < 1) scale = 1;
                if (encode_gpu_source(p, cmd, color_texture, raw_texture, area, scale, &src_w, &src_h, err,
                                      err_size) != 0) {
                    return -1;
                }
                if (encode_mfx_temporal(p, cmd, area, depth_texture, aux_texture, p->gpu_src_tex, src_w, src_h, r,
                                        &tout, terr, sizeof(terr)) == 0) {
                    present_tex = tout;
                    p->temporal_last_serial = frame_serial;
                    p->temporal_last_draw_w = draw_w;
                    p->temporal_last_draw_h = draw_h;
                    p->temporal_last_out_w = (u32)r.w;
                    p->temporal_last_out_h = (u32)r.h;
                } else {
                    fprintf(stderr, "pc_game: MetalFX Temporal unavailable: %s; falling back\n",
                            terr[0] ? terr : "encode failed");
                    p->temporal_fallback_logged = 1;
                    upscaler = mfx_spatial_supported(p) ? PC_UPSCALER_METALFX_SPATIAL : PC_UPSCALER_OFF;
                    temporal_ready = 0;
                }
            }
            (void)reused;
        }
        if (present_tex == nil && (upscaler == PC_UPSCALER_FSR1 || upscaler == PC_UPSCALER_METALFX_SPATIAL) &&
            r.w > 0 && r.h > 0) {
            u32 scale = (u32)((id<MTLTexture>)color_texture).width / 1024u;
            u32 src_w = 0, src_h = 0;

            if (scale < 1) scale = 1;
            if (encode_gpu_source(p, cmd, color_texture, raw_texture, area, scale, &src_w, &src_h, err, err_size) != 0) {
                return -1;
            }
            if (upscaler == PC_UPSCALER_FSR1) {
                if (encode_fsr1(p, cmd, p->gpu_src_tex, src_w, src_h, r, &present_tex, err, err_size) != 0) return -1;
            } else {
                if (encode_mfx(p, cmd, p->gpu_src_tex, src_w, src_h, r, &present_tex, err, err_size) != 0) return -1;
            }
            p->temporal_last_serial = 0;
        }
        if (present_tex != nil) {
            MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
            id<MTLRenderCommandEncoder> encoder;

            pass.colorAttachments[0].texture = drawable.texture;
            pass.colorAttachments[0].loadAction = MTLLoadActionClear;
            pass.colorAttachments[0].storeAction = MTLStoreActionStore;
            pass.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 1.0);
            encoder = [cmd renderCommandEncoderWithDescriptor:pass];
            if (encoder == nil) {
                set_err(err, err_size, "cannot encode the Metal GPU upscaled present pass");
                return -1;
            }
            [encoder setRenderPipelineState:p->pipeline];
            [encoder setFragmentBytes:&u length:sizeof(u) atIndex:1];
            [encoder setFragmentTexture:present_tex atIndex:0];
            [encoder setFragmentSamplerState:p->sampler atIndex:0];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [encoder endEncoding];
        } else {
            MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
            pass.colorAttachments[0].texture = drawable.texture;
            pass.colorAttachments[0].loadAction = MTLLoadActionClear;
            pass.colorAttachments[0].storeAction = MTLStoreActionStore;
            pass.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 1.0);
            id<MTLRenderCommandEncoder> encoder = [cmd renderCommandEncoderWithDescriptor:pass];
            if (encoder == nil) {
                set_err(err, err_size, "cannot encode the Metal GPU display pass");
                return -1;
            }
            [encoder setRenderPipelineState:p->gpu_pipeline];
            [encoder setFragmentBytes:&u length:sizeof(u) atIndex:1];
            [encoder setFragmentBytes:&info length:sizeof(info) atIndex:2];
            [encoder setFragmentTexture:(id<MTLTexture>)color_texture atIndex:0];
            [encoder setFragmentTexture:(id<MTLTexture>)raw_texture atIndex:1];
            [encoder setFragmentSamplerState:p->sampler atIndex:0];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [encoder endEncoding];
        }
        p->pending = cmd;
        p->pending_drawable = drawable;
        [cmd retain];
        [drawable retain];
        return 0;
    }
}

int pc_metal_presenter_render_gpu(PcMetalPresenter *p, void *color_texture, void *raw_texture, const PcDisplayArea *area,
                                  char *err, size_t err_size) {
    return pc_metal_presenter_render_gpu_ex(p, color_texture, raw_texture, NULL, NULL, area, 0, err, err_size);
}

void pc_metal_presenter_set_temporal_frame(PcMetalPresenter *p, const PcTemporalFrame *frame) {
    if (p == NULL) return;
    if (frame == NULL) {
        p->temporal_have_frame = 0;
        return;
    }
    p->temporal_frame = *frame;
    p->temporal_have_frame = 1;
}

int pc_metal_presenter_set_upscaler(PcMetalPresenter *p, PcUpscaler upscaler, char *err, size_t err_size) {
    if (p == NULL) {
        set_err(err, err_size, "no Metal presenter");
        return -1;
    }
    if (upscaler != PC_UPSCALER_OFF && upscaler != PC_UPSCALER_FSR1 && upscaler != PC_UPSCALER_METALFX_SPATIAL &&
        upscaler != PC_UPSCALER_METALFX_TEMPORAL) {
        set_err(err, err_size, "unknown Metal upscaler option %d", (int)upscaler);
        return -1;
    }
    if (upscaler != PC_UPSCALER_OFF) {
        PcUpscalerCaps caps;
        PcUpscalerMenuEntry *entry;
        pc_metal_query_upscaler_caps(&caps, upscaler, p->config.upscaler_quality);
        entry = pc_upscaler_caps_entry(&caps, upscaler);
        if (entry == NULL || !entry->selectable || !entry->available) {
            set_err(err, err_size, "upscaler %s unavailable: %s", pc_upscaler_name(upscaler),
                    entry != NULL && entry->reason[0] ? entry->reason : "not supported");
            return -1;
        }
    }
    if (upscaler == PC_UPSCALER_METALFX_TEMPORAL && p->temporal_input_pipeline == nil) {
        id<MTLLibrary> library = make_upscaler_library(p, err, err_size);
        if (library == nil) return -1;
        p->temporal_input_pipeline = make_temporal_pipeline(p, library, err, err_size);
        [library release];
        if (p->temporal_input_pipeline == nil) return -1;
        if (p->clamp_sampler == nil || p->clamp_linear_sampler == nil) {
            MTLSamplerDescriptor *sd = [[MTLSamplerDescriptor alloc] init];
            sd.minFilter = MTLSamplerMinMagFilterNearest;
            sd.magFilter = MTLSamplerMinMagFilterNearest;
            sd.mipFilter = MTLSamplerMipFilterNotMipmapped;
            sd.sAddressMode = MTLSamplerAddressModeClampToEdge;
            sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
            if (p->clamp_sampler == nil) p->clamp_sampler = [p->device newSamplerStateWithDescriptor:sd];
            sd.minFilter = MTLSamplerMinMagFilterLinear;
            sd.magFilter = MTLSamplerMinMagFilterLinear;
            if (p->clamp_linear_sampler == nil) p->clamp_linear_sampler = [p->device newSamplerStateWithDescriptor:sd];
            [sd release];
            if (p->clamp_sampler == nil || p->clamp_linear_sampler == nil) {
                set_err(err, err_size, "cannot create the Metal clamp sampler state");
                return -1;
            }
        }
    }
    if (p->config.upscaler != upscaler) p->temporal_pending_reset = 1;
    p->config.upscaler = upscaler;
    p->temporal_last_serial = 0;
    p->temporal_fallback_logged = 0;
    return 0;
}

int pc_metal_presenter_temporal_layout(const PcMetalPresenter *p, const PcDisplayArea *area, u32 *in_w, u32 *in_h,
                                       u32 *out_w, u32 *out_h) {
    PcPresenterRect r;
    u32 dw, dh, iw = 0, ih = 0;

    if (in_w != NULL) *in_w = 0;
    if (in_h != NULL) *in_h = 0;
    if (out_w != NULL) *out_w = 0;
    if (out_h != NULL) *out_h = 0;
    if (p == NULL || area == NULL || area->w == 0 || area->h == 0) return -1;
    dw = p->drawable_w ? p->drawable_w : 640u;
    dh = p->drawable_h ? p->drawable_h : 480u;
    r = pc_presenter_fit_rect(area->w, area->h, dw, dh, p->config.fit);
    if (r.w <= 0 || r.h <= 0) return -1;
    pc_upscaler_quality_internal_size((u32)r.w, (u32)r.h, p->config.upscaler_quality, &iw, &ih);
    if (in_w != NULL) *in_w = iw;
    if (in_h != NULL) *in_h = ih;
    if (out_w != NULL) *out_w = (u32)r.w;
    if (out_h != NULL) *out_h = (u32)r.h;
    return 0;
}

void pc_metal_presenter_temporal_jitter_ps1(const PcMetalPresenter *p, const PcDisplayArea *area, double jx,
                                            double jy, double *ps1_x, double *ps1_y) {
    u32 in_w = 0, in_h = 0;

    if (ps1_x != NULL) *ps1_x = 0.0;
    if (ps1_y != NULL) *ps1_y = 0.0;
    if (p == NULL || area == NULL || area->w == 0 || area->h == 0) return;
    if (pc_metal_presenter_temporal_layout(p, area, &in_w, &in_h, NULL, NULL) != 0 || in_w == 0 || in_h == 0) return;
    if (ps1_x != NULL) *ps1_x = jx * (double)area->w / (double)in_w;
    if (ps1_y != NULL) *ps1_y = jy * (double)area->h / (double)in_h;
}

int pc_metal_presenter_temporal_reactive_mask(const PcMetalPresenter *p) {
    return p != NULL ? p->temporal_reactive_mask : 0;
}

void pc_metal_presenter_set_suspended(PcMetalPresenter *p, int suspended) {
    if (p == NULL) return;
    @autoreleasepool {
        if (suspended) {
            p->suspended = 1;
            /* Drop any encoded-but-unpresented frame and its drawable: a backgrounded app must not hold or
             * later present a stale CAMetalDrawable. */
            if (p->pending_drawable != nil) {
                [p->pending_drawable release];
                p->pending_drawable = nil;
            }
            if (p->pending != nil) {
                [p->pending release];
                p->pending = nil;
            }
            p->temporal_pending_reset = 1;
            p->temporal_last_serial = 0;
        } else {
            p->suspended = 0;
            if (p->pending_drawable != nil) {
                [p->pending_drawable release];
                p->pending_drawable = nil;
            }
            if (p->pending != nil) {
                [p->pending release];
                p->pending = nil;
            }
            /* Re-read the drawable size after the foreground transition; nextDrawable is acquired fresh on the
             * next render (it returns nil harmlessly while there is no drawable). */
            sync_drawable_size(p);
            p->temporal_pending_reset = 1;
            p->temporal_last_serial = 0;
        }
    }
}

void pc_metal_presenter_low_memory(PcMetalPresenter *p) {
    if (p == NULL) return;
    /* The upload scratch buffer is reallocated on the next software-path render; the textures are live state. */
    free(p->rgba);
    p->rgba = NULL;
    p->rgba_size = 0;
}

int pc_metal_presenter_present(PcMetalPresenter *p, char *err, size_t err_size) {
    int failed = 0;

    if (p == NULL) {
        set_err(err, err_size, "no Metal presenter");
        return -1;
    }
    if (p->suspended) {
        return 0;
    }
    if (p->pending == nil) return 0;
    @autoreleasepool {
        id<MTLCommandBuffer> cmd = p->pending;
        id<CAMetalDrawable> drawable = p->pending_drawable;
        p->pending = nil;
        p->pending_drawable = nil;
        {
            static int first_present_logged;
            if (!first_present_logged) {
                first_present_logged = 1;
                PC_LOG_INFO("metal", "first present committed: drawable=%ux%u layer=%.0fx%.0f", p->drawable_w,
                            p->drawable_h, p->layer.drawableSize.width, p->layer.drawableSize.height);
            }
        }
        [cmd presentDrawable:drawable];
        [cmd commit];
        [cmd waitUntilScheduled];
        if ([cmd status] == MTLCommandBufferStatusError) {
            char why[256];
            set_err(err, err_size, "presenting the picture: %s", ns_error([cmd error], why, sizeof(why)));
            failed = 1;
        }
        [drawable release];
        [cmd release];
    }
    return failed ? -1 : 0;
}

const char *pc_metal_presenter_device(const PcMetalPresenter *p) {
    if (p == NULL || p->device == nil) return "";
    const char *name = [[p->device name] UTF8String];
    return name != NULL ? name : "";
}

void *pc_metal_presenter_device_handle(PcMetalPresenter *p) {
    return p != NULL ? (void *)p->device : NULL;
}

void *pc_metal_presenter_queue_handle(PcMetalPresenter *p) {
    return p != NULL ? (void *)p->queue : NULL;
}

void pc_metal_presenter_close(PcMetalPresenter *p) {
    if (p == NULL) return;
    @autoreleasepool {
        if (p->pending != nil) {
            if (p->pending_drawable != nil) [p->pending_drawable release];
            [p->pending release];
            p->pending = nil;
            p->pending_drawable = nil;
        }
        if (p->mfx_scaler != nil) [(id)p->mfx_scaler release];
        if (p->mfx_tex != nil) [p->mfx_tex release];
        /* MetalFX Temporal's MPSGraph-backed V4 scaler aborts in its destructor when deallocated from an atexit
         * handler (Apple ANEHelper mutex); leave the process-lifetime scaler to process teardown. Resizes and
         * option changes still release it normally in release_mfx_temporal_scaler. */
        if (p->mfx_temporal_scaler != nil) p->mfx_temporal_scaler = nil;
        if (p->mfx_temporal_tex != nil) [p->mfx_temporal_tex release];
        if (p->temporal_color_tex != nil) [p->temporal_color_tex release];
        if (p->temporal_depth_tex != nil) [p->temporal_depth_tex release];
        if (p->temporal_motion_tex != nil) [p->temporal_motion_tex release];
        if (p->temporal_reactive_tex != nil) [p->temporal_reactive_tex release];
        if (p->temporal_input_pipeline != nil) [p->temporal_input_pipeline release];
        if (p->clamp_linear_sampler != nil) [p->clamp_linear_sampler release];
        if (p->easu_tex != nil) [p->easu_tex release];
        if (p->rcas_tex != nil) [p->rcas_tex release];
        if (p->gpu_src_tex != nil) [p->gpu_src_tex release];
        if (p->clamp_sampler != nil) [p->clamp_sampler release];
        if (p->fsr_easu_pipeline != nil) [p->fsr_easu_pipeline release];
        if (p->fsr_rcas_pipeline != nil) [p->fsr_rcas_pipeline release];
        if (p->texture != nil) [p->texture release];
        if (p->sampler != nil) [p->sampler release];
        if (p->pipeline != nil) [p->pipeline release];
        if (p->gpu_pipeline != nil) [p->gpu_pipeline release];
        if (p->queue != nil) [p->queue release];
        if (p->view != NULL) {
            SDL_Metal_DestroyView(p->view);
            p->view = NULL;
        }
        if (p->device != nil) [p->device release];
    }
    free(p->rgba);
    free(p);
}
