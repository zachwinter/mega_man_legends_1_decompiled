/* Objective-C++ Metal R1 GPU renderer (metal_gpu.h). */
#import <Foundation/Foundation.h>
#import <TargetConditionals.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>
#endif

#include "metal_gpu.h"
#include "cap_policy.h"

extern "C" {
#include "gte_state.h"
#include "temporal.h"
}

#include <mach-o/dyld.h>
#include <math.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Exact copy of gpu.metal (used when the precompiled gpu.metallib is absent; a test checks sync). */
static const char kGpuShaderSource[] =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "\n"
    "/* R1 Metal GPU renderer shaders (docs/design-2.0/renderer-macos.md, P3/R1), with the R2 (P4) precise vertex\n"
    " * depth written through the vertex z (Metal NDC z 0..1: 0 near, 1 far; painter order for colour is kept by the\n"
    " * pipeline's depth compare Always while the depth attachment records z).\n"
    " *\n"
    " * Two textures at N x N VRAM resolution (1024*N x 512*N, RGBA8Unorm):\n"
    " *   raw   : each 16-bit VRAM halfword replicated N x N as R=low byte, G=high byte (exact texel/palette data)\n"
    " *   color : expanded 15-bit VRAM colour replicated/drawn at N x N, alpha = mask bit (0 or 1)\n"
    " * Primitives render into `color` at N x N with framebuffer fetch ([[color(0)]]) so mask check/set, semi-transparency\n"
    " * (ABR 0..3), dithering and 5-bit quantisation follow gpu_soft's pixel pipeline. Textures are sampled from `raw` with\n"
    " * per-fragment texel resolution: an uploaded texel spans N x N fragments and is sharp at any scale. */\n"
    "\n"
    "struct GpuVertex {\n"
    "    float4 color;   /* 0..255 per channel (already 0..255 floats) */\n"
    "    float4 pos;     /* xy NDC position, z NDC depth [0,1] (Metal: 0 near, 1 far; fallback 1), w 1 */\n"
    "    float2 uv;      /* 0..255 texture coordinates */\n"
    "    float2 motion;  /* P6 object motion delta in PS1 screen pixels (previous minus current), 0 when not keyed */\n"
    "    float has_motion; /* 1 when motion is keyed object motion, 0 to use camera reprojection */\n"
    "    float pad0;\n"
    "};\n"
    "\n"
    "struct GpuVaryings {\n"
    "    float4 position [[position]];\n"
    "    float4 color;\n"
    "    float2 uv;\n"
    "    float2 motion;\n"
    "    float has_motion;\n"
    "};\n"
    "\n"
    "struct GpuUniforms {\n"
    "    uint scale;\n"
    "    uint textured;\n"
    "    uint raw;\n"
    "    uint semi;\n"
    "    uint dither;\n"
    "    uint depth;       /* 0=4-bit CLUT, 1=8-bit CLUT, 2=15-bit direct */\n"
    "    uint page_x, page_y;\n"
    "    uint clut_x, clut_y;\n"
    "    uint win_mask_x, win_mask_y, win_off_x, win_off_y;\n"
    "    uint abr;\n"
    "    uint mask_set;\n"
    "    uint mask_check;\n"
    "    float reactive;   /* P6 reactive-mask value for this primitive (0 opaque 3D hit, 0.5 semi, 1 2D/miss) */\n"
    "    float aux_pad;\n"
    "    uint rect_mode;   /* GP0 rectangles: snap texels/geometry to whole PS1 pixel blocks */\n"
    "    int rect_x, rect_y;\n"
    "    int rect_u, rect_v;\n"
    "    uint rect_flip_x, rect_flip_y;\n"
    "};\n"
    "\n"
    "struct GpuFragmentOut {\n"
    "    float4 color [[color(0)]];\n"
    "    float4 aux [[color(1)]];   /* R reactive, G/B object motion (PS1 pixels), A has_motion */\n"
    "};\n"
    "\n"
    "struct FillParams {\n"
    "    uint scale, x, y, w, h, color;\n"
    "};\n"
    "\n"
    "struct UploadParams {\n"
    "    uint scale, x, y, w, h, npixels;\n"
    "};\n"
    "\n"
    "struct ClearParams {\n"
    "    uint scale, w, h;\n"
    "};\n"
    "\n"
    "vertex GpuVaryings pc_gpu_vertex(uint vid [[vertex_id]],\n"
    "                                 const device GpuVertex *verts [[buffer(0)]]) {\n"
    "    GpuVaryings out;\n"
    "    GpuVertex v = verts[vid];\n"
    "    out.position = v.pos;\n"
    "    out.color = v.color;\n"
    "    out.uv = v.uv;\n"
    "    out.motion = v.motion;\n"
    "    out.has_motion = v.has_motion;\n"
    "    return out;\n"
    "}\n"
    "\n"
    "static float4 expand5_color(uint px) {\n"
    "    uint r = px & 31u;\n"
    "    uint g = (px >> 5) & 31u;\n"
    "    uint b = (px >> 10) & 31u;\n"
    "    float3 c = float3(float((r << 3) | (r >> 2)),\n"
    "                      float((g << 3) | (g >> 2)),\n"
    "                      float((b << 3) | (b >> 2))) / 255.0;\n"
    "    return float4(c, (px & 0x8000u) != 0u ? 1.0 : 0.0);\n"
    "}\n"
    "\n"
    "static float4 encode_raw8(uint hw) {\n"
    "    return float4(float(hw & 0xFFu) / 255.0, float((hw >> 8) & 0xFFu) / 255.0, 0.0, 1.0);\n"
    "}\n"
    "\n"
    "static uint fetch_hw(texture2d<float> vram, uint x, uint y) {\n"
    "    constexpr sampler s(coord::normalized, address::clamp_to_edge, filter::nearest);\n"
    "    float2 p = (float2(float(x & 1023u), float(y & 511u)) + 0.5) / float2(1024.0, 512.0);\n"
    "    float4 v = vram.sample(s, p);\n"
    "    return uint(round(v.r * 255.0)) | (uint(round(v.g * 255.0)) << 8);\n"
    "}\n"
    "\n"
    "static int dither_at(int x, int y) {\n"
    "    int idx = (y & 3) * 4 + (x & 3);\n"
    "    const int m[16] = {-4, 0, -3, 1, 2, -2, 3, -1, -3, 1, -4, 0, 3, -1, 2, -2};\n"
    "    return m[idx];\n"
    "}\n"
    "\n"
    "static uint to5(int c8, int dither, int x, int y) {\n"
    "    if (dither != 0) c8 += dither_at(x, y);\n"
    "    c8 = clamp(c8, 0, 255);\n"
    "    return uint(c8) >> 3;\n"
    "}\n"
    "\n"
    "static uint blend5_chan(uint b, uint f, uint abr) {\n"
    "    uint r;\n"
    "    if (abr == 0u) r = (b + f) >> 1;\n"
    "    else if (abr == 1u) r = b + f;\n"
    "    else if (abr == 2u) r = b > f ? b - f : 0u;\n"
    "    else r = b + (f >> 2);\n"
    "    return min(r, 31u);\n"
    "}\n"
    "\n"
    "static uint dst5_chan(float v) {\n"
    "    return uint(round(v * 255.0)) >> 3;\n"
    "}\n"
    "\n"
    "static float4 pc_gpu_shade(GpuVaryings in, float4 dst, constant GpuUniforms &u, texture2d<float> vram) {\n"
    "    int2 orig = int2(floor(in.position.xy / float(u.scale)));\n"
    "    uint dst_mask = dst.a > 0.5 ? 1u : 0u;\n"
    "    if (u.mask_check != 0u && dst_mask != 0u) return dst;\n"
    "\n"
    "    if (u.textured != 0u) {\n"
    "        int iuc, ivc;\n"
    "        if (u.rect_mode != 0u) {\n"
    "            /* Rectangles are axis-aligned sprites: derive the texel from the PS1 pixel block, so every N x N\n"
    "             * fragment of a pixel samples the same texel and adjacent tiled rectangles never bleed into each\n"
    "             * other (gpu_soft samples each rectangle pixel at its integer position). */\n"
    "            int dx = orig.x - u.rect_x;\n"
    "            int dy = orig.y - u.rect_y;\n"
    "            iuc = (u.rect_flip_x != 0u ? u.rect_u - dx : u.rect_u + dx) & 0xFF;\n"
    "            ivc = (u.rect_flip_y != 0u ? u.rect_v - dy : u.rect_v + dy) & 0xFF;\n"
    "        } else {\n"
    "            iuc = int(floor(in.uv.x + 0.5));\n"
    "            ivc = int(floor(in.uv.y + 0.5));\n"
    "        }\n"
    "        uint uu = (((uint(iuc) & ~u.win_mask_x) | (u.win_off_x & u.win_mask_x)) & 0xFFu);\n"
    "        uint vv = (((uint(ivc) & ~u.win_mask_y) | (u.win_off_y & u.win_mask_y)) & 0xFFu);\n"
    "        uint t;\n"
    "        if (u.depth == 0u) {\n"
    "            uint hw = fetch_hw(vram, u.page_x + uu / 4u, u.page_y + vv);\n"
    "            uint idx = (hw >> ((uu & 3u) * 4u)) & 0xFu;\n"
    "            t = fetch_hw(vram, u.clut_x + idx, u.clut_y);\n"
    "        } else if (u.depth == 1u) {\n"
    "            uint hw = fetch_hw(vram, u.page_x + uu / 2u, u.page_y + vv);\n"
    "            uint idx = (hw >> ((uu & 1u) * 8u)) & 0xFFu;\n"
    "            t = fetch_hw(vram, u.clut_x + idx, u.clut_y);\n"
    "        } else {\n"
    "            t = fetch_hw(vram, u.page_x + uu, u.page_y + vv);\n"
    "        }\n"
    "        if (t == 0u) return dst;\n"
    "\n"
    "        uint src_mask = (t >> 15) & 1u;\n"
    "        uint t5[3] = {t & 31u, (t >> 5) & 31u, (t >> 10) & 31u};\n"
    "        int col[3] = {clamp(int(round(in.color.r)), 0, 255),\n"
    "                      clamp(int(round(in.color.g)), 0, 255),\n"
    "                      clamp(int(round(in.color.b)), 0, 255)};\n"
    "        uint dB5[3] = {dst5_chan(dst.r), dst5_chan(dst.g), dst5_chan(dst.b)};\n"
    "\n"
    "        if (u.semi != 0u && u.raw == 0u && src_mask != 0u) {\n"
    "            /* gpu_soft's blend_modulated (R15): semi-transparent modulated texel enters the blend unsaturated. */\n"
    "            uint out5[3];\n"
    "            for (uint c = 0; c < 3u; c++) {\n"
    "                if (u.dither != 0u) {\n"
    "                    int bb = int(dB5[c] << 3);\n"
    "                    int tt = int(t5[c] << 3);\n"
    "                    int f = (tt * col[c]) >> 7;\n"
    "                    int r;\n"
    "                    if (u.abr == 0u) r = (bb + f) >> 1;\n"
    "                    else if (u.abr == 1u) r = bb + f;\n"
    "                    else if (u.abr == 2u) r = bb - f;\n"
    "                    else r = bb + (f >> 2);\n"
    "                    out5[c] = to5(r, 1, orig.x, orig.y);\n"
    "                } else {\n"
    "                    int bb = int(dB5[c]);\n"
    "                    int tt = int(t5[c]);\n"
    "                    int f = (tt * col[c]) >> 7;\n"
    "                    int r;\n"
    "                    if (u.abr == 0u) r = (bb + f) >> 1;\n"
    "                    else if (u.abr == 1u) r = bb + f;\n"
    "                    else if (u.abr == 2u) r = bb - f;\n"
    "                    else r = bb + (((tt >> 2) * col[c]) >> 7);\n"
    "                    out5[c] = uint(clamp(r, 0, 31));\n"
    "                }\n"
    "            }\n"
    "            uint px = out5[0] | (out5[1] << 5) | (out5[2] << 10) | 0x8000u;\n"
    "            return expand5_color(px);\n"
    "        }\n"
    "\n"
    "        uint out5[3];\n"
    "        if (u.raw != 0u) {\n"
    "            out5[0] = t5[0]; out5[1] = t5[1]; out5[2] = t5[2];\n"
    "        } else {\n"
    "            for (uint c = 0; c < 3u; c++) {\n"
    "                int t8 = int(t5[c] << 3);\n"
    "                int m = (t8 * col[c]) >> 7;\n"
    "                out5[c] = to5(min(m, 255), int(u.dither), orig.x, orig.y);\n"
    "            }\n"
    "        }\n"
    "        if (u.semi != 0u && src_mask != 0u) {\n"
    "            for (uint c = 0; c < 3u; c++) out5[c] = blend5_chan(dB5[c], out5[c], u.abr);\n"
    "        }\n"
    "        uint new_mask = (u.mask_set != 0u || src_mask != 0u) ? 1u : 0u;\n"
    "        uint px = out5[0] | (out5[1] << 5) | (out5[2] << 10) | (new_mask << 15);\n"
    "        return expand5_color(px);\n"
    "    } else {\n"
    "        int col[3] = {clamp(int(round(in.color.r)), 0, 255),\n"
    "                      clamp(int(round(in.color.g)), 0, 255),\n"
    "                      clamp(int(round(in.color.b)), 0, 255)};\n"
    "        uint out5[3];\n"
    "        for (uint c = 0; c < 3u; c++) out5[c] = to5(col[c], int(u.dither), orig.x, orig.y);\n"
    "        if (u.semi != 0u) {\n"
    "            uint dB5[3] = {dst5_chan(dst.r), dst5_chan(dst.g), dst5_chan(dst.b)};\n"
    "            for (uint c = 0; c < 3u; c++) out5[c] = blend5_chan(dB5[c], out5[c], u.abr);\n"
    "        }\n"
    "        uint new_mask = u.mask_set != 0u ? 1u : 0u;\n"
    "        uint px = out5[0] | (out5[1] << 5) | (out5[2] << 10) | (new_mask << 15);\n"
    "        return expand5_color(px);\n"
    "    }\n"
    "}\n"
    "\n"
    "fragment float4 pc_gpu_fragment(GpuVaryings in [[stage_in]],\n"
    "                                float4 dst [[color(0)]],\n"
    "                                constant GpuUniforms &u [[buffer(1)]],\n"
    "                                texture2d<float> vram [[texture(0)]]) {\n"
    "    return pc_gpu_shade(in, dst, u, vram);\n"
    "}\n"
    "\n"
    "fragment GpuFragmentOut pc_gpu_fragment_aux(GpuVaryings in [[stage_in]],\n"
    "                                            float4 dst [[color(0)]],\n"
    "                                            constant GpuUniforms &u [[buffer(1)]],\n"
    "                                            texture2d<float> vram [[texture(0)]]) {\n"
    "    GpuFragmentOut out;\n"
    "    float has = in.has_motion > 0.5 ? 1.0 : 0.0;\n"
    "    out.color = pc_gpu_shade(in, dst, u, vram);\n"
    "    out.aux = float4(clamp(u.reactive, 0.0, 1.0), in.motion.x * has, in.motion.y * has, has);\n"
    "    return out;\n"
    "}\n"
    "\n"
    "kernel void pc_gpu_fill(texture2d<float, access::write> color [[texture(0)]],\n"
    "                        texture2d<float, access::write> raw [[texture(1)]],\n"
    "                        constant FillParams &p [[buffer(0)]],\n"
    "                        uint2 gid [[thread_position_in_grid]]) {\n"
    "    if (gid.x >= p.w * p.scale || gid.y >= p.h * p.scale) return;\n"
    "    uint i = gid.x / p.scale, j = gid.y / p.scale;\n"
    "    uint sx = gid.x % p.scale, sy = gid.y % p.scale;\n"
    "    uint vx = (p.x + i) & 1023u, vy = (p.y + j) & 511u;\n"
    "    uint2 dst = uint2(vx * p.scale + sx, vy * p.scale + sy);\n"
    "    color.write(expand5_color(p.color), dst);\n"
    "    raw.write(encode_raw8(p.color), dst);\n"
    "}\n"
    "\n"
    "kernel void pc_gpu_upload(texture2d<float, access::write> color [[texture(0)]],\n"
    "                          texture2d<float, access::write> raw [[texture(1)]],\n"
    "                          constant UploadParams &p [[buffer(0)]],\n"
    "                          const device ushort *src [[buffer(1)]],\n"
    "                          uint2 gid [[thread_position_in_grid]]) {\n"
    "    if (gid.x >= p.w * p.scale || gid.y >= p.h * p.scale) return;\n"
    "    uint i = gid.x / p.scale, j = gid.y / p.scale;\n"
    "    uint idx = j * p.w + i;\n"
    "    if (idx >= p.npixels) return;\n"
    "    uint sx = gid.x % p.scale, sy = gid.y % p.scale;\n"
    "    uint vx = (p.x + i) & 1023u, vy = (p.y + j) & 511u;\n"
    "    uint2 dst = uint2(vx * p.scale + sx, vy * p.scale + sy);\n"
    "    uint hw = uint(src[idx]);\n"
    "    color.write(expand5_color(hw), dst);\n"
    "    raw.write(encode_raw8(hw), dst);\n"
    "}\n"
    "\n"
    "kernel void pc_gpu_clear(texture2d<float, access::write> color [[texture(0)]],\n"
    "                         texture2d<float, access::write> raw [[texture(1)]],\n"
    "                         constant ClearParams &p [[buffer(0)]],\n"
    "                         uint2 gid [[thread_position_in_grid]]) {\n"
    "    if (gid.x >= p.w * p.scale || gid.y >= p.h * p.scale) return;\n"
    "    float4 c = float4(0.0, 0.0, 0.0, 0.0);\n"
    "    color.write(c, gid);\n"
    "    raw.write(float4(0.0, 0.0, 0.0, 1.0), gid);\n"
    "}\n"
    "\n"
    "/* P6 auxiliary temporal texture (RGBA16Float, N x N VRAM layout): R = reactive mask, G/B = object motion delta\n"
    " * in PS1 screen pixels, A = 1 when the object motion is keyed. VRAM fill/upload writes are conservatively reactive\n"
    " * (2D/background content); clear resets the auxiliary state. */\n"
    "kernel void pc_gpu_aux_fill(texture2d<float, access::write> aux [[texture(0)]],\n"
    "                            constant FillParams &p [[buffer(0)]],\n"
    "                            uint2 gid [[thread_position_in_grid]]) {\n"
    "    if (gid.x >= p.w * p.scale || gid.y >= p.h * p.scale) return;\n"
    "    uint i = gid.x / p.scale, j = gid.y / p.scale;\n"
    "    uint sx = gid.x % p.scale, sy = gid.y % p.scale;\n"
    "    uint vx = (p.x + i) & 1023u, vy = (p.y + j) & 511u;\n"
    "    aux.write(float4(1.0, 0.0, 0.0, 0.0), uint2(vx * p.scale + sx, vy * p.scale + sy));\n"
    "}\n"
    "\n"
    "kernel void pc_gpu_aux_clear(texture2d<float, access::write> aux [[texture(0)]],\n"
    "                             constant ClearParams &p [[buffer(0)]],\n"
    "                             uint2 gid [[thread_position_in_grid]]) {\n"
    "    if (gid.x >= p.w * p.scale || gid.y >= p.h * p.scale) return;\n"
    "    aux.write(float4(0.0, 0.0, 0.0, 0.0), gid);\n"
    "}\n"
    "\n"
    "/* Offscreen display capture (tests): stretch the display area of the scaled VRAM into an out_w x out_h target. */\n"
    "struct CaptureParams {\n"
    "    float uv0_x, uv0_y, uv1_x, uv1_y;\n"
    "    uint start_x, start_y, area_w, area_h;\n"
    "    uint blank, depth24;\n"
    "};\n"
    "\n"
    "struct CaptureVaryings {\n"
    "    float4 position [[position]];\n"
    "    float2 ndc;\n"
    "};\n"
    "\n"
    "vertex CaptureVaryings pc_gpu_capture_vertex(uint vid [[vertex_id]]) {\n"
    "    float2 p = float2((vid << 1) & 2, vid & 2);\n"
    "    CaptureVaryings out;\n"
    "    out.position = float4(p * 2.0 - 1.0, 0.0, 1.0);\n"
    "    out.ndc = out.position.xy;\n"
    "    return out;\n"
    "}\n"
    "\n"
    "fragment float4 pc_gpu_capture_fragment(CaptureVaryings in [[stage_in]],\n"
    "                                        constant CaptureParams &p [[buffer(0)]],\n"
    "                                        texture2d<float> color [[texture(0)]],\n"
    "                                        texture2d<float> raw [[texture(1)]],\n"
    "                                        sampler filter [[sampler(0)]]) {\n"
    "    if (p.blank != 0u) return float4(0.0, 0.0, 0.0, 1.0);\n"
    "    float2 t = in.ndc * 0.5 + 0.5;\n"
    "    float2 up = float2(t.x, 1.0 - t.y);\n"
    "    if (p.depth24 != 0u && p.area_w != 0u && p.area_h != 0u) {\n"
    "        uint col = min(uint(floor(up.x * float(p.area_w))), p.area_w - 1u);\n"
    "        uint row = min(uint(floor(up.y * float(p.area_h))), p.area_h - 1u);\n"
    "        uint hw0 = fetch_hw(raw, p.start_x + (col * 3u) / 2u, p.start_y + row);\n"
    "        uint b0 = col & 1u ? hw0 >> 8 : hw0 & 0xFFu;\n"
    "        uint hw1 = fetch_hw(raw, p.start_x + (col * 3u + 1u) / 2u, p.start_y + row);\n"
    "        uint bi1 = col * 3u + 1u;\n"
    "        uint b1 = bi1 & 1u ? hw1 >> 8 : hw1 & 0xFFu;\n"
    "        uint bi2 = col * 3u + 2u;\n"
    "        uint hw2 = fetch_hw(raw, p.start_x + bi2 / 2u, p.start_y + row);\n"
    "        uint b2 = bi2 & 1u ? hw2 >> 8 : hw2 & 0xFFu;\n"
    "        return float4(float(b0) / 255.0, float(b1) / 255.0, float(b2) / 255.0, 1.0);\n"
    "    }\n"
    "    float2 uv = float2(p.uv0_x, p.uv0_y) + up * float2(p.uv1_x, p.uv1_y);\n"
    "    float3 c = color.sample(filter, uv).rgb;\n"
    "    return float4(c, 1.0);\n"
    "}\n"
;

/* ---- CPU-side structures (layouts shared with gpu.metal) ---------------------------------------------------- */

typedef struct {
    float color[4];     /* 0..255 per channel */
    float pos[4];       /* x, y NDC; z NDC depth [0,1] (Metal: 0 near, 1 far); w 1 */
    float uv[2];
    float motion[2];    /* P6 object motion delta in PS1 screen pixels (previous minus current) */
    float has_motion;
    float pad;          /* match MSL GpuVertex alignment/size (64 bytes: float4 alignment rounds 56 up to 64) */
    float pad2[2];
} GpuVertex;
static_assert(sizeof(GpuVertex) == 64 && offsetof(GpuVertex, pos) == 16 && offsetof(GpuVertex, uv) == 32 &&
              offsetof(GpuVertex, motion) == 40 && offsetof(GpuVertex, has_motion) == 48,
              "GpuVertex must match gpu.metal's struct layout");

typedef struct {
    u32 scale;
    u32 textured, raw, semi, dither, depth;
    u32 page_x, page_y, clut_x, clut_y;
    u32 win_mask_x, win_mask_y, win_off_x, win_off_y;
    u32 abr, mask_set, mask_check;
    float reactive, aux_pad;
    u32 rect_mode;
    s32 rect_x, rect_y;
    s32 rect_u, rect_v;
    u32 rect_flip_x, rect_flip_y;
} GpuUniforms;
static_assert(sizeof(GpuUniforms) == 104, "GpuUniforms must match gpu.metal's struct layout");

typedef struct {
    u32 scale, x, y, w, h, color;
} FillParams;

typedef struct {
    u32 scale, x, y, w, h, npixels;
} UploadParams;

typedef struct {
    u32 scale, w, h;
} ClearParams;

typedef struct {
    float uv0_x, uv0_y, uv1_x, uv1_y;
    u32 start_x, start_y, area_w, area_h;
    u32 blank, depth24;
} CaptureParams;

typedef enum {
    NC_DRAW = 0,
    NC_FILL,
    NC_UPLOAD,
    NC_CLEAR
} NcKind;

typedef struct {
    NcKind kind;
    /* draw */
    GpuUniforms u;
    u32 sx, sy, sw, sh;
    u32 first_vertex, vertex_count;
    u8 depth_mode;      /* 0 legacy Always+write, 1 painter Always no-write (F2 2D/semi), 2 depth-tested LessEqual (F2 opaque) */
    /* fill / fill params */
    u32 x, y, w, h;
    u16 color;
    /* upload */
    u16 *pixels;
    u32 npixels, pix_cap;
} NcItem;

struct PcMetalGpu {
    id<MTLDevice> device;
    id<MTLCommandQueue> queue;
    int requested_scale, scale;
    int policy_max_scale;
    int default_scale;
    char device_name[128];
    char clamp_reason[64];
    char policy_reason[64];
    id<MTLTexture> color_tex;
    id<MTLTexture> raw_tex;
    id<MTLTexture> depth_tex;
    id<MTLTexture> aux_tex;     /* P6 temporal auxiliary texture (only allocated when temporal inputs are enabled) */
    id<MTLDepthStencilState> depth_state;
    id<MTLDepthStencilState> depth_state_nowrite, depth_state_less;
    id<MTLComputePipelineState> fill_pipe, upload_pipe, clear_pipe;
    id<MTLComputePipelineState> aux_fill_pipe, aux_clear_pipe;
    id<MTLRenderPipelineState> prim_pipe, prim_pipe_aux, capture_pipe;
    id<MTLSamplerState> nearest_sampler, linear_sampler;
    int temporal_inputs;        /* P6: write depth/motion/reactive inputs for MetalFX Temporal */
    uint64_t frame_serial;      /* increments each flush that submitted queued picture commands */
    int depth_needs_clear;
    int precise_vertices;       /* R2: automatic when Metal R1 is active */
    u32 fix_flicker;            /* P5: effective PC_FLICKER_F1/F2, off by default; 0 when precise_vertices is off */
    u32 fix_flicker_requested;  /* what the caller asked for (stats/logging) */
    uint64_t flicker_f1_captures, flicker_f1_clipped, flicker_f1_dropped;
    uint64_t flicker_f2_depth_tested, flicker_f2_painter;
    float jitter_x, jitter_y;   /* R2 sub-pixel jitter, PS1 screen pixels, renderer path only */
    uint64_t r2_lookups, r2_hits, r2_misses;
    GpuFrontXfer xfer;
    GpuFrontState state;
    u16 *shadow;
    NcItem *items;
    u32 nitems, capitems;
    int pending_upload;         /* index into items, or -1 */
    GpuVertex *verts;
    u32 nverts, capverts;
    int oom;
    char last_error[256];
};

/* ---- small helpers ------------------------------------------------------------------------------------------ */

static void set_err(char *err, size_t n, const char *fmt, ...) {
    va_list ap;

    if (err != NULL && n != 0) {
        va_start(ap, fmt);
        vsnprintf(err, n, fmt, ap);
        va_end(ap);
    }
}

static s32 sext11(u32 v) {
    return (s32)((v & 0x7FFu) ^ 0x400u) - 0x400u;
}

static s32 iabs(s32 v) {
    return v < 0 ? -v : v;
}

static s32 imin(s32 a, s32 b) { return a < b ? a : b; }
static s32 imax(s32 a, s32 b) { return a > b ? a : b; }

static int64_t floor_div64(int64_t n, int64_t d) {
    int64_t q = n / d;

    if (n % d != 0 && n < 0) q--;
    return q;
}

static u16 *shadow_at(PcMetalGpu *g, u32 x, u32 y) {
    return &g->shadow[(y & 511u) * 1024u + (x & 1023u)];
}

static void apply_offset(PcMetalGpu *g, s32 *x, s32 *y) {
    *x = sext11((u32)(*x + g->state.off_x));
    *y = sext11((u32)(*y + g->state.off_y));
}

static int edge_too_big(s32 ax, s32 ay, s32 bx, s32 by) {
    return iabs(ax - bx) > 1023 || iabs(ay - by) > 511;
}

static int tri_too_big(s32 ax, s32 ay, s32 bx, s32 by, s32 cx, s32 cy) {
    return edge_too_big(ax, ay, bx, by) || edge_too_big(bx, by, cx, cy) || edge_too_big(cx, cy, ax, ay);
}

static NcItem *new_item(PcMetalGpu *g, NcKind kind) {
    NcItem *it;

    if (g->oom) return NULL;
    if (g->nitems == g->capitems) {
        u32 cap = g->capitems ? g->capitems * 2u : 256u;
        NcItem *p = (NcItem *)realloc(g->items, (size_t)cap * sizeof(NcItem));

        if (p == NULL) {
            g->oom = 1;
            return NULL;
        }
        g->items = p;
        g->capitems = cap;
    }
    it = &g->items[g->nitems++];
    memset(it, 0, sizeof(*it));
    it->kind = kind;
    return it;
}

static void push_vertex(PcMetalGpu *g, float ndc_x, float ndc_y, float ndc_z, float r, float gr, float b, float u, float v,
                        float mx, float my, float has_motion) {
    GpuVertex *vx;

    if (g->oom) return;
    if (g->nverts == g->capverts) {
        u32 cap = g->capverts ? g->capverts * 2u : 1024u;
        GpuVertex *p = (GpuVertex *)realloc(g->verts, (size_t)cap * sizeof(GpuVertex));

        if (p == NULL) {
            g->oom = 1;
            return;
        }
        g->verts = p;
        g->capverts = cap;
    }
    vx = &g->verts[g->nverts++];
    vx->color[0] = r;
    vx->color[1] = gr;
    vx->color[2] = b;
    vx->color[3] = 255.0f;
    vx->pos[0] = ndc_x;
    vx->pos[1] = ndc_y;
    vx->pos[2] = ndc_z;
    vx->pos[3] = 1.0f;
    vx->uv[0] = u;
    vx->uv[1] = v;
    vx->motion[0] = mx;
    vx->motion[1] = my;
    vx->has_motion = has_motion;
    vx->pad = 0.0f;
    vx->pad2[0] = 0.0f;
    vx->pad2[1] = 0.0f;
}

/* polygon/rectangle coordinate mapping: original integer coordinate c -> the centre of the target texel the display
 * pass selects for PS1 pixel c (target index c*N + floor(N/2), centre = c*N + floor(N/2) + 0.5). At N=1 that is the
 * plain pixel centre c + 0.5; at N>1 scaling about it keeps the downscaled picture on gpu_soft's sample grid instead of
 * shifting it half a PS1 pixel when N is even. */
static double scale_sample_offset(int n) {
    return (double)(n / 2) + 0.5;
}

static float ndc_x_coord(const PcMetalGpu *g, float c) {
    double n = (double)g->scale;
    return (float)(2.0 * (c * n + scale_sample_offset(g->scale)) / (1024.0 * n) - 1.0);
}

static float ndc_y_coord(const PcMetalGpu *g, float c) {
    double n = (double)g->scale;
    return (float)(1.0 - 2.0 * (c * n + scale_sample_offset(g->scale)) / (512.0 * n));
}

/* line pixel quads cover the exact N x N block of original pixel (x, y): scaled window boundaries x*N..(x+1)*N. */
static float ndc_x_block(s32 x) {
    return (float)(2.0 * (double)x / 1024.0 - 1.0);
}

static float ndc_y_block(s32 y) {
    return (float)(1.0 - 2.0 * (double)y / 512.0);
}

/* GP0 rectangles are axis-aligned pixel blocks: their vertices sit on whole PS1 pixel boundaries (x*N, y*N),
 * so an N x N rectangle covers exactly the N x N blocks of its pixels. The fragment shader derives each
 * pixel's texel from the block (rect_mode), matching gpu_soft's per-pixel rectangle sampling at any scale. */
static float ndc_x_edge(double x) {
    return (float)(2.0 * x / 1024.0 - 1.0);
}

static float ndc_y_edge(double y) {
    return (float)(1.0 - 2.0 * y / 512.0);
}

typedef struct {
    float pos[2];
    float z;        /* NDC depth [0,1]; fallback 1.0 (far) */
    float col[4];
    float uv[2];
    float motion[2]; /* P6 object motion delta in PS1 screen pixels */
    float has_motion;
} LVtx;

static void emit_tri(PcMetalGpu *g, LVtx a, LVtx b, LVtx c) {
    double ax = a.pos[0], ay = -a.pos[1];
    double bx = b.pos[0], by = -b.pos[1];
    double cx = c.pos[0], cy = -c.pos[1];
    double area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);

    /* orient with screen-space positive area (x right, y down) like gpu_soft's raster_tri swaps */
    if (area < 0.0) {
        LVtx t = b;
        b = c;
        c = t;
    }
    push_vertex(g, a.pos[0], a.pos[1], a.z, a.col[0], a.col[1], a.col[2], a.uv[0], a.uv[1],
                a.motion[0], a.motion[1], a.has_motion);
    push_vertex(g, b.pos[0], b.pos[1], b.z, b.col[0], b.col[1], b.col[2], b.uv[0], b.uv[1],
                b.motion[0], b.motion[1], b.has_motion);
    push_vertex(g, c.pos[0], c.pos[1], c.z, c.col[0], c.col[1], c.col[2], c.uv[0], c.uv[1],
                c.motion[0], c.motion[1], c.has_motion);
}

static void emit_quad(PcMetalGpu *g, LVtx a, LVtx b, LVtx c, LVtx d) {
    emit_tri(g, a, b, c);
    emit_tri(g, b, c, d);
}

static LVtx make_lvtx(float nx, float ny, float r, float gr, float b, float u, float v) {
    LVtx t;

    t.pos[0] = nx;
    t.pos[1] = ny;
    t.z = 1.0f;
    t.col[0] = r;
    t.col[1] = gr;
    t.col[2] = b;
    t.col[3] = 255.0f;
    t.uv[0] = u;
    t.uv[1] = v;
    t.motion[0] = 0.0f;
    t.motion[1] = 0.0f;
    t.has_motion = 0.0f;
    return t;
}

static void set_scissor(PcMetalGpu *g, NcItem *it) {
    s32 x0 = imax(g->state.area_x1, 0);
    s32 y0 = imax(g->state.area_y1, 0);
    s32 x1 = imin(g->state.area_x2, 1023);
    s32 y1 = imin(g->state.area_y2, 511);
    int n = g->scale;

    if (x0 > x1 || y0 > y1) {
        it->sw = it->sh = 0;
        return;
    }
    it->sx = (u32)(x0 * n);
    it->sy = (u32)(y0 * n);
    it->sw = (u32)((x1 - x0 + 1) * n);
    it->sh = (u32)((y1 - y0 + 1) * n);
}

static void base_uniforms(PcMetalGpu *g, GpuUniforms *u) {
    memset(u, 0, sizeof(*u));
    u->scale = (u32)g->scale;
    u->abr = (g->state.draw_mode >> 5) & 3u;
    u->mask_set = g->state.mask_set & 1u;
    u->mask_check = g->state.mask_check & 1u;
}

static void textured_uniforms(PcMetalGpu *g, GpuUniforms *u, u32 clut, int raw) {
    u32 tw = g->state.tex_window;
    u32 m = g->state.draw_mode;

    u->textured = 1;
    u->raw = (u32)(raw != 0);
    u->depth = (m >> 7) & 3u;
    if (u->depth == 3u) u->depth = 2u;
    u->page_x = (m & 0xFu) * 64u;
    u->page_y = ((m >> 4) & 1u) * 256u;
    u->clut_x = (clut & 0x3Fu) * 16u;
    u->clut_y = (clut >> 6) & 0x1FFu;
    u->win_mask_x = (tw & 0x1Fu) * 8u;
    u->win_mask_y = ((tw >> 5) & 0x1Fu) * 8u;
    u->win_off_x = ((tw >> 10) & 0x1Fu) * 8u;
    u->win_off_y = ((tw >> 15) & 0x1Fu) * 8u;
}

/* ---- command execution -------------------------------------------------------------------------------------- */

static double wrap11_coord(double v) {
    double q;
    int64_t qi;

    if (v >= -1024.0 && v <= 1023.0) return v;
    q = v / 2048.0;
    qi = (int64_t)q;
    if ((double)qi > q) qi--;
    v -= 2048.0 * (double)qi;
    if (v >= 1024.0) v -= 2048.0;
    if (v < -1024.0) v += 2048.0;
    return v;
}

/* R2 precise coordinates: the GTE projection is clamped to its 11-bit register range for rendering parity (raw
 * out-of-range values stay in the table for future near-plane clipping), then the GP0 draw offset is added and
 * wrapped to signed 11 bits like gpu_soft's sext11 on the integer words. */
static double precise_coord(double v, s32 off) {
    if (v < -1024.0) v = -1024.0;
    else if (v > 1023.0) v = 1023.0;
    return wrap11_coord(v + (double)off);
}

static int emit_clipped_tri(PcMetalGpu *g, const PcFlickerVertex in[3], int depth_test) {
    PcFlickerVertex out[2][3];
    int ntris = pc_flicker_clip_triangle(in, PC_FLICKER_CLIP_NEAR, out);
    int t, v;

    for (t = 0; t < ntris; t++) {
        LVtx p[3];
        for (v = 0; v < 3; v++) {
            double z = out[t][v].depth;
            double px = out[t][v].x, py = out[t][v].y;

            if (depth_test) {
                z -= PC_FLICKER_DEPTH_BIAS;
                if (z < 0.0) z = 0.0;
            }
            if (!(px == px)) px = 0.0;
            if (!(py == py)) py = 0.0;
            if (px < -1e7) px = -1e7;
            if (px > 1e7) px = 1e7;
            if (py < -1e7) py = -1e7;
            if (py > 1e7) py = 1e7;
            p[v] = make_lvtx(ndc_x_coord(g, (float)px), ndc_y_coord(g, (float)py),
                             out[t][v].r, out[t][v].g, out[t][v].b, (float)out[t][v].u, (float)out[t][v].v);
            p[v].z = (float)z;
        }
        emit_tri(g, p[0], p[1], p[2]);
    }
    return ntris;
}

static void exec_polygon(PcMetalGpu *g, const GpuFrontStep *st, const PcFlickerRaw *override) {
    const u32 *w = st->words;
    int gouraud = st->gouraud, quad = st->quad, tex = st->textured, raw = st->raw;
    u32 nv = quad ? 4u : 3u;
    u32 idx = 1, i;
    u32 clut = 0, tpage = 0;
    s32 vx[4], vy[4], vu[4], vv[4], cr[4], cg[4], cb[4];
    double fx[4], fy[4], fz[4], rx[4], ry[4], rd[4], hx[4], hy[4], hz[4];
    double omx[4], omy[4];
    int have[4], mhave[4];
    int all_have = 1, depth_test, needs_clip = 0, emitted = 0, motion_miss = 0;
    const u32 *xy_addr[4];
    int big0, big1;
    int restore_state;
    GpuFrontState saved_state;
    GpuUniforms u;
    NcItem *it;
    u32 first_vertex;

    memset(vx, 0, sizeof(vx));
    memset(vy, 0, sizeof(vy));
    memset(vu, 0, sizeof(vu));
    memset(vv, 0, sizeof(vv));
    memset(cr, 0, sizeof(cr));
    memset(cg, 0, sizeof(cg));
    memset(cb, 0, sizeof(cb));
    memset(fx, 0, sizeof(fx));
    memset(fy, 0, sizeof(fy));
    memset(fz, 0, sizeof(fz));
    memset(rx, 0, sizeof(rx));
    memset(ry, 0, sizeof(ry));
    memset(rd, 0, sizeof(rd));
    memset(hx, 0, sizeof(hx));
    memset(hy, 0, sizeof(hy));
    memset(hz, 0, sizeof(hz));
    memset(omx, 0, sizeof(omx));
    memset(omy, 0, sizeof(omy));
    memset(have, 0, sizeof(have));
    memset(mhave, 0, sizeof(mhave));
    memset(xy_addr, 0, sizeof(xy_addr));
    cr[0] = (s32)(w[0] & 0xFFu);
    cg[0] = (s32)((w[0] >> 8) & 0xFFu);
    cb[0] = (s32)((w[0] >> 16) & 0xFFu);
    for (i = 0; i < nv; i++) {
        if (i > 0) {
            if (gouraud) {
                cr[i] = (s32)(w[idx] & 0xFFu);
                cg[i] = (s32)((w[idx] >> 8) & 0xFFu);
                cb[i] = (s32)((w[idx] >> 16) & 0xFFu);
                idx++;
            } else {
                cr[i] = cr[0]; cg[i] = cg[0]; cb[i] = cb[0];
            }
        }
        xy_addr[i] = &w[idx];
        vx[i] = sext11(w[idx]);
        vy[i] = sext11(w[idx] >> 16);
        idx++;
        if (tex) {
            u32 uv = w[idx++];
            vu[i] = (s32)(uv & 0xFFu);
            vv[i] = (s32)((uv >> 8) & 0xFFu);
            if (i == 0) clut = uv >> 16;
            else if (i == 1) tpage = uv >> 16;
        }
    }
    big0 = tri_too_big(vx[0], vy[0], vx[1], vy[1], vx[2], vy[2]);
    big1 = quad && tri_too_big(vx[1], vy[1], vx[2], vy[2], vx[3], vy[3]);
    for (i = 0; i < nv; i++) apply_offset(g, &vx[i], &vy[i]);

    base_uniforms(g, &u);
    u.semi = st->semi;
    restore_state = override != NULL;
    if (restore_state) saved_state = g->state;
    if (tex) {
        gpu_front_state_polygon_tpage(&g->state, tpage);
        u.abr = (g->state.draw_mode >> 5) & 3u;
        textured_uniforms(g, &u, clut, raw);
        u.dither = (!raw && ((g->state.draw_mode >> 9) & 1u) != 0) ? 1u : 0u;
    } else {
        u.dither = (gouraud && ((g->state.draw_mode >> 9) & 1u) != 0) ? 1u : 0u;
    }
    if (restore_state) g->state = saved_state;
    if (g->oom) return;
    if ((big0 || big1) && override == NULL && !(g->fix_flicker & PC_FLICKER_F1)) return;

    for (i = 0; i < nv; i++) {
        fx[i] = (double)vx[i];
        fy[i] = (double)vy[i];
        fz[i] = 1.0;
        rx[i] = fx[i];
        ry[i] = fy[i];
        rd[i] = 1.0;
        if (override != NULL) {
            double ox = (double)g->state.off_x;
            double oy = (double)g->state.off_y;
            double dz = override[i].depth < 0.0 ? 0.0 : override[i].depth > 1.0 ? 1.0 : override[i].depth;
            rx[i] = override[i].x + ox;
            ry[i] = override[i].y + oy;
            rd[i] = dz;
            fx[i] = rx[i];
            fy[i] = ry[i];
            fz[i] = dz;
            if (override[i].hw_valid) {
                hx[i] = override[i].hx + ox * override[i].hz;
                hy[i] = override[i].hy + oy * override[i].hz;
                hz[i] = override[i].hz;
            } else {
                hx[i] = rx[i] * dz;
                hy[i] = ry[i] * dz;
                hz[i] = dz;
            }
            have[i] = 1;
        } else if (g->precise_vertices) {
            PcGteVertexPos vp;

            g->r2_lookups++;
            if (pc_gte_vertex_lookup_raw(xy_addr[i], &vp)) {
                double ox = (double)g->state.off_x;
                double oy = (double)g->state.off_y;
                double jx = vp.x + (double)g->jitter_x;
                double jy = vp.y + (double)g->jitter_y;
                g->r2_hits++;
                fx[i] = precise_coord(jx, g->state.off_x);
                fy[i] = precise_coord(jy, g->state.off_y);
                fz[i] = vp.depth < 0.0 ? 0.0 : vp.depth > 1.0 ? 1.0 : vp.depth;
                rx[i] = jx + ox;
                ry[i] = jy + oy;
                rd[i] = fz[i];
                if (vp.hw_valid) {
                    double jxo = (double)g->jitter_x + ox;
                    double jyo = (double)g->jitter_y + oy;

                    hx[i] = vp.hx + jxo * vp.hz;
                    hy[i] = vp.hy + jyo * vp.hz;
                    hz[i] = vp.hz;
                } else {
                    hx[i] = rx[i] * rd[i];
                    hy[i] = ry[i] * rd[i];
                    hz[i] = rd[i];
                }
                have[i] = 1;
                if (g->temporal_inputs && vp.motion_object != NULL && vp.motion_source != NULL) {
                    double dmx = 0.0, dmy = 0.0;

                    if (pc_temporal_object_motion(vp.motion_object, vp.motion_source, vp.x, vp.y, vp.depth,
                                                  &dmx, &dmy)) {
                        omx[i] = dmx;
                        omy[i] = dmy;
                        mhave[i] = 1;
                    } else {
                        motion_miss = 1;
                    }
                }
            } else {
                g->r2_misses++;
            }
        }
        if (!have[i]) all_have = 0;
    }
    if (g->temporal_inputs) {
        int any_motion = 0, all_motion = 1;

        for (i = 0; i < nv; i++) {
            if (mhave[i]) any_motion = 1;
            else all_motion = 0;
        }
        if (any_motion && !all_motion) motion_miss = 1;   /* mixed keyed/fallback vertices stay reactive */
        if (override != NULL) {
            u.reactive = 0.5f;
        } else if (!g->temporal_inputs) {
            u.reactive = 0.0f;
        } else if (!all_have) {
            u.reactive = 1.0f;
        } else {
            u.reactive = pc_temporal_reactive_for(1, 0, st->semi, motion_miss);
            if (motion_miss && u.reactive < 1.0f) u.reactive = 1.0f;
        }
    }
    depth_test = (g->fix_flicker & PC_FLICKER_F2) && !st->semi && all_have;
    if (override != NULL) {
        needs_clip = 1;
    } else if (g->fix_flicker & PC_FLICKER_F1) {
        int saturated = 0, near = 0;
        for (i = 0; i < nv; i++) {
            if (have[i] && (rx[i] < -1024.0 || rx[i] > 1023.0 || ry[i] < -1024.0 || ry[i] > 1023.0)) saturated = 1;
            if (have[i] && rd[i] < PC_FLICKER_CLIP_NEAR) near = 1;
        }
        if (all_have && (big0 || big1 || saturated || near)) needs_clip = 1;
        if ((big0 || big1) && !needs_clip) return;
    }

    it = new_item(g, NC_DRAW);
    if (it == NULL) return;
    first_vertex = g->nverts;
    if (needs_clip) {
        static const u32 tris[2][3] = {{0, 1, 2}, {1, 2, 3}};
        u32 nt = quad ? 2u : 1u;
        u32 t;

        for (t = 0; t < nt; t++) {
            PcFlickerVertex tv[3];
            u32 k;
            for (k = 0; k < 3u; k++) {
                u32 vi = tris[t][k];
                tv[k].x = rx[vi];
                tv[k].y = ry[vi];
                tv[k].depth = rd[vi];
                tv[k].hx = hx[vi];
                tv[k].hy = hy[vi];
                tv[k].hz = hz[vi];
                tv[k].hw_valid = have[vi];
                tv[k].u = (double)vu[vi];
                tv[k].v = (double)vv[vi];
                tv[k].r = (float)cr[vi];
                tv[k].g = (float)cg[vi];
                tv[k].b = (float)cb[vi];
            }
            emitted += emit_clipped_tri(g, tv, depth_test);
        }
        g->flicker_f1_clipped += (uint64_t)emitted;
    } else if (quad) {
        LVtx p[4];
        for (i = 0; i < 4; i++) {
            p[i] = make_lvtx(ndc_x_coord(g, (float)fx[i]), ndc_y_coord(g, (float)fy[i]), (float)cr[i], (float)cg[i],
                             (float)cb[i], (float)vu[i], (float)vv[i]);
            p[i].z = (float)fz[i];
            p[i].motion[0] = (float)omx[i];
            p[i].motion[1] = (float)omy[i];
            p[i].has_motion = mhave[i] ? 1.0f : 0.0f;
            if (depth_test) {
                p[i].z -= (float)PC_FLICKER_DEPTH_BIAS;
                if (p[i].z < 0.0f) p[i].z = 0.0f;
            }
        }
        emit_quad(g, p[0], p[1], p[2], p[3]);
    } else {
        LVtx p[3];
        for (i = 0; i < 3; i++) {
            p[i] = make_lvtx(ndc_x_coord(g, (float)fx[i]), ndc_y_coord(g, (float)fy[i]), (float)cr[i], (float)cg[i],
                             (float)cb[i], (float)vu[i], (float)vv[i]);
            p[i].z = (float)fz[i];
            p[i].motion[0] = (float)omx[i];
            p[i].motion[1] = (float)omy[i];
            p[i].has_motion = mhave[i] ? 1.0f : 0.0f;
            if (depth_test) {
                p[i].z -= (float)PC_FLICKER_DEPTH_BIAS;
                if (p[i].z < 0.0f) p[i].z = 0.0f;
            }
        }
        emit_tri(g, p[0], p[1], p[2]);
    }
    if (g->nverts == first_vertex) {
        g->nitems--;
        return;
    }
    it = &g->items[g->nitems - 1];
    it->u = u;
    it->first_vertex = first_vertex;
    it->vertex_count = g->nverts - first_vertex;
    if (g->fix_flicker & PC_FLICKER_F2) {
        if (depth_test) {
            it->depth_mode = 2;
            g->flicker_f2_depth_tested++;
        } else {
            it->depth_mode = 1;
            g->flicker_f2_painter++;
        }
    }
    set_scissor(g, it);
    if (it->sw == 0 || it->sh == 0) {
        g->nverts = first_vertex;
        g->nitems--;
    }
}

static void emit_line_pixel(PcMetalGpu *g, s32 x, s32 y, s32 r, s32 gr, s32 b, const GpuUniforms *u,
                            u32 *first_vertex, u32 *vertex_count) {
    float nx0 = ndc_x_block(x), nx1 = ndc_x_block(x + 1);
    float ny0 = ndc_y_block(y), ny1 = ndc_y_block(y + 1);
    LVtx a = make_lvtx(nx0, ny0, (float)r, (float)gr, (float)b, 0.0f, 0.0f);
    LVtx bb = make_lvtx(nx1, ny0, (float)r, (float)gr, (float)b, 0.0f, 0.0f);
    LVtx c = make_lvtx(nx0, ny1, (float)r, (float)gr, (float)b, 0.0f, 0.0f);
    LVtx d = make_lvtx(nx1, ny1, (float)r, (float)gr, (float)b, 0.0f, 0.0f);

    (void)u;
    if (*vertex_count == 0) *first_vertex = g->nverts;
    emit_quad(g, a, bb, c, d);
    *vertex_count = g->nverts - *first_vertex;
}

static void raster_line(PcMetalGpu *g, s32 ax, s32 ay, s32 ar, s32 ag, s32 ab, s32 bx, s32 by, s32 br, s32 bg,
                        s32 bbcol, int gouraud, const GpuUniforms *u, u32 *first_vertex, u32 *vertex_count) {
    s32 lx = ax, ly = ay;
    s32 rx = bx, ry = by;
    s32 dx, dy, n, i;
    int major_x;

    if (ax > bx || (ax == bx && ay > by)) {
        lx = bx; ly = by;
        rx = ax; ry = ay;
    }
    dx = rx - lx;
    dy = ry - ly;
    n = imax(iabs(dx), iabs(dy));
    major_x = iabs(dx) >= iabs(dy);
    for (i = 0; i <= n; i++) {
        s32 x, y;
        s32 rr2 = ar, gg2 = ag, bb2 = ab;

        if (major_x) {
            s32 m = n > 0 ? (s32)(((int64_t)iabs(dy) * (2 * i + 1) + n - 1) / (2 * (int64_t)n)) : 0;
            x = lx + i;
            y = ly + (dy >= 0 ? m : -m);
        } else {
            s32 m = (s32)((2 * (int64_t)iabs(dx) * i + n - 1) / (2 * (int64_t)n));
            x = lx + (dx >= 0 ? m : -m);
            y = ly + (dy >= 0 ? i : -i);
        }
        if (gouraud && n > 0) {
            rr2 = ar + (s32)floor_div64((int64_t)(br - ar) * i, n);
            gg2 = ag + (s32)floor_div64((int64_t)(bg - ag) * i, n);
            bb2 = ab + (s32)floor_div64((int64_t)(bbcol - ab) * i, n);
        }
        emit_line_pixel(g, x, y, rr2, gg2, bb2, u, first_vertex, vertex_count);
    }
}

static void exec_line(PcMetalGpu *g, const GpuFrontStep *st) {
    const u32 *w = st->words;
    u32 nwords = st->nwords;
    int gouraud = st->gouraud, poly = st->polyline;
    u32 idx = 1, seg = 0;
    s32 vx[2], vy[2], cr[2], cg[2], cb[2];
    GpuUniforms u;
    NcItem *it;
    u32 first_vertex = g->nverts, vertex_count = 0;

    memset(vx, 0, sizeof(vx));
    memset(vy, 0, sizeof(vy));
    memset(cr, 0, sizeof(cr));
    memset(cg, 0, sizeof(cg));
    memset(cb, 0, sizeof(cb));
    base_uniforms(g, &u);
    u.semi = st->semi;
    u.dither = ((g->state.draw_mode >> 9) & 1u) != 0 ? 1u : 0u;
    u.reactive = 1.0f;   /* lines are 2D/HUD geometry */
    cr[0] = (s32)(w[0] & 0xFFu);
    cg[0] = (s32)((w[0] >> 8) & 0xFFu);
    cb[0] = (s32)((w[0] >> 16) & 0xFFu);
    vx[0] = sext11(w[idx]);
    vy[0] = sext11(w[idx] >> 16);
    idx++;
    for (;;) {
        u32 prev = seg & 1u, cur = (seg + 1u) & 1u;

        if (poly && seg >= 1 && idx < nwords && (w[idx] & 0xF000F000u) == 0x50005000u) break;
        if (idx >= nwords) break;
        if (gouraud) {
            cr[cur] = (s32)(w[idx] & 0xFFu);
            cg[cur] = (s32)((w[idx] >> 8) & 0xFFu);
            cb[cur] = (s32)((w[idx] >> 16) & 0xFFu);
            idx++;
        } else {
            cr[cur] = cr[prev]; cg[cur] = cg[prev]; cb[cur] = cb[prev];
        }
        vx[cur] = sext11(w[idx]);
        vy[cur] = sext11(w[idx] >> 16);
        idx++;
        if (!edge_too_big(vx[prev], vy[prev], vx[cur], vy[cur])) {
            s32 ax = vx[prev], ay = vy[prev], bx = vx[cur], by = vy[cur];
            apply_offset(g, &ax, &ay);
            apply_offset(g, &bx, &by);
            raster_line(g, ax, ay, cr[prev], cg[prev], cb[prev], bx, by, cr[cur], cg[cur], cb[cur], gouraud, &u,
                        &first_vertex, &vertex_count);
        }
        seg++;
        if (!poly) break;
    }
    if (vertex_count == 0) return;
    it = new_item(g, NC_DRAW);
    if (it == NULL) return;
    it->u = u;
    it->first_vertex = first_vertex;
    it->vertex_count = vertex_count;
    if (g->fix_flicker & PC_FLICKER_F2) {
        it->depth_mode = 1;
        g->flicker_f2_painter++;
    }
    set_scissor(g, it);
    if (it->sw == 0 || it->sh == 0) {
        g->nverts = first_vertex;
        g->nitems--;
    }
}

static void exec_rect(PcMetalGpu *g, const GpuFrontStep *st) {
    const u32 *w = st->words;
    u32 size = st->rect_size;
    int tex = st->textured;
    u32 wh = size == 0 ? w[2 + (u32)tex] : 0;
    u32 uv = tex ? w[2] : 0;
    s32 x = sext11(w[1]) + g->state.off_x;
    s32 y = sext11(w[1] >> 16) + g->state.off_y;
    s32 rw, rh;
    GpuUniforms u;
    NcItem *it;
    u32 first_vertex;
    LVtx p[4];
    s32 r = (s32)(w[0] & 0xFFu), gr = (s32)((w[0] >> 8) & 0xFFu), b = (s32)((w[0] >> 16) & 0xFFu);
    float u0 = 0, v0 = 0, u1 = 0, v1 = 0;

    switch (size) {
    case 1: rw = rh = 1; break;
    case 2: rw = rh = 8; break;
    case 3: rw = rh = 16; break;
    default:
        rw = (s32)(wh & 0x3FFu);
        rh = (s32)((wh >> 16) & 0x1FFu);
        break;
    }
    if (rw == 0 || rh == 0) return;
    base_uniforms(g, &u);
    u.semi = st->semi;
    u.dither = 0;
    u.reactive = 1.0f;   /* rectangles/sprites are 2D/HUD or VRAM content */
    if (tex) {
        int xflip = ((g->state.draw_mode >> 12) & 1u) != 0;
        int yflip = ((g->state.draw_mode >> 13) & 1u) != 0;
        textured_uniforms(g, &u, uv >> 16, (int)(st->code & 1u));
        u0 = (float)(uv & 0xFFu);
        v0 = (float)((uv >> 8) & 0xFFu);
        u1 = u0 + (xflip ? -(float)rw : (float)rw);
        v1 = v0 + (yflip ? -(float)rh : (float)rh);
        u.rect_mode = 1u;
        u.rect_x = x;
        u.rect_y = y;
        u.rect_u = (s32)(uv & 0xFFu);
        u.rect_v = (s32)((uv >> 8) & 0xFFu);
        u.rect_flip_x = (u32)xflip;
        u.rect_flip_y = (u32)yflip;
    }
    p[0] = make_lvtx(ndc_x_edge((double)x), ndc_y_edge((double)y), (float)r, (float)gr, (float)b, u0, v0);
    p[1] = make_lvtx(ndc_x_edge((double)(x + rw)), ndc_y_edge((double)y), (float)r, (float)gr, (float)b, u1, v0);
    p[2] = make_lvtx(ndc_x_edge((double)x), ndc_y_edge((double)(y + rh)), (float)r, (float)gr, (float)b, u0, v1);
    p[3] = make_lvtx(ndc_x_edge((double)(x + rw)), ndc_y_edge((double)(y + rh)), (float)r, (float)gr, (float)b, u1, v1);

    first_vertex = g->nverts;
    emit_quad(g, p[0], p[1], p[2], p[3]);
    it = new_item(g, NC_DRAW);
    if (it == NULL) return;
    it->u = u;
    it->first_vertex = first_vertex;
    it->vertex_count = g->nverts - first_vertex;
    if (g->fix_flicker & PC_FLICKER_F2) {
        it->depth_mode = 1;
        g->flicker_f2_painter++;
    }
    set_scissor(g, it);
    if (it->sw == 0 || it->sh == 0) {
        g->nverts = first_vertex;
        g->nitems--;
    }
}

static void exec_fill(PcMetalGpu *g, const GpuFrontStep *st) {
    u32 r = ((st->color & 0xFFu) >> 3);
    u32 gr = (((st->color >> 8) & 0xFFu) >> 3);
    u32 b = (((st->color >> 16) & 0xFFu) >> 3);
    u16 px = (u16)(r | (gr << 5) | (b << 10));
    u32 xx, yy;
    NcItem *it;

    for (yy = 0; yy < st->h; yy++) {
        for (xx = 0; xx < st->w; xx++) {
            *shadow_at(g, st->x + xx, st->y + yy) = px;
        }
    }
    it = new_item(g, NC_FILL);
    if (it == NULL) return;
    it->x = st->x; it->y = st->y; it->w = st->w; it->h = st->h;
    it->color = px;
}

static void shadow_put_copy(PcMetalGpu *g, u32 x, u32 y, u16 hw, u16 *out) {
    u16 *dst = shadow_at(g, x, y);
    u16 val;

    if (g->state.mask_check && (*dst & 0x8000u) != 0) {
        val = *dst;
    } else {
        val = (u16)(hw | (g->state.mask_set ? 0x8000u : 0u));
        *dst = val;
    }
    if (out != NULL) *out = val;
}

static void exec_copy(PcMetalGpu *g, const u32 *w) {
    u32 sx = w[1] & 0x3FFu, sy = (w[1] >> 16) & 0x1FFu;
    u32 dx = w[2] & 0x3FFu, dy = (w[2] >> 16) & 0x1FFu;
    u32 cw = (((w[3] & 0xFFFFu) - 1u) & 0x3FFu) + 1u;
    u32 ch = (((w[3] >> 16) - 1u) & 0x1FFu) + 1u;
    u32 xx, yy;
    NcItem *it;

    for (yy = 0; yy < ch; yy++) {
        for (xx = 0; xx < cw; xx++) {
            u16 src = *shadow_at(g, sx + xx, sy + yy);
            shadow_put_copy(g, dx + xx, dy + yy, src, NULL);
        }
    }
    if (g->oom) return;
    it = new_item(g, NC_UPLOAD);
    if (it == NULL) return;
    it->x = dx; it->y = dy; it->w = cw; it->h = ch;
    it->pixels = (u16 *)malloc((size_t)cw * ch * sizeof(u16));
    if (it->pixels == NULL) {
        g->oom = 1;
        g->nitems--;
        return;
    }
    it->pix_cap = cw * ch;
    for (yy = 0; yy < ch; yy++) {
        for (xx = 0; xx < cw; xx++) {
            it->pixels[it->npixels++] = *shadow_at(g, dx + xx, dy + yy);
        }
    }
}

static void exec_upload_header(PcMetalGpu *g, const GpuFrontStep *st) {
    NcItem *it;

    if (g->oom) return;
    it = new_item(g, NC_UPLOAD);
    if (it == NULL) return;
    it->x = st->x; it->y = st->y; it->w = st->w; it->h = st->h;
    it->pix_cap = st->w * st->h;
    it->pixels = (u16 *)malloc((size_t)it->pix_cap * sizeof(u16));
    if (it->pixels == NULL) {
        g->oom = 1;
        it->pix_cap = 0;
        g->pending_upload = -1;
        return;
    }
    g->pending_upload = (int)(g->nitems - 1);
}

static void exec_upload_data(PcMetalGpu *g, const GpuFrontStep *st) {
    NcItem *it;
    u32 i;

    if (g->pending_upload < 0 || g->pending_upload >= (int)g->nitems) return;
    it = &g->items[g->pending_upload];
    for (i = 0; i < st->nwords; i++) {
        u32 word = st->words[i];
        u32 half;
        for (half = 0; half < 2u; half++) {
            if (it->npixels >= it->pix_cap || it->npixels >= it->w * it->h) break;
            {
                u32 idx = it->npixels++;
                u16 hw = (u16)(word >> (16u * half));
                u16 final;
                shadow_put_copy(g, it->x + idx % it->w, it->y + idx / it->w, hw, &final);
                it->pixels[idx] = final;
            }
        }
    }
    if (it->npixels >= it->w * it->h) g->pending_upload = -1;
}

void pc_metal_gpu_gp0(PcMetalGpu *g, const u32 *words, u32 count) {
    u32 i = 0;

    if (g == NULL) return;
    while (i < count && !g->oom) {
        GpuFrontStep st;
        u32 used = gpu_front_step_gp0(&g->xfer, words + i, count - i, &st);

        if (used == 0) break;
        i += used;
        switch (st.kind) {
        case GPU_FRONT_GP0_OVERRUN:
            i = count;
            break;
        case GPU_FRONT_GP0_FILL:
            exec_fill(g, &st);
            break;
        case GPU_FRONT_GP0_POLYGON:
            exec_polygon(g, &st, NULL);
            break;
        case GPU_FRONT_GP0_LINE:
        case GPU_FRONT_GP0_POLYLINE:
            exec_line(g, &st);
            break;
        case GPU_FRONT_GP0_RECT:
            exec_rect(g, &st);
            break;
        case GPU_FRONT_GP0_COPY:
            exec_copy(g, st.words);
            break;
        case GPU_FRONT_GP0_UPLOAD:
            exec_upload_header(g, &st);
            break;
        case GPU_FRONT_GP0_UPLOAD_DATA:
            exec_upload_data(g, &st);
            break;
        case GPU_FRONT_GP0_READ:
        case GPU_FRONT_GP0_ENV:
            if (st.kind == GPU_FRONT_GP0_ENV) gpu_front_state_gp0_env(&g->state, st.words[0]);
            break;
        case GPU_FRONT_GP0_IRQ:
            g->state.irq = 1;
            break;
        default:
            break;
        }
    }
}

void pc_metal_gpu_gp1(PcMetalGpu *g, u32 word) {
    u32 cmd;

    if (g == NULL) return;
    cmd = (word >> 24) & 0x3Fu;
    if (cmd == 0x00u || cmd == 0x01u) {
        /* GP1(00h) reset and GP1(01h) clear the command buffer: cancel a pending A0h upload like gpu_soft does. */
        g->xfer.wr_active = 0;
        if (g->pending_upload >= 0 && g->pending_upload < (int)g->nitems) {
            g->items[g->pending_upload].npixels = 0;
        }
        g->pending_upload = -1;
    }
    gpu_front_state_gp1(&g->state, word);
}

void pc_metal_gpu_reset(PcMetalGpu *g) {
    u32 i;
    NcItem *it;

    if (g == NULL) return;
    for (i = 0; i < g->nitems; i++) {
        if (g->items[i].kind == NC_UPLOAD) free(g->items[i].pixels);
    }
    g->nitems = 0;
    g->nverts = 0;
    g->pending_upload = -1;
    g->oom = 0;
    g->depth_needs_clear = 1;
    g->r2_lookups = g->r2_hits = g->r2_misses = 0;
    g->flicker_f1_captures = g->flicker_f1_clipped = g->flicker_f1_dropped = 0;
    g->flicker_f2_depth_tested = g->flicker_f2_painter = 0;
    memset(&g->xfer, 0, sizeof(g->xfer));
    gpu_front_state_init(&g->state);
    if (g->shadow != NULL) memset(g->shadow, 0, (size_t)1024u * 512u * sizeof(u16));
    it = new_item(g, NC_CLEAR);
    if (it != NULL) {
        it->x = 0;
        it->y = 0;
        it->w = 1024;
        it->h = 512;
    }
}

/* ---- Metal setup -------------------------------------------------------------------------------------------- */

static id<MTLLibrary> load_library(PcMetalGpu *g, char *err, size_t err_size) {
    id<MTLLibrary> lib = nil;
    NSError *e = nil;
    char exe[4096];
    uint32_t size = sizeof(exe);

    if (_NSGetExecutablePath(exe, &size) == 0) {
        char *slash = strrchr(exe, '/');
        if (slash != NULL) {
            *slash = 0;
            {
                const char *names[] = {"/gpu.metallib", "/../Resources/gpu.metallib"};
                for (size_t i = 0; i < sizeof(names) / sizeof(names[0]) && lib == nil; i++) {
                    char path[4096];
                    snprintf(path, sizeof(path), "%s%s", exe, names[i]);
                    NSString *file = [NSString stringWithUTF8String:path];
                    if (file != nil && [[NSFileManager defaultManager] fileExistsAtPath:file]) {
                        lib = [g->device newLibraryWithURL:[NSURL fileURLWithPath:file] error:&e];
                    }
                }
            }
        }
    }
    if (lib == nil) {
        /* Same bundle lookup as the presenter's SDL_GetBasePath search, without requiring SDL headers here. */
        NSString *bundle = [[NSBundle mainBundle] bundlePath];
        if (bundle != nil) {
            for (size_t i = 0; i < 2 && lib == nil; i++) {
                NSString *path = [bundle stringByAppendingPathComponent:(i == 0 ? @"gpu.metallib"
                                                                                  : @"../Resources/gpu.metallib")];
                if ([[NSFileManager defaultManager] fileExistsAtPath:path]) {
                    lib = [g->device newLibraryWithURL:[NSURL fileURLWithPath:path] error:&e];
                }
            }
        }
    }
    if (lib == nil) {
        NSString *res = [[NSBundle mainBundle] resourcePath];
        if (res != nil) {
            NSString *path = [res stringByAppendingPathComponent:@"gpu.metallib"];
            if ([[NSFileManager defaultManager] fileExistsAtPath:path]) {
                lib = [g->device newLibraryWithURL:[NSURL fileURLWithPath:path] error:&e];
            }
        }
    }
    if (lib == nil) {
        e = nil;
        lib = [g->device newLibraryWithSource:[NSString stringWithUTF8String:kGpuShaderSource] options:nil error:&e];
    }
    if (lib == nil) {
        set_err(err, err_size, "cannot compile the Metal GPU shader: %s",
                e != nil ? [[e localizedDescription] UTF8String] : "unknown error");
    }
    return lib;
}

static id<MTLComputePipelineState> make_compute(id<MTLDevice> dev, id<MTLLibrary> lib, const char *name, char *err,
                                                size_t err_size) {
    id<MTLFunction> fn = [lib newFunctionWithName:[NSString stringWithUTF8String:name]];
    id<MTLComputePipelineState> pipe;
    NSError *e = nil;

    if (fn == nil) {
        set_err(err, err_size, "the Metal GPU shader has no function %s", name);
        return nil;
    }
    pipe = [dev newComputePipelineStateWithFunction:fn error:&e];
    [fn release];
    if (pipe == nil) {
        set_err(err, err_size, "cannot create the Metal compute pipeline %s: %s", name,
                e != nil ? [[e localizedDescription] UTF8String] : "unknown error");
    }
    return pipe;
}

static id<MTLRenderPipelineState> make_render(id<MTLDevice> dev, id<MTLLibrary> lib, const char *vsn, const char *fsn,
                                             int with_depth, int with_aux, char *err, size_t err_size) {
    id<MTLFunction> vs = [lib newFunctionWithName:[NSString stringWithUTF8String:vsn]];
    id<MTLFunction> fs = [lib newFunctionWithName:[NSString stringWithUTF8String:fsn]];
    id<MTLRenderPipelineState> pipe;
    NSError *e = nil;

    if (vs == nil || fs == nil) {
        set_err(err, err_size, "the Metal GPU shader is missing %s/%s", vsn, fsn);
        if (vs != nil) [vs release];
        if (fs != nil) [fs release];
        return nil;
    }
    {
        MTLRenderPipelineDescriptor *pd = [[MTLRenderPipelineDescriptor alloc] init];
        pd.vertexFunction = vs;
        pd.fragmentFunction = fs;
        pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        if (with_aux) pd.colorAttachments[1].pixelFormat = MTLPixelFormatRGBA16Float;
        if (with_depth) pd.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
        pipe = [dev newRenderPipelineStateWithDescriptor:pd error:&e];
        [pd release];
    }
    [vs release];
    [fs release];
    if (pipe == nil) {
        set_err(err, err_size, "cannot create the Metal render pipeline %s/%s: %s", vsn, fsn,
                e != nil ? [[e localizedDescription] UTF8String] : "unknown error");
    }
    return pipe;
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

static u32 metal_gpu_policy_bpp(const PcGpuDeviceInfo *info) {
#if TARGET_OS_IPHONE
    if (info != NULL && info->platform == PC_GPU_PLATFORM_IOS) return PC_GPU_R1_TEMPORAL_BPP;
#else
    (void)info;
#endif
    return PC_GPU_R1_TARGET_BPP;
}

static void fill_metal_device_info(id<MTLDevice> device, PcGpuDeviceInfo *info) {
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

static int create_vram_textures(PcMetalGpu *g) {
    @autoreleasepool {
        MTLTextureDescriptor *td;
        td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                width:gpu_front_scale_w(g->scale)
                                                               height:gpu_front_scale_h(g->scale)
                                                            mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        td.storageMode = MTLStorageModeShared;
        g->color_tex = [g->device newTextureWithDescriptor:td];
        td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                width:gpu_front_scale_w(g->scale)
                                                               height:gpu_front_scale_h(g->scale)
                                                            mipmapped:NO];
        td.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        td.storageMode = MTLStorageModeShared;
        g->raw_tex = [g->device newTextureWithDescriptor:td];
        td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                                width:gpu_front_scale_w(g->scale)
                                                               height:gpu_front_scale_h(g->scale)
                                                            mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
#if TARGET_OS_IPHONE
        /* iOS devices (and the simulator) reject MTLStorageModeShared for depth textures: the tile-based GPU
         * requires private storage. The depth readback path below blits to a shared buffer instead. */
        td.storageMode = MTLStorageModePrivate;
#else
        td.storageMode = MTLStorageModeShared;
#endif
        g->depth_tex = [g->device newTextureWithDescriptor:td];
        if (g->color_tex == nil || g->raw_tex == nil || g->depth_tex == nil) {
            if (g->color_tex != nil) { [g->color_tex release]; g->color_tex = nil; }
            if (g->raw_tex != nil) { [g->raw_tex release]; g->raw_tex = nil; }
            if (g->depth_tex != nil) { [g->depth_tex release]; g->depth_tex = nil; }
            return 0;
        }
    }
    return 1;
}

PcMetalGpu *pc_metal_gpu_create(int requested_scale, void *mtl_device, void *mtl_queue, char *err, size_t err_size) {
    PcMetalGpu *g = (PcMetalGpu *)calloc(1, sizeof(*g));
    id<MTLLibrary> lib = nil;
    PcGpuDeviceInfo dev_info;
    PcGpuScalePolicy policy;

    if (g == NULL) {
        set_err(err, err_size, "out of memory");
        return NULL;
    }
    g->pending_upload = -1;
    if (mtl_device != NULL && mtl_queue != NULL) {
        g->device = (id<MTLDevice>)mtl_device;
        g->queue = (id<MTLCommandQueue>)mtl_queue;
        [g->device retain];
        [g->queue retain];
    } else {
        @autoreleasepool {
            g->device = MTLCreateSystemDefaultDevice();
            if (g->device != nil) g->queue = [g->device newCommandQueue];
        }
    }
    if (g->device == nil || g->queue == nil) {
        set_err(err, err_size, "no Metal device or command queue");
        goto fail;
    }
#if TARGET_OS_SIMULATOR
    /* The iOS Simulator Metal backend rejects [[color(0)]] render-target reads at pipeline creation. Keep R1 for
     * physical devices and fall back to the software GPU with a clear, deterministic reason on Simulator. */
    set_err(err, err_size, "the iOS Simulator does not support Metal framebuffer fetch ([[color(0)]]); "
                           "R1 needs a physical iPhone/iPad");
    goto fail;
#endif
    @autoreleasepool {
        const char *name = [[g->device name] UTF8String];
        snprintf(g->device_name, sizeof(g->device_name), "%s", name != NULL ? name : "Metal device");
        fill_metal_device_info(g->device, &dev_info);
        {
            u32 bpp = metal_gpu_policy_bpp(&dev_info);
            pc_gpu_scale_policy(&dev_info, bpp, &policy);
            if (requested_scale <= 0) requested_scale = policy.default_scale;
        }
        g->requested_scale = requested_scale;
        g->scale = pc_gpu_scale_clamp_with_policy(requested_scale, &dev_info, metal_gpu_policy_bpp(&dev_info), &policy,
                                                  g->clamp_reason, sizeof(g->clamp_reason));
        g->policy_max_scale = policy.max_scale;
        g->default_scale = policy.default_scale;
        snprintf(g->policy_reason, sizeof(g->policy_reason), "%s", policy.reason);
        g->precise_vertices = 1;
        g->jitter_x = g->jitter_y = 0.0f;
        while (!create_vram_textures(g)) {
            if (g->scale > GPU_FRONT_SCALE_MIN) {
                g->scale--;
                snprintf(g->clamp_reason, sizeof(g->clamp_reason), "texture allocation failed; reduced to %dx", g->scale);
                continue;
            }
            set_err(err, err_size, "cannot create the %ux%u Metal VRAM textures", gpu_front_scale_w(g->scale),
                    gpu_front_scale_h(g->scale));
            goto fail;
        }
        lib = load_library(g, err, err_size);
        if (lib == nil) goto fail;
        g->fill_pipe = make_compute(g->device, lib, "pc_gpu_fill", err, err_size);
        g->upload_pipe = make_compute(g->device, lib, "pc_gpu_upload", err, err_size);
        g->clear_pipe = make_compute(g->device, lib, "pc_gpu_clear", err, err_size);
        g->aux_fill_pipe = make_compute(g->device, lib, "pc_gpu_aux_fill", err, err_size);
        g->aux_clear_pipe = make_compute(g->device, lib, "pc_gpu_aux_clear", err, err_size);
        if (g->fill_pipe == nil || g->upload_pipe == nil || g->clear_pipe == nil || g->aux_fill_pipe == nil ||
            g->aux_clear_pipe == nil) {
            [lib release];
            goto fail;
        }
        g->prim_pipe = make_render(g->device, lib, "pc_gpu_vertex", "pc_gpu_fragment", 1, 0, err, err_size);
        g->prim_pipe_aux = make_render(g->device, lib, "pc_gpu_vertex", "pc_gpu_fragment_aux", 1, 1, err, err_size);
        g->capture_pipe = make_render(g->device, lib, "pc_gpu_capture_vertex", "pc_gpu_capture_fragment", 0, 0, err,
                                      err_size);
        [lib release];
        if (g->prim_pipe == nil || g->prim_pipe_aux == nil || g->capture_pipe == nil) goto fail;
        {
            MTLDepthStencilDescriptor *dd = [[MTLDepthStencilDescriptor alloc] init];
            dd.depthCompareFunction = MTLCompareFunctionAlways;
            dd.depthWriteEnabled = YES;
            g->depth_state = [g->device newDepthStencilStateWithDescriptor:dd];
            dd.depthWriteEnabled = NO;
            g->depth_state_nowrite = [g->device newDepthStencilStateWithDescriptor:dd];
            dd.depthCompareFunction = MTLCompareFunctionLessEqual;
            dd.depthWriteEnabled = YES;
            g->depth_state_less = [g->device newDepthStencilStateWithDescriptor:dd];
            [dd release];
            if (g->depth_state == nil || g->depth_state_nowrite == nil || g->depth_state_less == nil) {
                set_err(err, err_size, "cannot create the Metal GPU depth state");
                goto fail;
            }
        }
        {
            MTLSamplerDescriptor *sd = [[MTLSamplerDescriptor alloc] init];
            sd.minFilter = MTLSamplerMinMagFilterNearest;
            sd.magFilter = MTLSamplerMinMagFilterNearest;
            sd.mipFilter = MTLSamplerMipFilterNotMipmapped;
            sd.sAddressMode = MTLSamplerAddressModeClampToEdge;
            sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
            g->nearest_sampler = [g->device newSamplerStateWithDescriptor:sd];
            sd.minFilter = MTLSamplerMinMagFilterLinear;
            sd.magFilter = MTLSamplerMinMagFilterLinear;
            g->linear_sampler = [g->device newSamplerStateWithDescriptor:sd];
            [sd release];
            if (g->nearest_sampler == nil || g->linear_sampler == nil) {
                set_err(err, err_size, "cannot create the Metal GPU sampler states");
                goto fail;
            }
        }
    }
    g->shadow = (u16 *)calloc((size_t)1024u * 512u, sizeof(u16));
    if (g->shadow == NULL) {
        set_err(err, err_size, "out of memory for the 1 MiB VRAM shadow");
        goto fail;
    }
    pc_metal_gpu_reset(g);
    if (g->oom) {
        set_err(err, err_size, "out of memory");
        goto fail;
    }
    return g;

fail:
    pc_metal_gpu_close(g);
    return NULL;
}

void pc_metal_gpu_info(const PcMetalGpu *g, PcMetalGpuInfo *out) {
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    if (g == NULL) return;
    out->requested_scale = g->requested_scale;
    out->scale = g->scale;
    out->policy_max_scale = g->policy_max_scale;
    out->default_scale = g->default_scale;
    snprintf(out->device_name, sizeof(out->device_name), "%s", g->device_name);
    snprintf(out->clamp_reason, sizeof(out->clamp_reason), "%s", g->clamp_reason);
    snprintf(out->policy_reason, sizeof(out->policy_reason), "%s", g->policy_reason);
}

void *pc_metal_gpu_color_texture(PcMetalGpu *g) {
    return g != NULL ? (void *)g->color_tex : NULL;
}

void *pc_metal_gpu_raw_texture(PcMetalGpu *g) {
    return g != NULL ? (void *)g->raw_tex : NULL;
}
void *pc_metal_gpu_depth_texture(PcMetalGpu *g) {
    return g != NULL ? (void *)g->depth_tex : NULL;
}

void *pc_metal_gpu_aux_texture(PcMetalGpu *g) {
    return g != NULL ? (void *)g->aux_tex : NULL;
}

static id<MTLTexture> create_aux_texture(PcMetalGpu *g) {
    id<MTLTexture> tex = nil;

    @autoreleasepool {
        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                                                     width:gpu_front_scale_w(g->scale)
                                                                                    height:gpu_front_scale_h(g->scale)
                                                                                 mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        td.storageMode = MTLStorageModeShared;
        tex = [g->device newTextureWithDescriptor:td];
    }
    return tex;
}

static void release_vram_textures(PcMetalGpu *g) {
    if (g->color_tex != nil) { [g->color_tex release]; g->color_tex = nil; }
    if (g->raw_tex != nil) { [g->raw_tex release]; g->raw_tex = nil; }
    if (g->depth_tex != nil) { [g->depth_tex release]; g->depth_tex = nil; }
    if (g->aux_tex != nil) { [g->aux_tex release]; g->aux_tex = nil; }
}

int pc_metal_gpu_set_temporal_inputs(PcMetalGpu *g, int enabled) {
    int reduced = 0;

    if (g == NULL) return -1;
    if (!enabled) {
        if (g->aux_tex != nil) {
            [g->aux_tex release];
            g->aux_tex = nil;
        }
        g->temporal_inputs = 0;
        return 0;
    }
    if (g->temporal_inputs && g->aux_tex != nil) return 0;
    @autoreleasepool {
        for (;;) {
            if (g->aux_tex == nil) g->aux_tex = create_aux_texture(g);
            if (g->aux_tex != nil) {
                if (reduced)
                    snprintf(g->clamp_reason, sizeof(g->clamp_reason),
                             "temporal aux allocation failed; reduced to %dx", g->scale);
                g->temporal_inputs = 1;
                return 0;
            }
            if (g->scale <= GPU_FRONT_SCALE_MIN) break;
            /* Startup allocation retry: finish queued work, drop the old targets and retry color/raw/depth+aux at
             * the next lower scale so R2 depth and the MetalFX Temporal aux texture stay inside the memory budget. */
            {
                int old_scale = g->scale;

                (void)pc_metal_gpu_flush(g, 1, NULL, 0);
                release_vram_textures(g);
                g->scale--;
                reduced = 1;
                if (!create_vram_textures(g)) {
                    g->scale = old_scale;
                    if (create_vram_textures(g)) g->depth_needs_clear = 1;
                    g->temporal_inputs = 0;
                    snprintf(g->clamp_reason, sizeof(g->clamp_reason),
                             "temporal aux allocation failed; keeping %dx", g->scale);
                    return -1;
                }
                g->depth_needs_clear = 1;
            }
        }
    }
    g->temporal_inputs = 0;
    snprintf(g->clamp_reason, sizeof(g->clamp_reason), "temporal aux allocation failed at %dx", g->scale);
    return -1;
}

int pc_metal_gpu_get_temporal_inputs(const PcMetalGpu *g) {
    return g != NULL ? g->temporal_inputs : 0;
}

uint64_t pc_metal_gpu_frame_serial(const PcMetalGpu *g) {
    return g != NULL ? g->frame_serial : 0u;
}

void pc_metal_gpu_display_area(const PcMetalGpu *g, PcDisplayArea *out) {
    static const u16 widths[4] = {256, 320, 512, 640};
    const GpuFrontState *s;

    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    if (g == NULL) return;
    s = &g->state;
    out->x = s->start_x;
    out->y = s->start_y;
    out->w = (s->mode & 0x40u) != 0 ? 368 : widths[s->mode & 3u];
    out->h = (s->mode & 0x24u) == 0x24u ? 480 : 240;
    out->depth24 = (s->mode >> 4) & 1u;
    out->blank = s->display_off;
}

const u16 *pc_metal_gpu_shadow(const PcMetalGpu *g) {
    return g != NULL ? g->shadow : NULL;
}

u32 pc_metal_gpu_shadow_hash(const PcMetalGpu *g) {
    u32 h = 2166136261u, i;

    if (g == NULL || g->shadow == NULL) return 0;
    for (i = 0; i < 1024u * 512u; i++) {
        h = (h ^ (g->shadow[i] & 0xFFu)) * 16777619u;
        h = (h ^ (u32)(g->shadow[i] >> 8)) * 16777619u;
    }
    return h;
}

void pc_metal_gpu_set_precise_vertices(PcMetalGpu *g, int enabled) {
    if (g != NULL) {
        g->precise_vertices = enabled != 0;
        if (!enabled) g->fix_flicker = PC_FLICKER_OFF;   /* safe fallback: no R2 depth/vectors -> no flicker fixes */
    }
}

int pc_metal_gpu_get_precise_vertices(const PcMetalGpu *g) {
    return g != NULL ? g->precise_vertices : 0;
}

void pc_metal_gpu_set_fix_flicker(PcMetalGpu *g, u32 mode) {
    if (g != NULL) {
        g->fix_flicker_requested = mode & PC_FLICKER_ON;
        g->fix_flicker = g->precise_vertices ? (mode & PC_FLICKER_ON) : PC_FLICKER_OFF;
    }
}

u32 pc_metal_gpu_get_fix_flicker(const PcMetalGpu *g) {
    return g != NULL ? g->fix_flicker : PC_FLICKER_OFF;
}

void pc_metal_gpu_flicker_stats(const PcMetalGpu *g, PcMetalGpuFlickerStats *out) {
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    if (g == NULL) return;
    out->effective = g->fix_flicker;
    out->requested = g->fix_flicker_requested;
    out->f1_captures = g->flicker_f1_captures;
    out->f1_clipped = g->flicker_f1_clipped;
    out->f1_dropped = g->flicker_f1_dropped;
    out->f2_depth_tested = g->flicker_f2_depth_tested;
    out->f2_painter = g->flicker_f2_painter;
}

void pc_metal_gpu_ot_end(PcMetalGpu *g) {
    u32 i, n;

    if (g == NULL) {
        pc_flicker_clear_captures();
        return;
    }
    n = pc_flicker_capture_count();
    if (!(g->fix_flicker & PC_FLICKER_F1)) {
        g->flicker_f1_dropped += (uint64_t)n;
        pc_flicker_clear_captures();
        return;
    }
    for (i = 0; i < n; i++) {
        const PcFlickerCapture *cap = pc_flicker_capture_at(i);
        GpuFrontXfer x;
        GpuFrontStep st;
        u32 used;

        if (cap == NULL) continue;
        memset(&x, 0, sizeof(x));
        used = gpu_front_step_gp0(&x, cap->words, cap->nwords, &st);
        if (used == 0 || used != cap->nwords || st.kind != GPU_FRONT_GP0_POLYGON || cap->nverts < 3u ||
            cap->nverts < (st.quad ? 4u : 3u)) {
            g->flicker_f1_dropped++;
            continue;
        }
        g->flicker_f1_captures++;
        exec_polygon(g, &st, cap->verts);
        if (g->oom) break;
    }
    pc_flicker_clear_captures();
}

void pc_metal_gpu_set_jitter(PcMetalGpu *g, float jx, float jy) {
    if (g != NULL) {
        g->jitter_x = jx;
        g->jitter_y = jy;
    }
}

void pc_metal_gpu_get_jitter(const PcMetalGpu *g, float *jx, float *jy) {
    if (jx != NULL) *jx = g != NULL ? g->jitter_x : 0.0f;
    if (jy != NULL) *jy = g != NULL ? g->jitter_y : 0.0f;
}

void pc_metal_gpu_r2_stats(const PcMetalGpu *g, PcMetalGpuR2Stats *out) {
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    if (g == NULL) return;
    out->precise_vertices = g->precise_vertices;
    out->jitter_x = g->jitter_x;
    out->jitter_y = g->jitter_y;
    out->lookups = g->r2_lookups;
    out->hits = g->r2_hits;
    out->misses = g->r2_misses;
    out->depth_width = gpu_front_scale_w(g->scale);
    out->depth_height = gpu_front_scale_h(g->scale);
}

/* ---- encoding ----------------------------------------------------------------------------------------------- */

static void dispatch_2d(id<MTLComputeCommandEncoder> enc, u32 w, u32 h) {
    const NSUInteger tw = 16, th = 16;
    MTLSize group = MTLSizeMake(tw, th, 1);
    MTLSize groups = MTLSizeMake((w + tw - 1) / tw, (h + th - 1) / th, 1);

    [enc dispatchThreadgroups:groups threadsPerThreadgroup:group];
}

int pc_metal_gpu_flush(PcMetalGpu *g, int wait_completed, char *err, size_t err_size) {
    id<MTLCommandBuffer> cmd;
    id<MTLRenderCommandEncoder> renc = nil;
    id<MTLBuffer> vbuf = nil;
    u32 i;
    int scale;

    if (g == NULL) {
        set_err(err, err_size, "no Metal GPU renderer");
        return -1;
    }
    if (g->oom) {
        set_err(err, err_size, "out of memory");
        g->oom = 0;
        pc_metal_gpu_reset(g);
        return -1;
    }
    if (g->nitems == 0) return 0;
    if (g->fix_flicker & PC_FLICKER_F2) g->depth_needs_clear = 1;   /* F2 depth test is per frame */
    scale = g->scale;
    @autoreleasepool {
        cmd = [g->queue commandBuffer];
        if (cmd == nil) {
            set_err(err, err_size, "cannot create a Metal command buffer");
            return -1;
        }
        if (g->nverts != 0) {
            vbuf = [g->device newBufferWithBytes:g->verts
                                          length:(NSUInteger)g->nverts * sizeof(GpuVertex)
                                         options:MTLResourceOptions(MTLResourceStorageModeShared)];
            if (vbuf == nil) {
                set_err(err, err_size, "cannot create the Metal vertex buffer");
                return -1;
            }
        }
        for (i = 0; i < g->nitems; i++) {
            NcItem *it = &g->items[i];
            if (it->kind == NC_DRAW) {
                if (it->sw == 0 || it->sh == 0 || it->vertex_count == 0) continue;
                if (renc == nil) {
                    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];

                    pass.colorAttachments[0].texture = g->color_tex;
                    pass.colorAttachments[0].loadAction = MTLLoadActionLoad;
                    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
                    if (g->temporal_inputs && g->aux_tex != nil) {
                        pass.colorAttachments[1].texture = g->aux_tex;
                        pass.colorAttachments[1].loadAction = MTLLoadActionLoad;
                        pass.colorAttachments[1].storeAction = MTLStoreActionStore;
                    }
                    pass.depthAttachment.texture = g->depth_tex;
                    if (g->depth_needs_clear) {
                        pass.depthAttachment.loadAction = MTLLoadActionClear;
                        pass.depthAttachment.clearDepth = 1.0;
                        g->depth_needs_clear = 0;
                    } else {
                        pass.depthAttachment.loadAction = MTLLoadActionLoad;
                    }
                    pass.depthAttachment.storeAction = MTLStoreActionStore;
                    renc = [cmd renderCommandEncoderWithDescriptor:pass];
                    if (renc == nil) {
                        set_err(err, err_size, "cannot encode the Metal GPU render pass");
                        if (vbuf != nil) [vbuf release];
                        return -1;
                    }
                    [renc setRenderPipelineState:(g->temporal_inputs && g->aux_tex != nil) ? g->prim_pipe_aux
                                                                                            : g->prim_pipe];
                    [renc setDepthStencilState:g->depth_state];
                    [renc setFragmentTexture:g->raw_tex atIndex:0];
                }
                if (g->fix_flicker & PC_FLICKER_F2) {
                    if (it->depth_mode == 2) [renc setDepthStencilState:g->depth_state_less];
                    else if (it->depth_mode == 1) [renc setDepthStencilState:g->depth_state_nowrite];
                    else [renc setDepthStencilState:g->depth_state];
                } else {
                    [renc setDepthStencilState:g->depth_state];
                }
                [renc setVertexBuffer:vbuf offset:(NSUInteger)it->first_vertex * sizeof(GpuVertex) atIndex:0];
                [renc setFragmentBytes:&it->u length:sizeof(it->u) atIndex:1];
                {
                    MTLScissorRect sr = {(NSUInteger)it->sx, (NSUInteger)it->sy, (NSUInteger)it->sw,
                                         (NSUInteger)it->sh};
                    [renc setScissorRect:sr];
                }
                [renc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:it->vertex_count];
            } else {
                id<MTLComputeCommandEncoder> cenc;
                id<MTLBuffer> srcbuf = nil;

                if (renc != nil) {
                    [renc endEncoding];
                    renc = nil;
                }
                cenc = [cmd computeCommandEncoder];
                if (cenc == nil) {
                    set_err(err, err_size, "cannot encode the Metal GPU compute pass");
                    if (vbuf != nil) [vbuf release];
                    return -1;
                }
                [cenc setTexture:g->color_tex atIndex:0];
                [cenc setTexture:g->raw_tex atIndex:1];
                if (it->kind == NC_FILL) {
                    FillParams p;

                    p.scale = (u32)scale;
                    p.x = it->x;
                    p.y = it->y;
                    p.w = it->w;
                    p.h = it->h;
                    p.color = it->color;
                    [cenc setComputePipelineState:g->fill_pipe];
                    [cenc setBytes:&p length:sizeof(p) atIndex:0];
                    dispatch_2d(cenc, it->w * (u32)scale, it->h * (u32)scale);
                    if (g->temporal_inputs && g->aux_tex != nil) {
                        [cenc setTexture:g->aux_tex atIndex:0];
                        [cenc setComputePipelineState:g->aux_fill_pipe];
                        [cenc setBytes:&p length:sizeof(p) atIndex:0];
                        dispatch_2d(cenc, it->w * (u32)scale, it->h * (u32)scale);
                    }
                } else if (it->kind == NC_UPLOAD) {
                    UploadParams p;

                    if (it->npixels == 0) {
                        [cenc endEncoding];
                        continue;
                    }
                    srcbuf = [g->device newBufferWithBytes:it->pixels
                                                    length:(NSUInteger)it->npixels * sizeof(u16)
                                                   options:MTLResourceOptions(MTLResourceStorageModeShared)];
                    if (srcbuf == nil) {
                        [cenc endEncoding];
                        set_err(err, err_size, "cannot create the Metal upload buffer");
                        if (vbuf != nil) [vbuf release];
                        return -1;
                    }
                    p.scale = (u32)scale;
                    p.x = it->x;
                    p.y = it->y;
                    p.w = it->w;
                    p.h = it->h;
                    p.npixels = it->npixels;
                    [cenc setComputePipelineState:g->upload_pipe];
                    [cenc setBytes:&p length:sizeof(p) atIndex:0];
                    [cenc setBuffer:srcbuf offset:0 atIndex:1];
                    dispatch_2d(cenc, it->w * (u32)scale, it->h * (u32)scale);
                    if (g->temporal_inputs && g->aux_tex != nil) {
                        [cenc setTexture:g->aux_tex atIndex:0];
                        [cenc setComputePipelineState:g->aux_fill_pipe];
                        [cenc setBytes:&p length:sizeof(p) atIndex:0];
                        dispatch_2d(cenc, it->w * (u32)scale, it->h * (u32)scale);
                    }
                    [srcbuf release];
                } else if (it->kind == NC_CLEAR) {
                    ClearParams p;

                    p.scale = (u32)scale;
                    p.w = it->w;
                    p.h = it->h;
                    [cenc setComputePipelineState:g->clear_pipe];
                    [cenc setBytes:&p length:sizeof(p) atIndex:0];
                    dispatch_2d(cenc, it->w * (u32)scale, it->h * (u32)scale);
                    if (g->temporal_inputs && g->aux_tex != nil) {
                        [cenc setTexture:g->aux_tex atIndex:0];
                        [cenc setComputePipelineState:g->aux_clear_pipe];
                        [cenc setBytes:&p length:sizeof(p) atIndex:0];
                        dispatch_2d(cenc, it->w * (u32)scale, it->h * (u32)scale);
                    }
                }
                [cenc endEncoding];
            }
        }
        if (renc != nil) [renc endEncoding];
        if (g->depth_needs_clear) {
            MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
            id<MTLRenderCommandEncoder> enc;

            pass.depthAttachment.texture = g->depth_tex;
            pass.depthAttachment.loadAction = MTLLoadActionClear;
            pass.depthAttachment.clearDepth = 1.0;
            pass.depthAttachment.storeAction = MTLStoreActionStore;
            enc = [cmd renderCommandEncoderWithDescriptor:pass];
            if (enc == nil) {
                set_err(err, err_size, "cannot encode the Metal depth clear pass");
                if (vbuf != nil) [vbuf release];
                return -1;
            }
            [enc endEncoding];
            g->depth_needs_clear = 0;
        }
        [cmd commit];
        if (wait_completed) {
            [cmd waitUntilCompleted];
        } else {
            [cmd waitUntilScheduled];
        }
        if ([cmd status] == MTLCommandBufferStatusError) {
            NSError *e = [cmd error];
            set_err(err, err_size, "Metal GPU command failed: %s",
                    e != nil ? [[e localizedDescription] UTF8String] : "unknown error");
            if (vbuf != nil) [vbuf release];
            for (i = 0; i < g->nitems; i++) {
                if (g->items[i].kind == NC_UPLOAD) free(g->items[i].pixels);
            }
            g->nitems = 0;
            g->nverts = 0;
            g->pending_upload = -1;
            return -1;
        }
        if (vbuf != nil) [vbuf release];
    }
    for (i = 0; i < g->nitems; i++) {
        if (g->items[i].kind == NC_UPLOAD) free(g->items[i].pixels);
    }
    g->nitems = 0;
    g->nverts = 0;
    g->pending_upload = -1;
    g->frame_serial++;
    return 0;
}

int pc_metal_gpu_capture_depth(PcMetalGpu *g, float *out, size_t out_count, char *err, size_t err_size) {
    u32 w, h;
    size_t n;

    if (g == NULL || out == NULL) {
        set_err(err, err_size, "bad depth capture arguments");
        return -1;
    }
    w = gpu_front_scale_w(g->scale);
    h = gpu_front_scale_h(g->scale);
    n = (size_t)w * (size_t)h;
    if (out_count < n) {
        set_err(err, err_size, "depth capture buffer too small");
        return -1;
    }
    if (pc_metal_gpu_flush(g, 1, err, err_size) != 0) return -1;
    @autoreleasepool {
        id<MTLCommandBuffer> barrier = [g->queue commandBuffer];

        if (barrier == nil) {
            set_err(err, err_size, "cannot create a Metal command buffer");
            return -1;
        }
        [barrier commit];
        [barrier waitUntilCompleted];
        if (g->depth_tex.storageMode == MTLStorageModeShared) {
            [g->depth_tex getBytes:out
                       bytesPerRow:(NSUInteger)w * sizeof(float)
                        fromRegion:MTLRegionMake2D(0, 0, w, h)
                       mipmapLevel:0];
        } else {
            NSUInteger row = (NSUInteger)w * sizeof(float);
            NSUInteger stride = (row + 255u) & ~(NSUInteger)255u;
            id<MTLBuffer> staging = [g->device newBufferWithLength:stride * (NSUInteger)h
                                                          options:MTLResourceStorageModeShared];
            id<MTLCommandBuffer> copy_cmd;
            id<MTLBlitCommandEncoder> blit;
            NSUInteger y;

            if (staging == nil) {
                set_err(err, err_size, "cannot create the Metal depth readback buffer");
                return -1;
            }
            copy_cmd = [g->queue commandBuffer];
            blit = [copy_cmd blitCommandEncoder];
            [blit copyFromTexture:g->depth_tex
                      sourceSlice:0
                      sourceLevel:0
                     sourceOrigin:MTLOriginMake(0, 0, 0)
                       sourceSize:MTLSizeMake(w, h, 1)
                         toBuffer:staging
                destinationOffset:0
           destinationBytesPerRow:stride
         destinationBytesPerImage:stride * (NSUInteger)h];
            [blit endEncoding];
            [copy_cmd commit];
            [copy_cmd waitUntilCompleted];
            for (y = 0; y < h; y++) {
                memcpy((u8 *)out + y * row, (const u8 *)staging.contents + y * stride, row);
            }
            [staging release];
        }
    }
    return 0;
}

static float half_to_float(u16 h) {
    u32 sign = (h >> 15) & 1u, exp = (h >> 10) & 0x1Fu, frac = h & 0x3FFu;
    float v;

    if (exp == 0u) {
        v = (float)frac / 1024.0f * (float)(1.0 / 16384.0);
        return sign ? -v : v;
    }
    if (exp == 31u) return sign ? -INFINITY : (frac ? NAN : INFINITY);
    v = ldexpf(1.0f + (float)frac / 1024.0f, (int)exp - 15);
    return sign ? -v : v;
}

int pc_metal_gpu_capture_aux(PcMetalGpu *g, float *out, size_t out_count, char *err, size_t err_size) {
    u32 w, h;
    size_t n, i;
    u16 *raw = NULL;

    if (g == NULL || out == NULL) {
        set_err(err, err_size, "bad auxiliary capture arguments");
        return -1;
    }
    if (g->aux_tex == nil || !g->temporal_inputs) {
        set_err(err, err_size, "temporal inputs are not enabled");
        return -1;
    }
    w = gpu_front_scale_w(g->scale);
    h = gpu_front_scale_h(g->scale);
    n = (size_t)w * (size_t)h * 4u;
    if (out_count < n) {
        set_err(err, err_size, "auxiliary capture buffer too small");
        return -1;
    }
    if (pc_metal_gpu_flush(g, 1, err, err_size) != 0) return -1;
    raw = (u16 *)malloc(n * sizeof(u16));
    if (raw == NULL) {
        set_err(err, err_size, "out of memory");
        return -1;
    }
    @autoreleasepool {
        id<MTLCommandBuffer> barrier = [g->queue commandBuffer];

        if (barrier == nil) {
            free(raw);
            set_err(err, err_size, "cannot create a Metal command buffer");
            return -1;
        }
        [barrier commit];
        [barrier waitUntilCompleted];
        [g->aux_tex getBytes:raw
                bytesPerRow:(NSUInteger)w * 4u * sizeof(u16)
                 fromRegion:MTLRegionMake2D(0, 0, w, h)
                mipmapLevel:0];
    }
    for (i = 0; i < n; i++) out[i] = half_to_float(raw[i]);
    free(raw);
    return 0;
}

int pc_metal_gpu_capture_display(PcMetalGpu *g, u32 out_w, u32 out_h, int filter_linear, u8 *rgb, size_t rgb_size,
                                 char *err, size_t err_size) {
    PcDisplayArea area;
    id<MTLTexture> target = nil;
    int rc = -1;

    if (g == NULL || rgb == NULL || out_w == 0 || out_h == 0) {
        set_err(err, err_size, "bad capture arguments");
        return -1;
    }
    if (rgb_size < (size_t)out_w * out_h * 3u) {
        set_err(err, err_size, "capture buffer too small");
        return -1;
    }
    if (pc_metal_gpu_flush(g, 1, err, err_size) != 0) return -1;
    pc_metal_gpu_display_area(g, &area);
    @autoreleasepool {
        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                      width:out_w
                                                                                     height:out_h
                                                                                  mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        td.storageMode = MTLStorageModeShared;
        target = [g->device newTextureWithDescriptor:td];
        if (target == nil) {
            set_err(err, err_size, "cannot create the Metal capture target");
            return -1;
        }
        {
            id<MTLCommandBuffer> cmd = [g->queue commandBuffer];
            MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
            id<MTLRenderCommandEncoder> enc;
            CaptureParams p;

            if (cmd == nil) {
                set_err(err, err_size, "cannot create a Metal command buffer");
                goto done;
            }
            pass.colorAttachments[0].texture = target;
            pass.colorAttachments[0].loadAction = MTLLoadActionClear;
            pass.colorAttachments[0].storeAction = MTLStoreActionStore;
            pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
            enc = [cmd renderCommandEncoderWithDescriptor:pass];
            if (enc == nil) {
                set_err(err, err_size, "cannot encode the Metal capture pass");
                goto done;
            }
            memset(&p, 0, sizeof(p));
            p.uv0_x = (float)area.x / 1024.0f;
            p.uv0_y = (float)area.y / 512.0f;
            p.uv1_x = (float)area.w / 1024.0f;
            p.uv1_y = (float)area.h / 512.0f;
            p.start_x = area.x;
            p.start_y = area.y;
            p.area_w = area.w;
            p.area_h = area.h;
            p.blank = area.blank ? 1u : 0u;
            p.depth24 = area.depth24 ? 1u : 0u;
            [enc setRenderPipelineState:g->capture_pipe];
            [enc setFragmentBytes:&p length:sizeof(p) atIndex:0];
            [enc setFragmentTexture:g->color_tex atIndex:0];
            [enc setFragmentTexture:g->raw_tex atIndex:1];
            [enc setFragmentSamplerState:(filter_linear ? g->linear_sampler : g->nearest_sampler) atIndex:0];
            [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [enc endEncoding];
            [cmd commit];
            [cmd waitUntilCompleted];
            if ([cmd status] == MTLCommandBufferStatusError) {
                NSError *e = [cmd error];
                set_err(err, err_size, "Metal capture failed: %s",
                        e != nil ? [[e localizedDescription] UTF8String] : "unknown error");
                goto done;
            }
        }
        {
            u8 *rgba = (u8 *)malloc((size_t)out_w * out_h * 4u);
            size_t i, n = (size_t)out_w * out_h;

            if (rgba == NULL) {
                set_err(err, err_size, "out of memory");
                goto done;
            }
            [target getBytes:rgba
                 bytesPerRow:(NSUInteger)out_w * 4u
                  fromRegion:MTLRegionMake2D(0, 0, out_w, out_h)
                 mipmapLevel:0];
            for (i = 0; i < n; i++) {
                rgb[i * 3u + 0] = rgba[i * 4u + 0];
                rgb[i * 3u + 1] = rgba[i * 4u + 1];
                rgb[i * 3u + 2] = rgba[i * 4u + 2];
            }
            free(rgba);
            rc = 0;
        }
done:
        [target release];
    }
    return rc;
}

void pc_metal_gpu_close(PcMetalGpu *g) {
    u32 i;

    if (g == NULL) return;
    if (g->device != nil && g->queue != nil) {
        @autoreleasepool {
            /* best effort: finish any queued work before releasing shared textures */
            pc_metal_gpu_flush(g, 1, NULL, 0);
        }
    }
    for (i = 0; i < g->nitems; i++) {
        if (g->items[i].kind == NC_UPLOAD) free(g->items[i].pixels);
    }
    free(g->items);
    free(g->verts);
    free(g->shadow);
    @autoreleasepool {
        if (g->color_tex != nil) [g->color_tex release];
        if (g->raw_tex != nil) [g->raw_tex release];
        if (g->depth_tex != nil) [g->depth_tex release];
        if (g->aux_tex != nil) [g->aux_tex release];
        if (g->depth_state != nil) [g->depth_state release];
        if (g->depth_state_nowrite != nil) [g->depth_state_nowrite release];
        if (g->depth_state_less != nil) [g->depth_state_less release];
        if (g->fill_pipe != nil) [g->fill_pipe release];
        if (g->upload_pipe != nil) [g->upload_pipe release];
        if (g->clear_pipe != nil) [g->clear_pipe release];
        if (g->aux_fill_pipe != nil) [g->aux_fill_pipe release];
        if (g->aux_clear_pipe != nil) [g->aux_clear_pipe release];
        if (g->prim_pipe != nil) [g->prim_pipe release];
        if (g->prim_pipe_aux != nil) [g->prim_pipe_aux release];
        if (g->capture_pipe != nil) [g->capture_pipe release];
        if (g->nearest_sampler != nil) [g->nearest_sampler release];
        if (g->linear_sampler != nil) [g->linear_sampler release];
        if (g->queue != nil) [g->queue release];
        if (g->device != nil) [g->device release];
    }
    free(g);
}
