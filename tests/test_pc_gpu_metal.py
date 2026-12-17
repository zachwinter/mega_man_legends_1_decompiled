"""macOS-only tests for the provisional Metal R1 GPU renderer (src/pc/gpu/metal/metal_gpu.{h,mm}, gpu.metal).

No game data: a host probe compiles the renderer with the Darwin flags, drives gpu_soft and the Metal renderer with the
same synthetic GP0/GP1 stream and compares Metal's offscreen display readback with gpu_soft's display area. Exact
command classes must match; rasterized polygons, textured texel ties and dithered Gouraud interpolate in float versus
gpu_soft's fixed-point rule, so those scenes are held to a documented pixel-difference budget (mean absolute channel
error <= 0.5 and at most 0.2% of pixels differing by more than 8 levels). No window is opened."""
import ast
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
PC = ROOT / "src" / "pc"
METAL = PC / "gpu" / "metal"
GPU_MM = METAL / "metal_gpu.mm"
GPU_HEADER = METAL / "metal_gpu.h"
GPU_SHADER = METAL / "gpu.metal"
BUILD_SHADER = ROOT / "tools" / "pc" / "build_metal_shader.py"

pytestmark = pytest.mark.skipif(sys.platform != "darwin", reason="macOS Metal GPU renderer tests")

CLANG = shutil.which("clang")
CLANGXX = shutil.which("clang++") or CLANG
METAL_LIBS = ["-framework", "Metal", "-framework", "Foundation", "-framework", "QuartzCore"]


def run(args, **kwargs):
    return subprocess.run(args, cwd=ROOT, capture_output=True, text=True, timeout=180, **kwargs)


def cflags():
    return ["-std=gnu17", "-O2", "-g", "-DVERSION_PC", "-DNON_MATCHING", "-funsigned-char", "-fno-strict-aliasing",
            "-fwrapv", "-fcommon", "-Wall", "-Wextra", "-Werror",
            "-Iinclude", "-Isrc/pc/runtime", "-Isrc/pc/gpu", "-Isrc/pc/gpu/metal", "-Isrc/pc/gte"]


def objcxxflags():
    flags = [f for f in cflags() if not f.startswith("-std=")]
    return [*flags, "-std=gnu++17", "-mmacosx-version-min=11.0"]


def test_gpu_interface_header_is_c_only():
    text = GPU_HEADER.read_text()
    code = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    code = re.sub(r"//[^\n]*", "", code)
    for banned in ("Metal/", "MetalFX/", "#import", "id<", "CAMetalLayer", "MTLDevice", "SDL_Window", "MTLRender"):
        assert banned not in code, banned
    assert "#ifdef __cplusplus" in text and "PcMetalGpu" in text


def test_objcxx_gpu_compiles_with_darwin_flags(tmp_path):
    if CLANGXX is None or CLANG is None:
        pytest.skip("no clang/clang++")
    obj = tmp_path / "metal_gpu.o"
    r = run([CLANGXX, *objcxxflags(), "-c", str(GPU_MM), "-o", str(obj)])
    assert r.returncode == 0, r.stderr
    assert obj.stat().st_size > 0


def test_gpu_shader_precompiles_or_falls_back(tmp_path):
    out = tmp_path / "gpu.metallib"
    r = run([str(ROOT / ".venv/bin/python"), str(BUILD_SHADER), str(GPU_SHADER), str(out)])
    assert r.returncode == 0, r.stdout + r.stderr
    assert out.is_file()
    if out.stat().st_size == 0:
        assert "runtime MSL source fallback" in r.stderr
        pytest.skip("Metal command-line toolchain unavailable; runtime shader source fallback is used")
    assert out.read_bytes()[:4] == b"MTLB"
    source = GPU_SHADER.read_text()
    for name in ("pc_gpu_vertex", "pc_gpu_fragment", "pc_gpu_fill", "pc_gpu_upload", "pc_gpu_clear",
                 "pc_gpu_capture_vertex", "pc_gpu_capture_fragment"):
        assert name in source


def test_embedded_gpu_shader_matches_gpu_metal():
    """The runtime-source fallback in metal_gpu.mm is an exact copy of gpu.metal."""
    mm = GPU_MM.read_text()
    body = re.search(r"static const char kGpuShaderSource\[\] =(.*?);\n", mm, re.S)
    assert body is not None
    parts = re.findall(r'"((?:\\.|[^"\\])*)"', body.group(1))
    embedded = "".join(ast.literal_eval('"' + p + '"') for p in parts)
    assert embedded == GPU_SHADER.read_text()


PROBE = r'''
#import <Foundation/Foundation.h>
extern "C" {
#include "gpu_front.h"
#include "gpu_soft.h"
#include "display.h"
#include "metal_gpu.h"
#include "gte_state.h"
#include "temporal.h"
}
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void emit(PcMetalGpu *g, const u32 *w, u32 n) {
    gpu_soft_gp0(w, n);
    pc_metal_gpu_gp0(g, w, n);
}
static void gp1(PcMetalGpu *g, u32 w) {
    gpu_soft_gp1(w);
    pc_metal_gpu_gp1(g, w);
}
static void reset(PcMetalGpu *g) {
    gpu_soft_reset();
    pc_metal_gpu_reset(g);
    pc_gte_vertex_reset();
}
static void init_display(PcMetalGpu *g) {
    gp1(g, 0x08000000u);
    gp1(g, 0x05000000u);
    gp1(g, 0x03000000u);
    emit(g, (u32[]){0xE3000000u | 0u | (0u << 10), 0xE4000000u | 0x3ffu | (0x1ffu << 10)}, 2);
}
static void fill_display(PcMetalGpu *g, u32 color) {
    emit(g, (u32[]){0x02000000u | color, 0, (240u << 16) | 256u}, 3);
}

static int compare_scene_full(const char *name, PcMetalGpu *g, int scale) {
    PcDisplayArea area;
    char err[256] = "";
    u8 *soft, *metal;
    u32 sw, sh, ow, oh;
    uint64_t total = 0;
    u32 maxd = 0, bad8 = 0, bad32 = 0, pixels;
    int rc = 0;

    pc_display_area(&area);
    sw = (u32)area.w;
    sh = (u32)area.h;
    ow = sw * (u32)scale;
    oh = sh * (u32)scale;
    pixels = ow * oh;
    soft = (u8 *)malloc((size_t)sw * sh * 3u);
    metal = (u8 *)malloc((size_t)pixels * 3u);
    if (soft == NULL || metal == NULL) { fprintf(stderr, "out of memory\n"); return 2; }
    if (pc_display_rgb(gpu_soft_vram(), &area, soft, (size_t)sw * sh * 3u) != (size_t)sw * sh * 3u) {
        fprintf(stderr, "%s: full pc_display_rgb failed\n", name);
        free(soft); free(metal);
        return 2;
    }
    if (pc_metal_gpu_capture_display(g, ow, oh, 0, metal, (size_t)pixels * 3u, err, sizeof(err)) != 0) {
        fprintf(stderr, "%s: full capture failed: %s\n", name, err);
        free(soft); free(metal);
        return 2;
    }
    for (u32 y = 0; y < oh; y++) {
        for (u32 x = 0; x < ow; x++) {
            const u8 *m = &metal[((size_t)y * ow + x) * 3u];
            const u8 *s = &soft[((size_t)(y / (u32)scale) * sw + (x / (u32)scale)) * 3u];
            u32 d = 0;
            for (int c = 0; c < 3; c++) {
                u32 dd = (u32)abs((int)s[c] - (int)m[c]);
                if (dd > d) d = dd;
                total += dd;
            }
            if (d > maxd) maxd = d;
            if (d > 8) bad8++;
            if (d > 32) bad32++;
        }
    }
    printf("SCENE_FULL %s scale=%d w=%u h=%u max=%u mean=%.4f bad8=%u bad32=%u pixels=%u\n",
           name, scale, ow, oh, maxd, (double)total / (double)(pixels * 3u), bad8, bad32, pixels);
    free(soft); free(metal);
    return rc;
}

static int compare_scene(const char *name, PcMetalGpu *g, int scale) {
    PcDisplayArea area;
    char err[256] = "";
    u8 *soft, *metal;
    int rc;
    uint64_t total = 0;
    u32 maxd = 0, bad8 = 0, bad32 = 0, pixels;

    pc_display_area(&area);
    pixels = (u32)area.w * area.h;
    soft = (u8 *)malloc((size_t)pixels * 3u);
    metal = (u8 *)malloc((size_t)pixels * 3u);
    if (soft == NULL || metal == NULL) { fprintf(stderr, "out of memory\n"); return 2; }
    if (pc_display_rgb(gpu_soft_vram(), &area, soft, (size_t)pixels * 3u) != (size_t)pixels * 3u) {
        fprintf(stderr, "%s: pc_display_rgb failed\n", name);
        free(soft); free(metal);
        return 2;
    }
    rc = pc_metal_gpu_capture_display(g, (u32)area.w, (u32)area.h, 0, metal, (size_t)pixels * 3u, err, sizeof(err));
    if (rc != 0) {
        fprintf(stderr, "%s: capture failed: %s\n", name, err);
        free(soft); free(metal);
        return 2;
    }
    for (u32 i = 0; i < pixels; i++) {
        u32 d = 0;
        for (int c = 0; c < 3; c++) {
            u32 dd = (u32)abs((int)soft[i * 3u + c] - (int)metal[i * 3u + c]);
            if (dd > d) d = dd;
            total += dd;
        }
        if (d > maxd) maxd = d;
        if (d > 8) bad8++;
        if (d > 32) bad32++;
    }
    printf("SCENE %s scale=%d w=%u h=%u max=%u mean=%.4f bad8=%u bad32=%u pixels=%u\n",
           name, scale, (unsigned)area.w, (unsigned)area.h, maxd, (double)total / (double)(pixels * 3u),
           bad8, bad32, pixels);
    free(soft); free(metal);
    return 0;
}

static void scene_fill(PcMetalGpu *g) {
    reset(g); init_display(g); fill_display(g, 0x332211u);
}
static void scene_flat_tri(PcMetalGpu *g) {
    reset(g); init_display(g); fill_display(g, 0x102030u);
    u32 p[] = {0x20FF0000u, 20 | (30 << 16), 100 | (30 << 16), 60 | (120 << 16)};
    emit(g, p, 4);
}
static void scene_gouraud_dither_tri(PcMetalGpu *g) {
    reset(g); init_display(g); fill_display(g, 0x000000u);
    emit(g, (u32[]){0xE1000000u | 0x200u}, 1);
    u32 p[] = {0x30FF0000u, 20 | (30 << 16), 0x0000FF00u, 100 | (30 << 16), 0x00FF0000u, 60 | (120 << 16)};
    emit(g, p, 6);
}
static void scene_rect16(PcMetalGpu *g) {
    reset(g); init_display(g); fill_display(g, 0x102030u);
    u32 r[] = {0x60AA0000u | (3u << 3), 10 | (20 << 16), (16u << 16) | 16u};
    emit(g, r, 3);
}
static void scene_semi_rect_abr(PcMetalGpu *g) {
    reset(g); init_display(g); fill_display(g, 0x203040u);
    for (u32 abr = 0; abr < 4; abr++) {
        emit(g, (u32[]){0xE1000000u | (abr << 5)}, 1);
        u32 r[] = {0x60000000u | 0x02u | (3u << 3) | 0x80u | (0x40u << 8) | (0x20u << 16),
                   (u32)(10 + 20 * abr) | (40u << 16), (16u << 16) | 16u};
        emit(g, r, 3);
    }
}
static void scene_line(PcMetalGpu *g) {
    reset(g); init_display(g); fill_display(g, 0x000000u);
    u32 l[] = {0x40FFFFFFu, 10 | (10 << 16), 100 | (50 << 16)};
    emit(g, l, 3);
}
static void scene_polyline(PcMetalGpu *g) {
    reset(g); init_display(g); fill_display(g, 0x000000u);
    u32 l[] = {0x4800FF80u, 10 | (10 << 16), 60 | (20 << 16), 100 | (60 << 16), 0x50005000u};
    emit(g, l, 5);
}
static void scene_mask_set_check(PcMetalGpu *g) {
    reset(g); init_display(g); fill_display(g, 0x000000u);
    emit(g, (u32[]){0xE6000000u | 1u}, 1);
    emit(g, (u32[]){0x60FF0000u, 20 | (20 << 16), (32u << 16) | 32u}, 3);
    emit(g, (u32[]){0xE6000000u | 2u}, 1);
    emit(g, (u32[]){0x6000FF00u, 0 | (0 << 16), (100u << 16) | 100u}, 3);
    emit(g, (u32[]){0xE6000000u}, 1);
}
static void scene_clip_area_offset(PcMetalGpu *g) {
    reset(g); init_display(g); fill_display(g, 0x000000u);
    emit(g, (u32[]){0xE3000000u | 5u | (5u << 10), 0xE4000000u | 100u | (80u << 10),
                    0xE5000000u | 0x7E0u | (0x7F0u << 11)}, 3);
    u32 p[] = {0x30FF0000u, 5 | (5 << 16), 0x0000FF00u, 120 | (5 << 16), 0x000000FFu, 60 | (100 << 16)};
    emit(g, p, 6);
}
static void upload_4bit(PcMetalGpu *g, u32 page_x) {
    u32 hdr[] = {0xA0000000u, page_x | (0 << 16), (8u << 16) | 8u};
    u32 data[8];
    emit(g, hdr, 3);
    for (int y = 0; y < 8; y++) {
        u32 lo = 0;
        for (int x = 0; x < 8; x++) lo |= (u32)((x * 2 + y) & 15) << (4 * x);
        data[y] = lo;
    }
    emit(g, data, 8);
    u32 clut[8];
    for (int i = 0; i < 16; i += 2) {
        u32 c0 = ((u32)(i * 2) & 31u) | (((u32)(31 - i) & 31u) << 5) | (((u32)(i * 3) & 31u) << 10);
        int j = i + 1;
        u32 c1 = ((u32)(j * 2) & 31u) | (((u32)(31 - j) & 31u) << 5) | (((u32)(j * 3) & 31u) << 10);
        clut[i / 2] = c0 | (c1 << 16);
    }
    emit(g, (u32[]){0xA0000000u, 0 | (480 << 16), (16u << 16) | 8u}, 3);
    emit(g, clut, 8);
}
static void scene_tex4_rect(PcMetalGpu *g) {
    reset(g); init_display(g); fill_display(g, 0x000000u);
    upload_4bit(g, 512);
    u32 r[] = {0x64000000u | 0xFFFFFFu, 10 | (10 << 16), 0u | ((480u << 6) << 16), (4u << 16) | 4u};
    emit(g, r, 4);
}
static void scene_tex4_rect_window(PcMetalGpu *g) {
    reset(g); init_display(g); fill_display(g, 0x000000u);
    upload_4bit(g, 256);
    emit(g, (u32[]){0xE2000000u | 1u | (0u << 5) | (1u << 10) | (0u << 15)}, 1);
    emit(g, (u32[]){0xE1000000u}, 1);
    u32 r[] = {0x64000000u | 0xFFFFFFu, 10 | (10 << 16), 0u | ((480u << 6) << 16), (24u << 16) | 24u};
    emit(g, r, 4);
    emit(g, (u32[]){0xE2000000u}, 1);
}
static void scene_tex8_rect(PcMetalGpu *g) {
    reset(g); init_display(g); fill_display(g, 0x000000u);
    emit(g, (u32[]){0xA0000000u, 512 | (0 << 16), (8u << 16) | 8u}, 3);
    u32 data[16];
    for (int y = 0; y < 8; y++) for (int x = 0; x < 2; x++) {
        u32 lo = (u32)((x * 4 + y * 3) & 255);
        for (int k = 1; k < 4; k++) lo |= (u32)((x * 4 + k + y * 3) & 255) << (8 * k);
        data[y * 2 + x] = lo;
    }
    emit(g, data, 16);
    u32 clut[128];
    for (int i = 0; i < 256; i += 2) {
        u32 c0 = ((u32)i & 31u) | (((u32)(255 - i) & 31u) << 5) | (((u32)(i * 3) & 31u) << 10);
        int j = i + 1;
        u32 c1 = ((u32)j & 31u) | (((u32)(255 - j) & 31u) << 5) | (((u32)(j * 3) & 31u) << 10);
        clut[i / 2] = c0 | (c1 << 16);
    }
    emit(g, (u32[]){0xA0000000u, 0 | (480 << 16), (16u << 16) | 128u}, 3);
    emit(g, clut, 128);
    emit(g, (u32[]){0xE1000000u | 0x80u}, 1);
    u32 r[] = {0x64000000u | 0xFFFFFFu, 20 | (20 << 16), 0u | ((480u << 6) << 16), (16u << 16) | 16u};
    emit(g, r, 4);
}
static void upload_direct8(PcMetalGpu *g, u32 y);
static void scene_tiled_rects(PcMetalGpu *g) {
    reset(g); init_display(g); fill_display(g, 0x000000u);
    upload_direct8(g, 256);
    emit(g, (u32[]){0xE1000000u | 0x100u | 0x10u}, 1);
    for (int ty = 0; ty < 8; ty++) for (int tx = 0; tx < 8; tx++) {
        u32 r[] = {0x64000000u | 0xFFFFFFu, (u32)(tx * 8) | ((u32)(ty * 8) << 16),
                   0u | (0u << 8) | (0u << 16), (8u << 16) | 8u};
        emit(g, r, 4);
    }
}
static void scene_vram_copy(PcMetalGpu *g) {
    reset(g); init_display(g); fill_display(g, 0x203040u);
    emit(g, (u32[]){0x02FF8040u, 64 | (32 << 16), (16u << 16) | 16u}, 3);
    emit(g, (u32[]){0x80000000u, 64 | (32 << 16), 900 | (400 << 16), 16u | (16u << 16)}, 4);
    emit(g, (u32[]){0x80000000u, 900 | (400 << 16), 1010 | (500 << 16), 32u | (32u << 16)}, 4);
}
static void upload_direct8(PcMetalGpu *g, u32 y) {
    emit(g, (u32[]){0xA0000000u, 0 | (y << 16), (8u << 16) | 8u}, 3);
    u32 data[32];
    for (int y = 0; y < 8; y++) for (int x = 0; x < 4; x++) {
        u32 a = ((u32)(x * 31 / 3) & 31u) | (((u32)(y * 31 / 7) & 31u) << 5) | (((u32)((x + y) * 15 / 14) & 31u) << 10);
        u32 b = ((u32)((x + 4) * 31 / 3) & 31u) | (((u32)(y * 31 / 7) & 31u) << 5) |
                (((u32)((x + 4 + y) * 15 / 14) & 31u) << 10);
        data[y * 4 + x] = a | (b << 16);
    }
    emit(g, data, 32);
}
static void scene_tex15_quad(PcMetalGpu *g) {
    reset(g); init_display(g); fill_display(g, 0x000000u);
    upload_direct8(g, 0);
    emit(g, (u32[]){0xE1000000u | 0x100u}, 1);
    u32 p[] = {0x2CFFFFFFu, 10 | (20 << 16), 0u | (0u << 8) | (0u << 16),
               50 | (20 << 16), 7u | (0u << 8) | (0x100u << 16),
               50 | (60 << 16), 7u | (7u << 8) | (0u << 16),
               10 | (60 << 16), 0u | (7u << 8) | (0u << 16)};
    emit(g, p, 9);
}
static void scene_tex15_raw_quad(PcMetalGpu *g) {
    reset(g); init_display(g); fill_display(g, 0x000000u);
    upload_direct8(g, 0);
    emit(g, (u32[]){0xE1000000u | 0x100u}, 1);
    u32 p[] = {0x2DFFFFFFu, 10 | (20 << 16), 0u | (0u << 8) | (0u << 16),
               50 | (20 << 16), 7u | (0u << 8) | (0x100u << 16),
               50 | (60 << 16), 7u | (7u << 8) | (0u << 16),
               10 | (60 << 16), 0u | (7u << 8) | (0u << 16)};
    emit(g, p, 9);
}
static void scene_display24(PcMetalGpu *g) {
    reset(g); init_display(g); fill_display(g, 0x000000u);
    u32 words[960];
    for (int y = 0; y < 4; y++) {
        u8 row[960];
        for (int x = 0; x < 960; x++) {
            int col = x / 3, ch = x % 3;
            row[x] = ch == 0 ? (u8)((col * 255 / 319) & 255) : ch == 1 ? (u8)(y * 60) : (u8)((col + y * 17) & 255);
        }
        for (int i = 0; i < 240; i++) {
            words[y * 240 + i] = (u32)row[i * 4] | ((u32)row[i * 4 + 1] << 8) |
                                 ((u32)row[i * 4 + 2] << 16) | ((u32)row[i * 4 + 3] << 24);
        }
    }
    emit(g, (u32[]){0xA0000000u, 0 | (0 << 16), (4u << 16) | 480u}, 3);
    emit(g, words, 960);
    gp1(g, 0x08000011u);
    gp1(g, 0x05000000u);
}
static void scene_display_blank(PcMetalGpu *g) {
    reset(g); init_display(g); fill_display(g, 0x00FF00u);
    gp1(g, 0x03000001u);
}

static int shadow_parity(PcMetalGpu *g) {
    const u32 fill[] = {0x02FF0000u, 17 | (33 << 16), (23u << 16) | 37u};
    const u32 copy[] = {0x80000000u, 17 | (33 << 16), 1010 | (500 << 16), 37u | (23u << 16)};
    const u16 *shadow;
    u32 dirty;

    reset(g);
    emit(g, fill, 3);
    emit(g, copy, 4);
    shadow = pc_metal_gpu_shadow(g);
    if (shadow == NULL) return 1;
    if (memcmp(shadow, gpu_soft_vram(), 1024u * 512u * 2u) != 0) { fprintf(stderr, "shadow mismatch\n"); return 1; }
    if (pc_metal_gpu_shadow_hash(g) != gpu_soft_vram_hash()) { fprintf(stderr, "shadow hash mismatch\n"); return 1; }
    /* GP1(01h) cancels a pending A0h upload on both renderers. */
    emit(g, (u32[]){0xA0000000u, 10 | (10 << 16), (8u << 16) | 8u}, 3);
    emit(g, (u32[]){0x11111111u}, 1);
    gp1(g, 0x01000000u);
    emit(g, fill, 3);
    if (memcmp(pc_metal_gpu_shadow(g), gpu_soft_vram(), 1024u * 512u * 2u) != 0) {
        fprintf(stderr, "shadow mismatch after cancelled upload\n");
        return 1;
    }
    /* Display-area parity across every mode/start combination of the tracker. */
    for (u32 mode = 0; mode < 128; mode++) {
        gp1(g, 0x08000000u | mode);
        for (u32 start = 0; start < 4; start++) {
            PcDisplayArea a, b;
            gp1(g, 0x05000000u | ((0x123u + start) & 0x3ffu) | (((0x45u + start) & 0x1ffu) << 10));
            pc_display_area(&a);
            pc_metal_gpu_display_area(g, &b);
            if (a.x != b.x || a.y != b.y || a.w != b.w || a.h != b.h || a.depth24 != b.depth24 || a.blank != b.blank) {
                fprintf(stderr, "display area mismatch mode=%u start=%u\n", mode, start);
                return 1;
            }
        }
    }
    gp1(g, 0x03000000u);
    dirty = pc_metal_gpu_shadow_hash(g);
    reset(g);
    if (pc_metal_gpu_shadow_hash(g) != 0u && dirty == pc_metal_gpu_shadow_hash(g) && gpu_soft_vram_hash() != pc_metal_gpu_shadow_hash(g)) {
        fprintf(stderr, "reset hash mismatch\n");
        return 1;
    }
    if (pc_metal_gpu_shadow_hash(g) != gpu_soft_vram_hash()) {
        fprintf(stderr, "reset hash parity failed\n");
        return 1;
    }
    return 0;
}


static int r2_checks(PcMetalGpu *g, int scale) {
    char err[256] = "";
    PcMetalGpuR2Stats st;
    u32 tri[] = {0x200000FFu, 10 | (10 << 16), 20 | (10 << 16), 10 | (20 << 16)};
    u32 qa[] = {0x280000FFu, 10 | (10 << 16), 40 | (10 << 16), 10 | (40 << 16), 40 | (40 << 16)};
    u32 qb[] = {0x280000FFu, 60 | (10 << 16), 90 | (10 << 16), 60 | (40 << 16), 90 | (40 << 16)};
    u32 qc[] = {0x280000FFu, 110 | (10 << 16), 140 | (10 << 16), 110 | (40 << 16), 140 | (40 << 16)};
    u32 dw = (u32)gpu_front_scale_w(scale), dh = (u32)gpu_front_scale_h(scale);
    float *depth = (float *)malloc((size_t)dw * dh * sizeof(float));
    u8 rgb[320 * 240 * 3];
    PcGteVertexPos vp;
    int rc = 0;

    if (depth == NULL) return 1;
    /* 1. R2 disabled: integer fallback triangle is the small one; pixel (30,15) is background. */
    reset(g); init_display(g); fill_display(g, 0x000000u);
    pc_metal_gpu_set_precise_vertices(g, 0);
    emit(g, tri, 4);
    if (pc_metal_gpu_capture_display(g, 320, 240, 0, rgb, sizeof(rgb), err, sizeof(err)) != 0) {
        fprintf(stderr, "r2 capture off: %s\n", err); free(depth); return 1;
    }
    if (rgb[(15 * 320 + 30) * 3 + 0] != 0) { fprintf(stderr, "r2 off: pixel red\n"); rc = 1; }
    pc_metal_gpu_r2_stats(g, &st);
    if (st.precise_vertices != 0 || st.lookups != 0 || st.hits != 0 || st.misses != 0) {
        fprintf(stderr, "r2 off stats %d %llu %llu %llu\n", st.precise_vertices, (unsigned long long)st.lookups,
                (unsigned long long)st.hits, (unsigned long long)st.misses); rc = 1;
    }
    pc_metal_gpu_set_precise_vertices(g, 1);

    /* 2. R2 on with table hits: the same words become the larger precise triangle; pixel (30,15) is red. */
    reset(g); init_display(g); fill_display(g, 0x000000u);
    if (pc_gte_vertex_record(&tri[1], 10.5, 10.25, 0x4000) != 1 ||
        pc_gte_vertex_record(&tri[2], 40.75, 10.5, 0x8000) != 1 ||
        pc_gte_vertex_record(&tri[3], 10.25, 40.75, 0xC000) != 1) rc = 1;
    emit(g, tri, 4);
    if (pc_metal_gpu_capture_display(g, 320, 240, 0, rgb, sizeof(rgb), err, sizeof(err)) != 0) {
        fprintf(stderr, "r2 capture on: %s\n", err); free(depth); return 1;
    }
    if (rgb[(15 * 320 + 30) * 3 + 0] < 200 || rgb[(15 * 320 + 30) * 3 + 1] != 0) {
        fprintf(stderr, "r2 on: pixel not red (%u,%u,%u)\n", rgb[(15 * 320 + 30) * 3 + 0], rgb[(15 * 320 + 30) * 3 + 1], rgb[(15 * 320 + 30) * 3 + 2]); rc = 1;
    }
    pc_metal_gpu_r2_stats(g, &st);
    if (st.precise_vertices != 1 || st.lookups != 3 || st.hits != 3 || st.misses != 0 ||
        st.depth_width != dw || st.depth_height != dh) {
        fprintf(stderr, "r2 on stats lookups=%llu hits=%llu misses=%llu depth=%ux%u\n", (unsigned long long)st.lookups,
                (unsigned long long)st.hits, (unsigned long long)st.misses, st.depth_width, st.depth_height); rc = 1;
    }
    if (!pc_gte_vertex_lookup_raw(&tri[2], &vp) || vp.x < 40.7 || vp.x > 40.8) { fprintf(stderr, "r2 raw lookup\n"); rc = 1; }

    /* 3. Jitter is renderer-only: +20 px moves the hit triangle right, the table raw lookup does not move. */
    pc_metal_gpu_set_jitter(g, 20.0f, 0.0f);
    reset(g); init_display(g); fill_display(g, 0x000000u);
    if (pc_gte_vertex_record(&tri[1], 10.5, 10.25, 0x4000) != 1 ||
        pc_gte_vertex_record(&tri[2], 40.75, 10.5, 0x8000) != 1 ||
        pc_gte_vertex_record(&tri[3], 10.25, 40.75, 0xC000) != 1) rc = 1;
    emit(g, tri, 4);
    if (pc_metal_gpu_capture_display(g, 320, 240, 0, rgb, sizeof(rgb), err, sizeof(err)) != 0) {
        fprintf(stderr, "r2 jitter capture: %s\n", err); free(depth); return 1;
    }
    if (rgb[(15 * 320 + 50) * 3 + 0] < 200) { fprintf(stderr, "r2 jitter: pixel not shifted\n"); rc = 1; }
    if (!pc_gte_vertex_lookup_raw(&tri[2], &vp) || vp.x < 40.7 || vp.x > 40.8) { fprintf(stderr, "r2 jitter changed table\n"); rc = 1; }
    pc_metal_gpu_set_jitter(g, 0.0f, 0.0f);

    /* 4. Per-vertex depth attachment: two constant-depth quads and a fallback quad (depth 1.0). */
    reset(g); init_display(g); fill_display(g, 0x000000u);
    {
        u32 i;
        for (i = 0; i < 4; i++) {
            if (pc_gte_vertex_record(&qa[1 + i], 10.0 + (i & 1 ? 30.0 : 0.0), 10.0 + (i & 2 ? 30.0 : 0.0), 0x4000) != 1) rc = 1;
            if (pc_gte_vertex_record(&qb[1 + i], 60.0 + (i & 1 ? 30.0 : 0.0), 10.0 + (i & 2 ? 30.0 : 0.0), 0x8000) != 1) rc = 1;
        }
    }
    emit(g, qa, 5);
    emit(g, qb, 5);
    emit(g, qc, 5);
    if (pc_metal_gpu_capture_depth(g, depth, (size_t)dw * dh, err, sizeof(err)) != 0) {
        fprintf(stderr, "r2 depth capture: %s\n", err); free(depth); return 1;
    }
    {
        float da = depth[((10 + 10) * scale + scale / 2) * dw + ((10 + 15) * scale + scale / 2)];
        float db = depth[((10 + 10) * scale + scale / 2) * dw + ((10 + 65) * scale + scale / 2)];
        float dc = depth[((10 + 10) * scale + scale / 2) * dw + ((10 + 115) * scale + scale / 2)];
        float ea = 0x4000u / 65535.0f, eb = 0x8000u / 65535.0f;
        printf("R2 scale=%d depth %.5f %.5f %.5f hits_precise=3\n", scale, da, db, dc);
        if (da < ea - 0.01f || da > ea + 0.01f) { fprintf(stderr, "r2 depth a %.5f want %.5f\n", da, ea); rc = 1; }
        if (db < eb - 0.01f || db > eb + 0.01f) { fprintf(stderr, "r2 depth b %.5f want %.5f\n", db, eb); rc = 1; }
        if (dc < 0.99f || dc > 1.0f) { fprintf(stderr, "r2 depth fallback %.5f want 1.0\n", dc); rc = 1; }
    }
    /* 5. Miss fallback: no table entries, 3 misses, depth stays 1.0. */
    reset(g); init_display(g); fill_display(g, 0x000000u);
    emit(g, tri, 4);
    pc_metal_gpu_r2_stats(g, &st);
    if (st.lookups != 3 || st.hits != 0 || st.misses != 3) {
        fprintf(stderr, "r2 miss stats %llu %llu %llu\n", (unsigned long long)st.lookups, (unsigned long long)st.hits, (unsigned long long)st.misses); rc = 1;
    }
    if (pc_metal_gpu_capture_depth(g, depth, (size_t)dw * dh, err, sizeof(err)) != 0) {
        fprintf(stderr, "r2 miss depth capture: %s\n", err); free(depth); return 1;
    }
    {
        float d = depth[((10 + 15) * scale + scale / 2) * dw + ((10 + 15) * scale + scale / 2)];
        if (d < 0.99f || d > 1.0f) { fprintf(stderr, "r2 miss depth %.5f\n", d); rc = 1; }
    }
    free(depth);
    return rc;
}


static u32 pack_xy(int x, int y) {
    return ((u32)x & 0x7FFu) | (((u32)y & 0x7FFu) << 16);
}
static void make_flat_quad(u32 *q, u32 color, int x0, int y0, int x1, int y1) {
    q[0] = 0x28000000u | color;
    q[1] = pack_xy(x0, y0);
    q[2] = pack_xy(x1, y0);
    q[3] = pack_xy(x0, y1);
    q[4] = pack_xy(x1, y1);
}
static int record_quad(PcMetalGpu *g, u32 *q, double depth) {
    (void)g;
    int x[4], y[4];
    for (int i = 0; i < 4; i++) {
        u32 w = q[1 + i];
        int sx = (int)(w & 0x7FFu);
        int sy = (int)((w >> 16) & 0x7FFu);
        if (sx & 0x400) sx |= ~0x7FF;
        if (sy & 0x400) sy |= ~0x7FF;
        x[i] = sx; y[i] = sy;
    }
    for (int i = 0; i < 4; i++) {
        if (!pc_gte_vertex_record(&q[1 + i], (double)x[i], (double)y[i], (uint32_t)(depth * 65535.0))) return 0;
    }
    return 1;
}
static int capture_rgb(PcMetalGpu *g, u8 *rgb) {
    char e[256] = "";
    return pc_metal_gpu_capture_display(g, 320, 240, 0, rgb, 320u * 240u * 3u, e, sizeof(e));
}
static int px_is(const u8 *rgb, int x, int y, int rmin, int gmin, int bmin, int rmax, int gmax, int bmax) {
    const u8 *p = &rgb[((size_t)y * 320u + (size_t)x) * 3u];
    return p[0] >= rmin && p[0] <= rmax && p[1] >= gmin && p[1] <= gmax && p[2] >= bmin && p[2] <= bmax;
}
static void flicker_display(PcMetalGpu *g, u32 color) {
    gp1(g, 0x08000001u); /* 320x240 display mode: capture 320x240 is 1:1 */
    gp1(g, 0x05000000u);
    gp1(g, 0x03000000u);
    emit(g, (u32[]){0xE3000000u | 0u | (0u << 10), 0xE4000000u | 0x3ffu | (0x1ffu << 10)}, 2);
    emit(g, (u32[]){0x02000000u | color, 0, (240u << 16) | 320u}, 3);
}

static int flicker_checks(PcMetalGpu *g, int scale) {
    u8 rgb[320 * 240 * 3];
    char err[256] = "";
    int rc = 0;
    PcMetalGpuFlickerStats fst;
    PcMetalGpuR2Stats r2;
    u32 qa[5], qb[5], qs[5];
    u32 triw[4] = {0x20FFFFFFu, 0, 0, 0};
    u32 bigw[4];
    (void)scale;

    /* ---- F2: depth-tested opaque 3D vs painter order ------------------------------------------------------- */
    reset(g); flicker_display(g, 0x000000u);
    pc_metal_gpu_set_precise_vertices(g, 1);
    pc_metal_gpu_set_fix_flicker(g, PC_FLICKER_OFF);
    make_flat_quad(qa, 0x0000FFu, 10, 10, 40, 40); /* red, near */
    make_flat_quad(qb, 0xFF0000u, 25, 25, 60, 60); /* blue, far, drawn later */
    if (!record_quad(g, qa, 0x4000 / 65535.0) || !record_quad(g, qb, 0x8000 / 65535.0)) { fprintf(stderr, "f2 record\n"); rc = 1; }
    emit(g, qa, 5); emit(g, qb, 5);
    if (capture_rgb(g, rgb) != 0) { fprintf(stderr, "f2 off capture\n"); rc = 1; }
    if (!px_is(rgb, 30, 30, 0, 0, 240, 0, 0, 255)) { fprintf(stderr, "f2 off overlap not blue: %u,%u,%u\n", rgb[(30*320+30)*3], rgb[(30*320+30)*3+1], rgb[(30*320+30)*3+2]); rc = 1; }
    pc_metal_gpu_flicker_stats(g, &fst);
    if (fst.f2_depth_tested != 0 || fst.f2_painter != 0) { fprintf(stderr, "f2 off stats\n"); rc = 1; }

    reset(g); flicker_display(g, 0x000000u);
    pc_metal_gpu_set_precise_vertices(g, 1);
    pc_metal_gpu_set_fix_flicker(g, PC_FLICKER_F2);
    if (!record_quad(g, qa, 0x4000 / 65535.0) || !record_quad(g, qb, 0x8000 / 65535.0)) { rc = 1; }
    emit(g, qa, 5); emit(g, qb, 5);
    if (capture_rgb(g, rgb) != 0) { fprintf(stderr, "f2 on capture\n"); rc = 1; }
    if (!px_is(rgb, 30, 30, 240, 0, 0, 255, 0, 0)) { fprintf(stderr, "f2 on overlap not red: %u,%u,%u\n", rgb[(30*320+30)*3], rgb[(30*320+30)*3+1], rgb[(30*320+30)*3+2]); rc = 1; }
    if (!px_is(rgb, 55, 55, 0, 0, 240, 0, 0, 255)) { fprintf(stderr, "f2 on far outside not blue\n"); rc = 1; }
    pc_metal_gpu_flicker_stats(g, &fst);
    if (fst.effective != PC_FLICKER_F2 || fst.f2_depth_tested < 2) { fprintf(stderr, "f2 on stats d=%llu p=%llu eff=%u\n", (unsigned long long)fst.f2_depth_tested, (unsigned long long)fst.f2_painter, fst.effective); rc = 1; }

    /* F2 keeps painter order for semi-transparent and 2D primitives and keeps their depth out of the test. */
    reset(g); flicker_display(g, 0x000000u);
    pc_metal_gpu_set_precise_vertices(g, 1);
    pc_metal_gpu_set_fix_flicker(g, PC_FLICKER_F2);
    make_flat_quad(qa, 0x0000FFu, 10, 10, 40, 40);  /* near opaque red */
    make_flat_quad(qs, 0xFF0000u, 20, 20, 60, 60);  /* nearer semi blue: no depth test/write */
    qs[0] = 0x2AFF0000u;
    make_flat_quad(qb, 0x00FF00u, 10, 10, 40, 40);  /* far opaque green behind the near red */
    if (!record_quad(g, qa, 0x4000 / 65535.0) || !record_quad(g, qs, 0x1000 / 65535.0) ||
        !record_quad(g, qb, 0x8000 / 65535.0)) rc = 1;
    emit(g, qa, 5); emit(g, qs, 5); emit(g, qb, 5);
    if (capture_rgb(g, rgb) != 0) { fprintf(stderr, "f2 semi capture\n"); rc = 1; }
    if (!px_is(rgb, 30, 30, 50, 0, 50, 220, 40, 220)) { fprintf(stderr, "f2 semi overlap not blended: %u,%u,%u\n", rgb[(30*320+30)*3], rgb[(30*320+30)*3+1], rgb[(30*320+30)*3+2]); rc = 1; }
    /* a 2D untextured rect drawn after the 3D scene stays on top (no R2 hits -> painter Always no-write) */
    {
        u32 rect[3] = {0x78FFFFFFu, pack_xy(25, 25), (16u << 16) | 16u};
        emit(g, rect, 3);
    }
    if (capture_rgb(g, rgb) != 0) { fprintf(stderr, "f2 2d capture\n"); rc = 1; }
    if (!px_is(rgb, 30, 30, 240, 240, 240, 255, 255, 255)) { fprintf(stderr, "f2 2d not on top: %u,%u,%u\n", rgb[(30*320+30)*3], rgb[(30*320+30)*3+1], rgb[(30*320+30)*3+2]); rc = 1; }
    pc_metal_gpu_flicker_stats(g, &fst);
    if (fst.f2_painter < 2) { fprintf(stderr, "f2 painter stats %llu\n", (unsigned long long)fst.f2_painter); rc = 1; }

    /* ---- F1: captured near-plane clipped triangle through the PC list / ot_end path ----------------------- */
    reset(g); flicker_display(g, 0x000000u);
    pc_metal_gpu_set_precise_vertices(g, 1);
    pc_metal_gpu_set_fix_flicker(g, PC_FLICKER_F1);
    pc_flicker_set_active(PC_FLICKER_F1);
    {
        double n = PC_FLICKER_CLIP_NEAR;
        PcFlickerRaw v[4];
        memset(v, 0, sizeof(v));
        v[0].x = 100; v[0].y = 100; v[0].hz = 10 * n; v[0].hx = v[0].x * v[0].hz; v[0].hy = v[0].y * v[0].hz; v[0].hw_valid = 1; v[0].depth = 10 * n;
        v[1].x = 200; v[1].y = 100; v[1].hz = 10 * n; v[1].hx = v[1].x * v[1].hz; v[1].hy = v[1].y * v[1].hz; v[1].hw_valid = 1; v[1].depth = 10 * n;
        v[2].x = 110; v[2].y = 90;  v[2].hz = -5 * n; v[2].hx = v[2].x * v[2].hz; v[2].hy = v[2].y * v[2].hz; v[2].hw_valid = 1; v[2].depth = 0;
        if (!pc_flicker_capture_polygon(triw, 4, v, 3, PC_FLICKER_REASON_NEAR | PC_FLICKER_REASON_SATURATED))  { fprintf(stderr, "f1 capture\n"); rc = 1; }
    }
    pc_metal_gpu_ot_end(g);
    if (capture_rgb(g, rgb) != 0) { fprintf(stderr, "f1 clip capture\n"); rc = 1; }
    if (!px_is(rgb, 150, 110, 240, 240, 240, 255, 255, 255)) { fprintf(stderr, "f1 clipped interior not white: %u,%u,%u\n", rgb[(110*320+150)*3], rgb[(110*320+150)*3+1], rgb[(110*320+150)*3+2]); rc = 1; }
    if (!px_is(rgb, 250, 110, 240, 240, 240, 255, 255, 255)) { fprintf(stderr, "f1 clipped right not white\n"); rc = 1; }
    if (!px_is(rgb, 150, 90, 0, 0, 0, 0, 0, 0)) { fprintf(stderr, "f1 clipped above not black\n"); rc = 1; }
    if (!px_is(rgb, 40, 110, 0, 0, 0, 0, 0, 0)) { fprintf(stderr, "f1 clipped left not black\n"); rc = 1; }
    pc_metal_gpu_flicker_stats(g, &fst);
    if (fst.f1_captures != 1 || fst.f1_clipped < 1) { fprintf(stderr, "f1 stats cap=%llu clip=%llu drop=%llu\n", (unsigned long long)fst.f1_captures, (unsigned long long)fst.f1_clipped, (unsigned long long)fst.f1_dropped); rc = 1; }
    if (triw[0] != 0x20FFFFFFu || triw[1] != 0) { fprintf(stderr, "f1 modified captured words\n"); rc = 1; }

    /* a triangle entirely behind the camera clips away; option off / R2 unavailable keeps the picture unchanged */
    reset(g); flicker_display(g, 0x000000u);
    pc_metal_gpu_set_fix_flicker(g, PC_FLICKER_F1);
    pc_flicker_set_active(PC_FLICKER_F1);
    {
        double n = PC_FLICKER_CLIP_NEAR;
        PcFlickerRaw v[3];
        memset(v, 0, sizeof(v));
        for (int i = 0; i < 3; i++) {
            v[i].x = 50 + 20 * i; v[i].y = 50 + 10 * i; v[i].hz = -n * (1 + i);
            v[i].hx = v[i].x * v[i].hz; v[i].hy = v[i].y * v[i].hz; v[i].hw_valid = 1; v[i].depth = 0;
        }
        pc_flicker_capture_polygon(triw, 4, v, 3, PC_FLICKER_REASON_NEAR);
    }
    pc_metal_gpu_ot_end(g);
    if (capture_rgb(g, rgb) != 0) { rc = 1; }
    if (!px_is(rgb, 150, 110, 0, 0, 0, 0, 0, 0)) { fprintf(stderr, "f1 all-behind drew pixels\n"); rc = 1; }
    pc_metal_gpu_flicker_stats(g, &fst);
    if (fst.f1_clipped != 0) { fprintf(stderr, "f1 all-behind clipped=%llu\n", (unsigned long long)fst.f1_clipped); rc = 1; }

    reset(g); flicker_display(g, 0x000000u);
    pc_metal_gpu_set_fix_flicker(g, PC_FLICKER_OFF);
    pc_flicker_set_active(PC_FLICKER_OFF);
    {
        PcFlickerRaw vz[3];
        memset(vz, 0, sizeof(vz));
        if (pc_flicker_capture_polygon(triw, 4, vz, 3, 1) != 0) { fprintf(stderr, "f1 off captured\n"); rc = 1; }
    }
    pc_metal_gpu_ot_end(g);
    if (capture_rgb(g, rgb) != 0) { rc = 1; }
    if (!px_is(rgb, 150, 110, 0, 0, 0, 0, 0, 0)) { fprintf(stderr, "f1 off drew\n"); rc = 1; }

    /* safe fallback: active hooks but Metal fix_flicker off drops the captures without drawing */
    reset(g); flicker_display(g, 0x000000u);
    pc_metal_gpu_set_fix_flicker(g, PC_FLICKER_OFF);
    pc_flicker_set_active(PC_FLICKER_F1);
    {
        PcFlickerRaw v[3];
        memset(v, 0, sizeof(v));
        v[0].x = 100; v[0].y = 100; v[0].depth = 0.5; v[0].hx = 50; v[0].hy = 50; v[0].hz = 0.5; v[0].hw_valid = 1;
        v[1].x = 200; v[1].y = 100; v[1].depth = 0.5; v[1].hx = 100; v[1].hy = 50; v[1].hz = 0.5; v[1].hw_valid = 1;
        v[2].x = 100; v[2].y = 200; v[2].depth = 0.5; v[2].hx = 50; v[2].hy = 100; v[2].hz = 0.5; v[2].hw_valid = 1;
        pc_flicker_capture_polygon(triw, 4, v, 3, 1);
    }
    pc_metal_gpu_ot_end(g);
    if (capture_rgb(g, rgb) != 0) { rc = 1; }
    if (!px_is(rgb, 110, 110, 0, 0, 0, 0, 0, 0)) { fprintf(stderr, "f1 fallback drew\n"); rc = 1; }
    pc_metal_gpu_flicker_stats(g, &fst);
    if (fst.f1_dropped == 0) { fprintf(stderr, "f1 fallback not dropped\n"); rc = 1; }

    /* ---- F1: R2 saturated/oversized polygon (normal GP0 path) ---------------------------------------------- */
    reset(g); flicker_display(g, 0x000000u);
    pc_metal_gpu_set_precise_vertices(g, 1);
    pc_metal_gpu_set_fix_flicker(g, PC_FLICKER_OFF);
    pc_flicker_set_active(PC_FLICKER_OFF);
    bigw[0] = 0x20FFFFFFu;
    bigw[1] = pack_xy(-500, 50);
    bigw[2] = pack_xy(600, 50);
    bigw[3] = pack_xy(50, 200);
    if (!pc_gte_vertex_record(&bigw[1], -500.0, 50.0, 0x8000) ||
        !pc_gte_vertex_record(&bigw[2], 600.0, 50.0, 0x8000) ||
        !pc_gte_vertex_record(&bigw[3], 50.0, 200.0, 0x8000)) rc = 1;
    emit(g, bigw, 4);
    if (capture_rgb(g, rgb) != 0) { rc = 1; }
    if (!px_is(rgb, 100, 100, 0, 0, 0, 0, 0, 0)) { fprintf(stderr, "f1 off big drew\n"); rc = 1; }
    pc_metal_gpu_r2_stats(g, &r2);
    if (r2.hits != 0 || r2.lookups != 0) { fprintf(stderr, "f1 off big r2 stats %llu/%llu\n", (unsigned long long)r2.hits, (unsigned long long)r2.lookups); rc = 1; }

    reset(g); flicker_display(g, 0x000000u);
    pc_metal_gpu_set_precise_vertices(g, 1);
    pc_metal_gpu_set_fix_flicker(g, PC_FLICKER_F1);
    if (!pc_gte_vertex_record(&bigw[1], -500.0, 50.0, 0x8000) ||
        !pc_gte_vertex_record(&bigw[2], 600.0, 50.0, 0x8000) ||
        !pc_gte_vertex_record(&bigw[3], 50.0, 200.0, 0x8000)) rc = 1;
    emit(g, bigw, 4);
    if (capture_rgb(g, rgb) != 0) { rc = 1; }
    if (!px_is(rgb, 100, 100, 240, 240, 240, 255, 255, 255)) { fprintf(stderr, "f1 on big not white: %u,%u,%u\n", rgb[(100*320+100)*3], rgb[(100*320+100)*3+1], rgb[(100*320+100)*3+2]); rc = 1; }
    pc_metal_gpu_r2_stats(g, &r2);
    if (r2.hits != 3 || r2.misses != 0) { fprintf(stderr, "f1 on big r2 stats %llu/%llu\n", (unsigned long long)r2.hits, (unsigned long long)r2.misses); rc = 1; }
    pc_metal_gpu_flicker_stats(g, &fst);
    if (fst.f1_clipped < 1) { fprintf(stderr, "f1 big clipped=%llu\n", (unsigned long long)fst.f1_clipped); rc = 1; }
    if (bigw[0] != 0x20FFFFFFu || bigw[1] != pack_xy(-500, 50)) { fprintf(stderr, "f1 big modified words\n"); rc = 1; }

    pc_flicker_set_active(PC_FLICKER_OFF);
    pc_metal_gpu_set_fix_flicker(g, PC_FLICKER_OFF);
    if (err[0] != 0) fprintf(stderr, "flicker err: %s\n", err);
    return rc;
}

static int temporal_checks(PcMetalGpu *g, int scale) {
    u32 dw = (u32)gpu_front_scale_w(scale), dh = (u32)gpu_front_scale_h(scale);
    size_t n = (size_t)dw * dh * 4u;
    float *aux = (float *)malloc(n * sizeof(float));
    char err[256] = "";
    int rc = 0;
    u32 qa[5], qb[5], missw[4] = {0x20FFFFFFu, pack_xy(120, 10), pack_xy(150, 10), pack_xy(120, 40)};
    u32 rect[3] = {0x78FFFFFFu, pack_xy(80, 10), (16u << 16) | 16u};
    static int obj_record, src_a[8];

    if (aux == NULL) return 1;
    pc_metal_gpu_set_temporal_inputs(g, 1);
    if (!pc_metal_gpu_get_temporal_inputs(g) || pc_metal_gpu_aux_texture(g) == NULL ||
        pc_metal_gpu_depth_texture(g) == NULL) {
        fprintf(stderr, "temporal inputs not enabled\n");
        free(aux);
        return 1;
    }
    reset(g); flicker_display(g, 0x000000u);
    pc_metal_gpu_set_precise_vertices(g, 1);
    pc_metal_gpu_set_fix_flicker(g, PC_FLICKER_OFF);
    make_flat_quad(qa, 0x0000FFu, 10, 10, 40, 40);
    if (!record_quad(g, qa, 0x4000 / 65535.0)) rc = 1;
    emit(g, qa, 5);
    emit(g, rect, 3);
    emit(g, missw, 4);
    if (pc_metal_gpu_capture_aux(g, aux, n, err, sizeof(err)) != 0) {
        fprintf(stderr, "temporal aux capture: %s\n", err);
        free(aux);
        return 1;
    }
    {
        size_t i_hit = (((size_t)((10 + 15) * scale + scale / 2)) * dw + ((10 + 15) * scale + scale / 2)) * 4u;
        size_t i_rect = (((size_t)(10 + 5) * scale + scale / 2) * dw + ((80 + 5) * scale + scale / 2)) * 4u;
        size_t i_miss = (((size_t)(10 + 15) * scale + scale / 2) * dw + ((120 + 15) * scale + scale / 2)) * 4u;
        if (fabsf(aux[i_hit + 0]) > 0.02f) { fprintf(stderr, "temporal hit reactive %.3f\n", aux[i_hit]); rc = 1; }
        if (aux[i_rect + 0] < 0.9f) { fprintf(stderr, "temporal 2D rect reactive %.3f\n", aux[i_rect]); rc = 1; }
        if (aux[i_miss + 0] < 0.9f) { fprintf(stderr, "temporal R2 miss reactive %.3f\n", aux[i_miss]); rc = 1; }
    }

    /* Moving-object keyed motion: two passes of the same (object, vertex source) keys, shifted +5 PS1 pixels. */
    pc_temporal_object_reset();
    pc_temporal_object_begin_frame();
    reset(g); flicker_display(g, 0x000000u);
    pc_metal_gpu_set_precise_vertices(g, 1);
    pc_metal_gpu_set_fix_flicker(g, PC_FLICKER_OFF);
    make_flat_quad(qa, 0x00FF00u, 10, 10, 40, 40);
    if (!record_quad(g, qa, 0x4000 / 65535.0)) rc = 1;
    for (int i = 0; i < 4; i++) pc_gte_vertex_set_motion_key(&qa[1 + i], &obj_record, &src_a[i]);
    emit(g, qa, 5);
    if (pc_metal_gpu_capture_aux(g, aux, n, err, sizeof(err)) != 0) rc = 1;
    {
        size_t i_hit = (((size_t)(10 + 15) * scale + scale / 2) * dw + ((10 + 15) * scale + scale / 2)) * 4u;
        if (aux[i_hit + 0] < 0.9f) { fprintf(stderr, "temporal object first pass not reactive %.3f\n", aux[i_hit]); rc = 1; }
        if (fabsf(aux[i_hit + 3]) > 0.02f) { fprintf(stderr, "temporal object first pass has motion %.3f\n", aux[i_hit + 3]); rc = 1; }
    }
    pc_temporal_object_begin_frame();
    reset(g); flicker_display(g, 0x000000u);
    pc_metal_gpu_set_precise_vertices(g, 1);
    pc_metal_gpu_set_fix_flicker(g, PC_FLICKER_OFF);
    make_flat_quad(qb, 0x00FF00u, 15, 10, 45, 40);
    if (!record_quad(g, qb, 0x4000 / 65535.0)) rc = 1;
    for (int i = 0; i < 4; i++) pc_gte_vertex_set_motion_key(&qb[1 + i], &obj_record, &src_a[i]);
    emit(g, qb, 5);
    if (pc_metal_gpu_capture_aux(g, aux, n, err, sizeof(err)) != 0) rc = 1;
    {
        size_t i_hit = (((size_t)(10 + 15) * scale + scale / 2) * dw + ((15 + 15) * scale + scale / 2)) * 4u;
        if (fabsf(aux[i_hit + 0]) > 0.02f) { fprintf(stderr, "temporal object hit reactive %.3f\n", aux[i_hit]); rc = 1; }
        if (fabsf(aux[i_hit + 1] + 5.0f) > 0.05f || fabsf(aux[i_hit + 2]) > 0.05f) {
            fprintf(stderr, "temporal object motion %.3f,%.3f want -5,0\n", aux[i_hit + 1], aux[i_hit + 2]); rc = 1;
        }
        if (aux[i_hit + 3] < 0.9f) { fprintf(stderr, "temporal object has_motion %.3f\n", aux[i_hit + 3]); rc = 1; }
    }
    pc_temporal_object_reset();
    pc_metal_gpu_set_temporal_inputs(g, 0);
    if (pc_metal_gpu_get_temporal_inputs(g) || pc_metal_gpu_aux_texture(g) != NULL) {
        fprintf(stderr, "temporal inputs not released\n"); rc = 1;
    }
    free(aux);
    return rc;
}

typedef void (*SceneFn)(PcMetalGpu *);

int main(int argc, char **argv) {
    int scale = argc > 1 ? atoi(argv[1]) : 1;
    char err[256] = "";
    PcMetalGpuInfo info;
    PcMetalGpu *g;
    int rc = 0;

    setvbuf(stdout, NULL, _IONBF, 0);
    @autoreleasepool {
        g = pc_metal_gpu_create(scale, NULL, NULL, err, sizeof(err));
        if (g == NULL) {
            printf("pc-metal-gpu: no device: %s\n", err);
            return 77;
        }
        pc_metal_gpu_info(g, &info);
        printf("INFO requested=%d scale=%d default=%d policy_max=%d device=%s clamp=%s\n", info.requested_scale,
               info.scale, info.default_scale, info.policy_max_scale, info.device_name, info.clamp_reason);
        if (info.scale < 1 || info.scale > 8 || info.requested_scale != scale) rc = 1;
        if (info.default_scale < 1 || info.default_scale > info.policy_max_scale) rc = 1;

        rc |= shadow_parity(g);

        static const struct { const char *name; SceneFn fn; } exact[] = {
            {"fill", scene_fill}, {"rect16", scene_rect16}, {"line", scene_line}, {"polyline", scene_polyline},
            {"semi_rect_abr", scene_semi_rect_abr}, {"mask_set_check", scene_mask_set_check},
            {"tex4_rect", scene_tex4_rect}, {"tex4_rect_window", scene_tex4_rect_window},
            {"tex8_rect", scene_tex8_rect}, {"tiled_rects", scene_tiled_rects}, {"vram_copy", scene_vram_copy},
            {"display24", scene_display24}, {"display_blank", scene_display_blank},
        };
        static const struct { const char *name; SceneFn fn; } approx[] = {
            {"flat_tri", scene_flat_tri}, {"gouraud_dither_tri", scene_gouraud_dither_tri},
            {"clip_area_offset", scene_clip_area_offset}, {"tex15_quad", scene_tex15_quad},
            {"tex15_raw_quad", scene_tex15_raw_quad},
        };
        for (size_t i = 0; i < sizeof(exact) / sizeof(exact[0]); i++) {
            exact[i].fn(g);
            if (compare_scene(exact[i].name, g, scale) != 0) rc = 1;
        }
        for (size_t i = 0; i < sizeof(approx) / sizeof(approx[0]); i++) {
            approx[i].fn(g);
            if (compare_scene(approx[i].name, g, scale) != 0) rc = 1;
        }
        scene_tiled_rects(g);
        if (compare_scene_full("tiled_rects", g, scale) != 0) rc = 1;
        rc |= r2_checks(g, scale);
        rc |= flicker_checks(g, scale);
        rc |= temporal_checks(g, scale);
        pc_metal_gpu_close(g);
        if (rc == 0) printf("pc-metal-gpu: PASS\n");
        return rc;
    }
}
'''


@pytest.fixture(scope="module")
def probe_exe(tmp_path_factory):
    if CLANG is None or CLANGXX is None:
        pytest.skip("no clang/clang++")
    work = tmp_path_factory.mktemp("pc-metal-gpu")
    stubs = work / "stubs.c"
    stubs.write_text('unsigned char g_arena[4];\nunsigned char g_arena_end[4];\n'
                     'void ps1_fatal(const char *fmt, ...) { (void)fmt; __builtin_trap(); }\n')
    src = work / "probe.mm"
    src.write_text(PROBE)
    objs = []
    for name, rel in (("front", "src/pc/gpu/gpu_front.c"), ("cap", "src/pc/gpu/cap_policy.c"),
                      ("soft", "src/pc/gpu/gpu_soft.c"),
                      ("classic", "src/pc/gpu/gpu_classic.c"), ("display", "src/pc/gpu/display.c"),
                      ("flicker", "src/pc/gpu/flicker.c"), ("temporal", "src/pc/gpu/temporal.c"),
                      ("gte", "src/pc/gte/gte.c")):
        obj = work / f"{name}.o"
        r = run([CLANG, *cflags(), "-c", str(ROOT / rel), "-o", str(obj)])
        assert r.returncode == 0, r.stderr
        objs.append(str(obj))
    obj = work / "stubs.o"
    r = run([CLANG, *cflags(), "-c", str(stubs), "-o", str(obj)])
    assert r.returncode == 0, r.stderr
    objs.append(str(obj))
    for name, path in (("probe", src), ("metal", GPU_MM)):
        obj = work / f"{name}.o"
        r = run([CLANGXX, *objcxxflags(), "-c", str(path), "-o", str(obj)])
        assert r.returncode == 0, r.stderr
        objs.append(str(obj))
    exe = work / "probe"
    r = run([CLANGXX, *objs, *METAL_LIBS, "-o", str(exe)])
    assert r.returncode == 0, r.stderr
    return exe


EXACT_SCENES = {"fill", "rect16", "line", "polyline", "semi_rect_abr", "mask_set_check", "tex4_rect",
                "tex4_rect_window", "tex8_rect", "tiled_rects", "vram_copy", "display24", "display_blank"}
APPROX_SCENES = {"flat_tri", "gouraud_dither_tri", "clip_area_offset", "tex15_quad", "tex15_raw_quad"}
# Documented R1 tolerances: rasterized polygon edges and float-vs-fixed-point texel/colour ties may differ by a few
# pixels; a broken blend/dither/upload shows up as a large mean error instead.
MAX_MEAN_ABS_DIFF = 0.5
MAX_BAD8_FRACTION = 0.002


@pytest.mark.parametrize("scale", [1, 2, 4])
def test_metal_gpu_offscreen_matches_gpu_soft(probe_exe, scale):
    p = run([str(probe_exe), str(scale)])
    if p.returncode == 77:
        pytest.skip("no Metal device available on this host")
    assert p.returncode == 0, p.stdout + p.stderr
    assert "pc-metal-gpu: PASS" in p.stdout
    scenes = {}
    for line in p.stdout.splitlines():
        if line.startswith("SCENE "):
            parts = line.split()
            name = parts[1]
            kv = dict(x.split("=", 1) for x in parts[2:])
            scenes[name] = kv
    assert set(scenes) == EXACT_SCENES | APPROX_SCENES
    for name in EXACT_SCENES:
        kv = scenes[name]
        assert int(kv["max"]) <= 2, f"{name} scale={scale}: {kv}"
        assert float(kv["mean"]) <= 0.05, f"{name} scale={scale}: {kv}"
    for name in APPROX_SCENES:
        kv = scenes[name]
        bad8 = int(kv["bad8"])
        pixels = int(kv["pixels"])
        assert bad8 <= int(pixels * MAX_BAD8_FRACTION), f"{name} scale={scale}: {kv}"
        assert int(kv["bad32"]) <= int(pixels * MAX_BAD8_FRACTION), f"{name} scale={scale}: {kv}"
        assert float(kv["mean"]) <= MAX_MEAN_ABS_DIFF, f"{name} scale={scale}: {kv}"
    full = None
    for line in p.stdout.splitlines():
        if line.startswith("SCENE_FULL tiled_rects "):
            full = dict(x.split("=", 1) for x in line.split()[2:])
    assert full is not None, p.stdout
    assert int(full["max"]) <= 2, f"tiled_rects full scale={scale}: {full}"
    assert float(full["mean"]) <= 0.05, f"tiled_rects full scale={scale}: {full}"
    assert any(line.startswith("R2 scale=") for line in p.stdout.splitlines()), p.stdout
