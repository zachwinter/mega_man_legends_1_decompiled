"""macOS-only tests for the provisional Metal presenter (issue #18): the C-only interface header, Objective-C++
compile with the Darwin build's strict flags, MSL shader precompile, a headless MetalFX/capability probe and a
small offscreen Metal shader/pipeline render+readback. Skipped on non-Darwin hosts and when no Metal device exists."""
import os
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
METAL = ROOT / "src/pc/gpu/metal"
PRESENTER_C = ROOT / "src/pc/gpu/presenter.c"
PRESENTER_MM = METAL / "metal_presenter.mm"
SHADER = METAL / "presenter.metal"
UPSCALER_SHADER = METAL / "upscaler.metal"
BUILD_SHADER = ROOT / "tools/pc/build_metal_shader.py"
SDL_INSTALL = ROOT / "build/pc/sdl3/install"

pytestmark = pytest.mark.skipif(sys.platform != "darwin", reason="macOS Metal presenter tests")

CLANG = shutil.which("clang")
CLANGXX = shutil.which("clang++") or CLANG
METAL_LIBS = ["-framework", "Metal", "-framework", "Foundation", "-framework", "QuartzCore", "-Wl,-weak_framework,MetalFX"]


def run(args, **kwargs):
    return subprocess.run(args, cwd=ROOT, capture_output=True, text=True, timeout=180, **kwargs)


def sdl_include():
    for path in (SDL_INSTALL / "include", ROOT / "bin/sdl3-src/include"):
        if (path / "SDL3/SDL.h").is_file():
            return path
    pytest.skip("SDL3 headers are not available")


def sdl_static_libs():
    if not (SDL_INSTALL / "lib/pkgconfig/sdl3.pc").is_file() or shutil.which("pkg-config") is None:
        pytest.skip("built SDL3 pkg-config is required")
    env = dict(os.environ, PKG_CONFIG_PATH=str(SDL_INSTALL / "lib/pkgconfig"))
    r = run(["pkg-config", "--static", "--libs", "sdl3"], env=env)
    if r.returncode != 0:
        pytest.skip("SDL3 pkg-config failed: " + r.stderr.strip())
    return shlex.split(r.stdout)


def cflags():
    return ["-std=gnu17", "-O2", "-g", "-DVERSION_PC", "-DNON_MATCHING", "-funsigned-char", "-fno-strict-aliasing",
            "-fwrapv", "-fcommon", "-fdata-sections", "-ffunction-sections", "-Wall", "-Wextra", "-Werror",
            "-Iinclude", "-Isrc/pc/runtime", "-Isrc/pc/gpu", "-Isrc/pc/gte", "-Isrc/pc/cd", "-Isrc/pc/data",
            "-Isrc/pc/card", "-Isrc/pc/sdl", "-Isrc/pc/spu", "-Isrc/pc/gpu/metal"]


def objcxxflags():
    flags = [f for f in cflags() if not f.startswith("-std=")]
    return [*flags, "-std=gnu++17", f"-I{sdl_include()}", "-mmacosx-version-min=11.0"]


def compile_c(src, obj, extra=()):
    r = run([CLANG, *cflags(), *extra, "-c", str(src), "-o", str(obj)])
    assert r.returncode == 0, r.stderr


def compile_mm(src, obj):
    r = run([CLANGXX, *objcxxflags(), "-c", str(src), "-o", str(obj)])
    assert r.returncode == 0, r.stderr


def test_metal_interface_header_is_c_only():
    import re
    text = (METAL / "metal_presenter.h").read_text()
    code = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    code = re.sub(r"//[^\n]*", "", code)
    for banned in ("Metal/", "MetalFX/", "#import", "id<", "CAMetalLayer", "MTLDevice", "SDL_Window", "MTLRender"):
        assert banned not in code, banned
    assert "#ifdef __cplusplus" in text and "PcMetalPresenter" in text


def test_objcxx_presenter_compiles_with_darwin_flags(tmp_path):
    if CLANGXX is None:
        pytest.skip("no clang++")
    obj = tmp_path / "metal_presenter.o"
    compile_mm(PRESENTER_MM, obj)
    assert obj.stat().st_size > 0


def test_metal_shader_precompiles_or_falls_back(tmp_path):
    out = tmp_path / "presenter.metallib"
    r = run([str(ROOT / ".venv/bin/python"), str(BUILD_SHADER), str(SHADER), str(out)])
    assert r.returncode == 0, r.stdout + r.stderr
    assert out.is_file()
    if out.stat().st_size == 0:
        assert "runtime MSL source fallback" in r.stderr
        pytest.skip("Metal command-line toolchain unavailable; runtime shader source fallback is used")
    assert out.read_bytes()[:4] == b"MTLB"
    source = SHADER.read_text()
    assert "pc_presenter_vertex" in source and "pc_presenter_fragment" in source
    mm = PRESENTER_MM.read_text()
    assert "pc_presenter_vertex" in mm and "pc_presenter_fragment" in mm


def test_metal_upscaler_shader_precompiles_or_falls_back(tmp_path):
    out = tmp_path / "upscaler.metallib"
    r = run([str(ROOT / ".venv/bin/python"), str(BUILD_SHADER), str(UPSCALER_SHADER), str(out)])
    assert r.returncode == 0, r.stdout + r.stderr
    assert out.is_file()
    if out.stat().st_size == 0:
        assert "runtime MSL source fallback" in r.stderr
        pytest.skip("Metal command-line toolchain unavailable; runtime shader source fallback is used")
    assert out.read_bytes()[:4] == b"MTLB"
    source = UPSCALER_SHADER.read_text()
    for name in ("pc_upscaler_vertex", "pc_fsr_easu_fragment", "pc_fsr_rcas_fragment", "pc_temporal_input_fragment"):
        assert name in source
        assert name in PRESENTER_MM.read_text()
    assert "Advanced Micro Devices" in source and "Permission is hereby granted" in source


def test_embedded_shader_matches_presenter_metal():
    """The runtime-source fallback in metal_presenter.mm is an exact copy of presenter.metal."""
    import ast
    import re
    mm = PRESENTER_MM.read_text()
    body = re.search(r"static const char kMetalShaderSource\[\] =(.*?);\n", mm, re.S)
    assert body is not None
    parts = re.findall(r'"((?:\\.|[^"\\])*)"', body.group(1))
    embedded = "".join(ast.literal_eval('"' + p + '"') for p in parts)
    assert embedded == SHADER.read_text()


def test_embedded_upscaler_shader_matches_upscaler_metal():
    """The runtime-source fallback in metal_presenter.mm is an exact copy of upscaler.metal."""
    import ast
    import re
    mm = PRESENTER_MM.read_text()
    body = re.search(r"static const char kMetalUpscalerShaderSource\[\] =(.*?);\n", mm, re.S)
    assert body is not None
    parts = re.findall(r'"((?:\\.|[^"\\])*)"', body.group(1))
    embedded = "".join(ast.literal_eval('"' + p + '"') for p in parts)
    assert embedded == UPSCALER_SHADER.read_text()


def test_shader_builder_falls_back_without_toolchain(tmp_path):
    out = tmp_path / "presenter.metallib"
    r = run([str(ROOT / ".venv/bin/python"), str(BUILD_SHADER), str(SHADER), str(out)], env={"PATH": ""})
    assert r.returncode == 0, r.stdout + r.stderr
    assert out.is_file() and out.stat().st_size == 0
    assert "runtime MSL source fallback" in r.stderr


def test_metal_capabilities_and_metalfx_probe(tmp_path):
    if CLANG is None or CLANGXX is None:
        pytest.skip("no clang/clang++")
    libs = sdl_static_libs()
    probe = tmp_path / "caps.c"
    probe.write_text(r'''
#include "metal_presenter.h"
#include <stdio.h>
int main(void) {
    PcMetalCaps c;
    PcUpscalerCaps u;
    PcUpscalerMenuEntry *fsr, *spatial, *temporal;
    pc_metal_query_caps(&c);
    printf("pc-metal-caps: available=%d device=%s family=%s arch=%s gpu=%s unified=%d ws=%llu max_tex=%u max_scale=%d default_scale=%d scale_reason=%s spatial=%d temporal=%d temporal_reactive=%d reason=%s\n",
           c.available, c.device_name, c.family, c.architecture, c.gpu_kind, c.unified_memory,
           (unsigned long long)c.recommended_working_set, c.max_texture_dim, c.max_gpu_scale, c.default_gpu_scale,
           c.scale_reason, c.metal_fx_spatial, c.metal_fx_temporal, c.metal_fx_temporal_reactive, c.reason);
    printf("pc-metal-available=%d\n", pc_metal_available());
    pc_metal_query_upscaler_caps(&u, PC_UPSCALER_METALFX_TEMPORAL, PC_UPSCALER_QUALITY_BALANCED);
    fsr = pc_upscaler_caps_entry(&u, PC_UPSCALER_FSR1);
    spatial = pc_upscaler_caps_entry(&u, PC_UPSCALER_METALFX_SPATIAL);
    temporal = pc_upscaler_caps_entry(&u, PC_UPSCALER_METALFX_TEMPORAL);
    printf("pc-metal-upscalers: count=%d arch=%s gpu=%s unified=%d ws=%llu max_tex=%u max_scale=%d default_scale=%d scale_reason=%s fsr1=%d metalfx_spatial=%d spatial_reason=%s metalfx_temporal=%d temporal_reason=%s temporal_reactive=%d quality_fixed=%d\n",
           u.count, u.architecture, u.gpu_kind, u.unified_memory, u.recommended_working_set, u.max_texture_dim,
           u.max_gpu_scale, u.default_gpu_scale, u.gpu_scale_reason, fsr ? fsr->available : -1,
           spatial ? spatial->available : -1, spatial ? spatial->reason : "?",
           temporal ? temporal->available : -1, temporal ? temporal->reason : "?",
           u.metalfx_temporal_reactive, u.quality_fixed);
    for (int i = 0; i < u.count; i++) {
        printf("pc-metal-upscaler-entry: %s selectable=%d available=%d reason=%s\n",
               u.entries[i].id, u.entries[i].selectable, u.entries[i].available, u.entries[i].reason);
    }
    return c.available ? 0 : 77;
}
''')
    obj_c = tmp_path / "caps.o"
    obj_p = tmp_path / "presenter.o"
    obj_t = tmp_path / "temporal.o"
    obj_g = tmp_path / "gte.o"
    obj_cap = tmp_path / "cap_policy.o"
    obj_m = tmp_path / "metal_presenter.o"
    stubs = tmp_path / "stubs.c"
    stubs.write_text('unsigned char g_arena[4];\nunsigned char g_arena_end[4];\n'
                     'void ps1_fatal(const char *fmt, ...) { (void)fmt; __builtin_trap(); }\n')
    obj_s = tmp_path / "stubs.o"
    obj_log = tmp_path / "pc_log.o"
    front_objs = []
    compile_c(probe, obj_c, [f"-I{sdl_include()}"])
    compile_c(PRESENTER_C, obj_p)
    compile_c(METAL.parent / "temporal.c", obj_t)
    compile_c(ROOT / "src/pc/gte/gte.c", obj_g)
    compile_c(METAL.parent / "cap_policy.c", obj_cap)
    compile_c(ROOT / "src/pc/runtime/pc_log.c", obj_log)
    compile_c(stubs, obj_s)
    for name in ("gpu_front.c", "flicker.c", "gpu_soft.c", "gpu_classic.c"):
        o = tmp_path / f"{name[:-2]}.o"
        compile_c(METAL.parent / name, o)
        front_objs.append(o)
    compile_mm(PRESENTER_MM, obj_m)
    exe = tmp_path / "caps"
    r = run([CLANGXX, str(obj_c), str(obj_p), str(obj_t), str(obj_g), str(obj_cap), str(obj_log), str(obj_s),
             *[str(o) for o in front_objs], str(obj_m), *libs, *METAL_LIBS, "-lm", "-o", str(exe)])
    assert r.returncode == 0, r.stderr
    p = run([str(exe)])
    if p.returncode == 77:
        pytest.skip("no Metal device available on this host")
    assert p.returncode == 0, p.stdout + p.stderr
    assert "pc-metal-caps: available=1" in p.stdout
    assert "pc-metal-available=1" in p.stdout
    assert "device=" in p.stdout and "family=" in p.stdout
    assert "pc-metal-upscalers:" in p.stdout
    caps_arch = [l for l in p.stdout.splitlines() if l.startswith("pc-metal-caps:")][0]
    up_arch = [l for l in p.stdout.splitlines() if l.startswith("pc-metal-upscalers:")][0]
    for line in (caps_arch, up_arch):
        assert "arch=arm64" in line or "arch=x86_64" in line
        assert "gpu=" in line and "max_tex=16384" in line or "max_tex=8192" in line
        assert "max_scale=" in line
    assert "scale_reason=" in caps_arch and "scale_reason=" in up_arch
    caps_line = [l for l in p.stdout.splitlines() if l.startswith("pc-metal-caps:")][0]
    up_line = [l for l in p.stdout.splitlines() if l.startswith("pc-metal-upscalers:")][0]
    default_cap = int(caps_line.split("default_scale=")[1].split()[0])
    default_up = int(up_line.split("default_scale=")[1].split()[0])
    max_cap = int(caps_line.split("max_scale=")[1].split()[0])
    assert default_cap == default_up == 4 and default_cap <= max_cap
    spatial_cap = int(caps_line.split("spatial=")[1].split()[0])
    temporal_cap = int(caps_line.split("temporal=")[1].split()[0])
    reactive_cap = int(caps_line.split("temporal_reactive=")[1].split()[0])
    spatial_up = int(up_line.split("metalfx_spatial=")[1].split()[0])
    temporal_up = int(up_line.split("metalfx_temporal=")[1].split()[0])
    reactive_up = int(up_line.split("temporal_reactive=")[1].split()[0])
    assert spatial_up == spatial_cap
    assert temporal_up == temporal_cap
    assert reactive_up == reactive_cap
    if temporal_cap:
        assert "quality_fixed=0" in up_line
    assert "fsr1=1" in up_line
    entries = {l.split("pc-metal-upscaler-entry: ")[1].split()[0]: l for l in p.stdout.splitlines()
               if l.startswith("pc-metal-upscaler-entry: ")}
    assert "fsr2.3" in entries and "fsr3.1" in entries and "dlss" in entries and "metalfx-temporal" in entries
    assert "available=0" in entries["fsr2.3"] and "Vulkan" in entries["fsr2.3"]
    assert "available=0" in entries["fsr3.1"] and "Vulkan" in entries["fsr3.1"]
    assert "available=0" in entries["dlss"] and "NVIDIA" in entries["dlss"]
    if temporal_cap == 0:
        assert "available=0" in entries["metalfx-temporal"] and "macOS 13" in entries["metalfx-temporal"]


OFFSCREEN_PROBE = r'''
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc != 2) return 2;
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        if (device == nil) { printf("no metal device\n"); return 77; }
        NSError *err = nil;
        id<MTLLibrary> lib = [device newLibraryWithFile:[NSString stringWithUTF8String:argv[1]] error:&err];
        if (lib == nil) {
            fprintf(stderr, "library: %s\n", [[err localizedDescription] UTF8String]);
            return 1;
        }
        id<MTLFunction> vs = [lib newFunctionWithName:@"pc_presenter_vertex"];
        id<MTLFunction> fs = [lib newFunctionWithName:@"pc_presenter_fragment"];
        if (vs == nil || fs == nil) { fprintf(stderr, "missing entry points\n"); return 1; }
        MTLRenderPipelineDescriptor *pd = [[MTLRenderPipelineDescriptor alloc] init];
        pd.vertexFunction = vs;
        pd.fragmentFunction = fs;
        pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        id<MTLRenderPipelineState> pipe = [device newRenderPipelineStateWithDescriptor:pd error:&err];
        if (pipe == nil) {
            fprintf(stderr, "pipeline: %s\n", [[err localizedDescription] UTF8String]);
            return 1;
        }
        MTLSamplerDescriptor *sd = [[MTLSamplerDescriptor alloc] init];
        sd.minFilter = MTLSamplerMinMagFilterNearest;
        sd.magFilter = MTLSamplerMinMagFilterNearest;
        sd.sAddressMode = MTLSamplerAddressModeClampToEdge;
        sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
        id<MTLSamplerState> sampler = [device newSamplerStateWithDescriptor:sd];

        MTLTextureDescriptor *idsc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                       width:1 height:1 mipmapped:NO];
        idsc.usage = MTLTextureUsageShaderRead;
        idsc.storageMode = MTLStorageModeShared;
        id<MTLTexture> input = [device newTextureWithDescriptor:idsc];
        uint8_t red[4] = {255, 0, 0, 255};
        [input replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:red bytesPerRow:4];

        MTLTextureDescriptor *odsc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                       width:4 height:4 mipmapped:NO];
        odsc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        odsc.storageMode = MTLStorageModeShared;
        id<MTLTexture> output = [device newTextureWithDescriptor:odsc];
        id<MTLCommandQueue> queue = [device newCommandQueue];
        id<MTLCommandBuffer> cmd = [queue commandBuffer];
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = output;
        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        pass.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 1.0);
        id<MTLRenderCommandEncoder> enc = [cmd renderCommandEncoderWithDescriptor:pass];
        [enc setRenderPipelineState:pipe];
        [enc setFragmentTexture:input atIndex:0];
        [enc setFragmentSamplerState:sampler atIndex:0];
        struct { float x0, y0, x1, y1; } rect = {-0.5f, -0.5f, 0.5f, 0.5f};
        [enc setFragmentBytes:&rect length:sizeof(rect) atIndex:1];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
        [cmd commit];
        [cmd waitUntilCompleted];
        if ([cmd status] != MTLCommandBufferStatusCompleted) {
            fprintf(stderr, "command buffer failed\n");
            return 1;
        }
        uint8_t got[4 * 4 * 4];
        memset(got, 0xAA, sizeof(got));
        [output getBytes:got bytesPerRow:4 * 4 fromRegion:MTLRegionMake2D(0, 0, 4, 4) mipmapLevel:0];
        for (int y = 0; y < 4; y++) {
            for (int x = 0; x < 4; x++) {
                const uint8_t *p = &got[(y * 4 + x) * 4];
                int center = (x == 1 || x == 2) && (y == 1 || y == 2);
                if (center) {
                    if (p[0] != 255 || p[1] != 0 || p[2] != 0 || p[3] != 255) {
                        fprintf(stderr, "center (%d,%d) = %u,%u,%u,%u\n", x, y, p[0], p[1], p[2], p[3]);
                        return 1;
                    }
                } else if (p[0] != 0 || p[1] != 0 || p[2] != 0 || p[3] != 255) {
                    fprintf(stderr, "bar (%d,%d) = %u,%u,%u,%u\n", x, y, p[0], p[1], p[2], p[3]);
                    return 1;
                }
            }
        }
        puts("pc-metal-offscreen: PASS");
    }
    return 0;
}
'''


def test_offscreen_metal_shader_render_and_readback(tmp_path):
    """Compile our MSL to .metallib, draw the fullscreen triangle into a 4x4 offscreen target with black bars,
    and read it back: verifies the shader, nearest sampling, rect mapping and clear colour headlessly."""
    if CLANG is None or CLANGXX is None:
        pytest.skip("no clang/clang++")
    metallib = tmp_path / "presenter.metallib"
    r = run([str(ROOT / ".venv/bin/python"), str(BUILD_SHADER), str(SHADER), str(metallib)])
    assert r.returncode == 0, r.stdout + r.stderr
    if metallib.stat().st_size == 0:
        pytest.skip("Metal command-line toolchain unavailable")
    src = tmp_path / "offscreen.mm"
    src.write_text(OFFSCREEN_PROBE)
    exe = tmp_path / "offscreen"
    r = run([CLANGXX, "-std=gnu++17", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-objc-arc",
             "-mmacosx-version-min=11.0", str(src), *METAL_LIBS, "-o", str(exe)])
    assert r.returncode == 0, r.stderr
    p = run([str(exe), str(metallib)])
    if p.returncode == 77:
        pytest.skip("no Metal device available on this host")
    assert p.returncode == 0, p.stdout + p.stderr
    assert "pc-metal-offscreen: PASS" in p.stdout


FSR_OFFSCREEN_PROBE = r"""
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct Params { float input_w, input_h, output_w, output_h, sharpness, pad; };

static int run_case(id<MTLDevice> dev, id<MTLRenderPipelineState> easu, id<MTLRenderPipelineState> rcas,
                    id<MTLSamplerState> samp, id<MTLCommandQueue> queue,
                    const uint8_t *src, uint32_t sw, uint32_t sh, uint32_t ow, uint32_t oh, uint8_t *got) {
    MTLTextureDescriptor *itd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:sw height:sh mipmapped:NO];
    itd.usage = MTLTextureUsageShaderRead;
    itd.storageMode = MTLStorageModeShared;
    id<MTLTexture> in = [dev newTextureWithDescriptor:itd];
    [in replaceRegion:MTLRegionMake2D(0, 0, sw, sh) mipmapLevel:0 withBytes:src bytesPerRow:sw * 4];
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:ow height:oh mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    td.storageMode = MTLStorageModeShared;
    id<MTLTexture> mid = [dev newTextureWithDescriptor:td];
    id<MTLTexture> out = [dev newTextureWithDescriptor:td];
    id<MTLCommandBuffer> cmd = [queue commandBuffer];
    struct Params p = {(float)sw, (float)sh, (float)ow, (float)oh, 1.0f, 0.0f};
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = mid;
    rp.colorAttachments[0].loadAction = MTLLoadActionDontCare;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> enc = [cmd renderCommandEncoderWithDescriptor:rp];
    [enc setRenderPipelineState:easu];
    [enc setFragmentBytes:&p length:sizeof(p) atIndex:0];
    [enc setFragmentTexture:in atIndex:0];
    [enc setFragmentSamplerState:samp atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    p.input_w = (float)ow; p.input_h = (float)oh;
    rp.colorAttachments[0].texture = out;
    enc = [cmd renderCommandEncoderWithDescriptor:rp];
    [enc setRenderPipelineState:rcas];
    [enc setFragmentBytes:&p length:sizeof(p) atIndex:0];
    [enc setFragmentTexture:mid atIndex:0];
    [enc setFragmentSamplerState:samp atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cmd commit];
    [cmd waitUntilCompleted];
    if ([cmd status] != MTLCommandBufferStatusCompleted) return 1;
    [out getBytes:got bytesPerRow:ow * 4 fromRegion:MTLRegionMake2D(0, 0, ow, oh) mipmapLevel:0];
    [in release]; [mid release]; [out release];
    return 0;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc != 2) return 2;
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (dev == nil) return 77;
        NSError *err = nil;
        id<MTLLibrary> lib = [dev newLibraryWithFile:[NSString stringWithUTF8String:argv[1]] error:&err];
        if (lib == nil) { fprintf(stderr, "library: %s\n", [[err localizedDescription] UTF8String]); return 1; }
        id<MTLFunction> vs = [lib newFunctionWithName:@"pc_upscaler_vertex"];
        id<MTLFunction> fe = [lib newFunctionWithName:@"pc_fsr_easu_fragment"];
        id<MTLFunction> fr = [lib newFunctionWithName:@"pc_fsr_rcas_fragment"];
        if (vs == nil || fe == nil || fr == nil) { fprintf(stderr, "missing upscaler entry points\n"); return 1; }
        MTLRenderPipelineDescriptor *pd = [[MTLRenderPipelineDescriptor alloc] init];
        pd.vertexFunction = vs;
        pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        pd.fragmentFunction = fe;
        id<MTLRenderPipelineState> pe = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
        if (pe == nil) { fprintf(stderr, "easu pipeline: %s\n", [[err localizedDescription] UTF8String]); return 1; }
        pd.fragmentFunction = fr;
        id<MTLRenderPipelineState> pr = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
        if (pr == nil) { fprintf(stderr, "rcas pipeline: %s\n", [[err localizedDescription] UTF8String]); return 1; }
        MTLSamplerDescriptor *sd = [[MTLSamplerDescriptor alloc] init];
        sd.minFilter = MTLSamplerMinMagFilterNearest;
        sd.magFilter = MTLSamplerMinMagFilterNearest;
        sd.sAddressMode = MTLSamplerAddressModeClampToEdge;
        sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
        id<MTLSamplerState> samp = [dev newSamplerStateWithDescriptor:sd];
        id<MTLCommandQueue> queue = [dev newCommandQueue];
        uint8_t got[16 * 16 * 4];
        uint8_t quad[4 * 4 * 4];
        for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) {
            uint8_t *c = &quad[(y * 4 + x) * 4];
            int right = x >= 2, bottom = y >= 2;
            c[0] = (!right && !bottom) ? 255 : (right && bottom ? 255 : 0);
            c[1] = (right && !bottom) ? 255 : (right && bottom ? 255 : 0);
            c[2] = (!right && bottom) ? 255 : (right && bottom ? 255 : 0);
            c[3] = 255;
        }
        if (run_case(dev, pe, pr, samp, queue, quad, 4, 4, 8, 8, got) != 0) return 1;
        for (int i = 0; i < 8 * 8; i++) if (got[i * 4 + 3] != 255) { fprintf(stderr, "bad alpha at %d\n", i); return 1; }
        const uint8_t *tl = &got[(0 * 8 + 0) * 4], *tr = &got[(0 * 8 + 7) * 4];
        const uint8_t *bl = &got[(7 * 8 + 0) * 4], *br = &got[(7 * 8 + 7) * 4];
        if (!(tl[0] > 180 && tl[1] < 80 && tl[2] < 80)) { fprintf(stderr, "tl %u,%u,%u\n", tl[0], tl[1], tl[2]); return 1; }
        if (!(tr[1] > 180 && tr[0] < 80 && tr[2] < 80)) { fprintf(stderr, "tr %u,%u,%u\n", tr[0], tr[1], tr[2]); return 1; }
        if (!(bl[2] > 180 && bl[0] < 80 && bl[1] < 80)) { fprintf(stderr, "bl %u,%u,%u\n", bl[0], bl[1], bl[2]); return 1; }
        if (!(br[0] > 180 && br[1] > 180 && br[2] > 180)) { fprintf(stderr, "br %u,%u,%u\n", br[0], br[1], br[2]); return 1; }
        uint8_t solid[2 * 2 * 4];
        for (int i = 0; i < 4; i++) { solid[i * 4] = 40; solid[i * 4 + 1] = 80; solid[i * 4 + 2] = 120; solid[i * 4 + 3] = 255; }
        if (run_case(dev, pe, pr, samp, queue, solid, 2, 2, 8, 8, got) != 0) return 1;
        for (int i = 0; i < 8 * 8; i++) {
            const uint8_t *c = &got[i * 4];
            if (c[0] < 38 || c[0] > 42 || c[1] < 78 || c[1] > 82 || c[2] < 118 || c[2] > 122 || c[3] != 255) {
                fprintf(stderr, "solid pixel %d = %u,%u,%u,%u\n", i, c[0], c[1], c[2], c[3]); return 1;
            }
        }
        puts("pc-metal-fsr-offscreen: PASS");
        [pe release]; [pr release]; [samp release]; [queue release]; [vs release]; [fe release]; [fr release]; [lib release]; [dev release];
    }
    return 0;
}
"""


def test_offscreen_fsr1_easu_rcas_render_and_readback(tmp_path):
    """Compile upscaler.metal, run EASU (4x4 -> 8x8) then RCAS (8x8) offscreen and read it back: quadrants keep their
    colours, alpha is 255 and a solid colour stays solid through both FSR 1 passes."""
    if CLANG is None or CLANGXX is None:
        pytest.skip("no clang/clang++")
    metallib = tmp_path / "upscaler.metallib"
    r = run([str(ROOT / ".venv/bin/python"), str(BUILD_SHADER), str(UPSCALER_SHADER), str(metallib)])
    assert r.returncode == 0, r.stdout + r.stderr
    if metallib.stat().st_size == 0:
        pytest.skip("Metal command-line toolchain unavailable")
    src = tmp_path / "fsr_offscreen.mm"
    src.write_text(FSR_OFFSCREEN_PROBE)
    exe = tmp_path / "fsr_offscreen"
    r = run([CLANGXX, "-std=gnu++17", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-objc-arc",
             "-mmacosx-version-min=11.0", str(src), *METAL_LIBS, "-o", str(exe)])
    assert r.returncode == 0, r.stderr
    p = run([str(exe), str(metallib)])
    if p.returncode == 77:
        pytest.skip("no Metal device available on this host")
    assert p.returncode == 0, p.stdout + p.stderr
    assert "pc-metal-fsr-offscreen: PASS" in p.stdout


METALFX_PROBE = r"""
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (dev == nil) { puts("pc-metal-metalfx: no device"); return 77; }
        if (@available(macOS 13.0, *)) {
            if (![MTLFXSpatialScalerDescriptor supportsDevice:dev]) {
                puts("pc-metal-metalfx: unavailable");
                [dev release];
                return 0;
            }
            MTLFXSpatialScalerDescriptor *d = [[MTLFXSpatialScalerDescriptor alloc] init];
            d.colorTextureFormat = MTLPixelFormatRGBA8Unorm;
            d.outputTextureFormat = MTLPixelFormatRGBA8Unorm;
            d.inputWidth = 4; d.inputHeight = 4;
            d.outputWidth = 8; d.outputHeight = 8;
            d.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual;
            id<MTLFXSpatialScaler> scaler = [d newSpatialScalerWithDevice:dev];
            [d release];
            if (scaler == nil) { fprintf(stderr, "no spatial scaler\n"); return 1; }
            MTLTextureDescriptor *itd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:4 height:4 mipmapped:NO];
            itd.usage = MTLTextureUsageShaderRead;
            itd.storageMode = MTLStorageModeShared;
            id<MTLTexture> in = [dev newTextureWithDescriptor:itd];
            uint8_t src[4 * 4 * 4];
            for (int i = 0; i < 16; i++) { src[i * 4] = 200; src[i * 4 + 1] = 100; src[i * 4 + 2] = 50; src[i * 4 + 3] = 255; }
            [in replaceRegion:MTLRegionMake2D(0, 0, 4, 4) mipmapLevel:0 withBytes:src bytesPerRow:16];
            MTLTextureDescriptor *otd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:8 height:8 mipmapped:NO];
            otd.usage = scaler.outputTextureUsage;
            otd.storageMode = MTLStorageModePrivate;
            id<MTLTexture> out = [dev newTextureWithDescriptor:otd];
            if (out == nil) { fprintf(stderr, "no output texture\n"); return 1; }
            id<MTLCommandQueue> q = [dev newCommandQueue];
            id<MTLCommandBuffer> cmd = [q commandBuffer];
            scaler.colorTexture = in;
            scaler.inputContentWidth = 4;
            scaler.inputContentHeight = 4;
            scaler.outputTexture = out;
            [scaler encodeToCommandBuffer:cmd];
            MTLTextureDescriptor *rtd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:8 height:8 mipmapped:NO];
            rtd.usage = MTLTextureUsageShaderRead;
            rtd.storageMode = MTLStorageModeShared;
            id<MTLTexture> rb = [dev newTextureWithDescriptor:rtd];
            id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
            [blit copyFromTexture:out sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                        sourceSize:MTLSizeMake(8, 8, 1) toTexture:rb destinationSlice:0 destinationLevel:0
                   destinationOrigin:MTLOriginMake(0, 0, 0)];
            [blit endEncoding];
            [cmd commit];
            [cmd waitUntilCompleted];
            if ([cmd status] != MTLCommandBufferStatusCompleted) { fprintf(stderr, "MetalFX command failed\n"); return 1; }
            uint8_t got[8 * 8 * 4];
            [rb getBytes:got bytesPerRow:32 fromRegion:MTLRegionMake2D(0, 0, 8, 8) mipmapLevel:0];
            const uint8_t *c = &got[(4 * 8 + 4) * 4];
            if (c[3] != 255 || c[0] < 150 || c[1] < 50 || c[2] < 20) {
                fprintf(stderr, "MetalFX pixel = %u,%u,%u,%u\n", c[0], c[1], c[2], c[3]);
                return 1;
            }
            puts("pc-metal-metalfx: PASS");
            [in release]; [out release]; [rb release]; [q release]; [scaler release];
            [dev release];
            return 0;
        }
        puts("pc-metal-metalfx: unavailable");
        [dev release];
    }
    return 0;
}
"""


def test_metalfx_spatial_capability_and_offscreen_encode(tmp_path):
    """Compile and run a weak-linked MetalFX probe: on macOS 13+ with supportsDevice: create a 4x4 -> 8x8 spatial
    scaler, encode one frame offscreen and read it back; on older/unsupported systems it must exit cleanly."""
    if CLANGXX is None:
        pytest.skip("no clang++")
    src = tmp_path / "mfx_probe.mm"
    src.write_text(METALFX_PROBE)
    exe = tmp_path / "mfx_probe"
    r = run([CLANGXX, "-std=gnu++17", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-objc-arc",
             "-mmacosx-version-min=11.0", str(src), "-framework", "Metal", "-framework", "MetalFX",
             "-framework", "Foundation", "-Wl,-weak_framework,MetalFX", "-o", str(exe)])
    assert r.returncode == 0, r.stderr
    p = run([str(exe)])
    if p.returncode == 77:
        pytest.skip("no Metal device available on this host")
    assert p.returncode == 0, p.stdout + p.stderr
    assert "pc-metal-metalfx: PASS" in p.stdout or "pc-metal-metalfx: unavailable" in p.stdout


METALFX_TEMPORAL_PROBE = r"""
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (dev == nil) { puts("pc-metal-mfxt: no device"); return 77; }
        if (@available(macOS 13.0, *)) {
            if (![MTLFXTemporalScalerDescriptor supportsDevice:dev]) {
                puts("pc-metal-mfxt: unavailable");
                [dev release];
                return 0;
            }
            MTLFXTemporalScalerDescriptor *d = [[MTLFXTemporalScalerDescriptor alloc] init];
            d.colorTextureFormat = MTLPixelFormatRGBA8Unorm;
            d.outputTextureFormat = MTLPixelFormatRGBA8Unorm;
            d.depthTextureFormat = MTLPixelFormatDepth32Float;
            d.motionTextureFormat = MTLPixelFormatRGBA16Float;
            d.inputWidth = 16; d.inputHeight = 12;
            d.outputWidth = 32; d.outputHeight = 24;
            d.autoExposureEnabled = NO;
            if (@available(macOS 14.4, *)) {
                d.reactiveMaskTextureEnabled = YES;
                d.reactiveMaskTextureFormat = MTLPixelFormatR8Unorm;
            }
            id<MTLFXTemporalScaler> scaler = [d newTemporalScalerWithDevice:dev];
            [d release];
            if (scaler == nil) { fprintf(stderr, "no temporal scaler\n"); [dev release]; return 1; }

            MTLTextureDescriptor *ctd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:16 height:12 mipmapped:NO];
            ctd.usage = MTLTextureUsageShaderRead | scaler.colorTextureUsage; ctd.storageMode = MTLStorageModeShared;
            id<MTLTexture> color = [dev newTextureWithDescriptor:ctd];
            uint8_t cbuf[16 * 12 * 4];
            for (int i = 0; i < 16 * 12; i++) { cbuf[i*4] = 200; cbuf[i*4+1] = 100; cbuf[i*4+2] = 50; cbuf[i*4+3] = 255; }
            [color replaceRegion:MTLRegionMake2D(0,0,16,12) mipmapLevel:0 withBytes:cbuf bytesPerRow:64];

            MTLTextureDescriptor *dtd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float width:16 height:12 mipmapped:NO];
            dtd.usage = MTLTextureUsageShaderRead | scaler.depthTextureUsage; dtd.storageMode = MTLStorageModeShared;
            id<MTLTexture> depth = [dev newTextureWithDescriptor:dtd];
            float dbuf[16 * 12]; for (int i = 0; i < 16 * 12; i++) dbuf[i] = 0.5f;
            [depth replaceRegion:MTLRegionMake2D(0,0,16,12) mipmapLevel:0 withBytes:dbuf bytesPerRow:64];

            MTLTextureDescriptor *mtd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float width:16 height:12 mipmapped:NO];
            mtd.usage = MTLTextureUsageShaderRead | scaler.motionTextureUsage; mtd.storageMode = MTLStorageModeShared;
            id<MTLTexture> motion = [dev newTextureWithDescriptor:mtd];
            uint16_t mbuf[16 * 12 * 4]; memset(mbuf, 0, sizeof(mbuf));
            [motion replaceRegion:MTLRegionMake2D(0,0,16,12) mipmapLevel:0 withBytes:mbuf bytesPerRow:16 * 8];

            id<MTLTexture> reactive = nil;
            if (@available(macOS 14.4, *)) {
                MTLTextureDescriptor *rtd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR8Unorm width:16 height:12 mipmapped:NO];
                rtd.usage = MTLTextureUsageShaderRead; rtd.storageMode = MTLStorageModeShared;
                reactive = [dev newTextureWithDescriptor:rtd];
                uint8_t rbuf[16 * 12]; memset(rbuf, 0, sizeof(rbuf));
                [reactive replaceRegion:MTLRegionMake2D(0,0,16,12) mipmapLevel:0 withBytes:rbuf bytesPerRow:16];
            }
            MTLTextureDescriptor *otd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:32 height:24 mipmapped:NO];
            otd.usage = scaler.outputTextureUsage | MTLTextureUsageShaderRead; otd.storageMode = MTLStorageModePrivate;
            id<MTLTexture> out = [dev newTextureWithDescriptor:otd];
            id<MTLCommandQueue> q = [dev newCommandQueue];
            if (color == nil || depth == nil || motion == nil || out == nil) { fprintf(stderr, "texture setup failed\n"); return 1; }
            for (int frame = 0; frame < 2; frame++) {
                id<MTLCommandBuffer> cmd = [q commandBuffer];
                scaler.colorTexture = color;
                scaler.depthTexture = depth;
                scaler.motionTexture = motion;
                if (@available(macOS 14.4, *)) {
                    if (reactive != nil) scaler.reactiveMaskTexture = reactive;
                }
                scaler.inputContentWidth = 16;
                scaler.inputContentHeight = 12;
                scaler.outputTexture = out;
                scaler.motionVectorScaleX = 1.0f;
                scaler.motionVectorScaleY = 1.0f;
                scaler.jitterOffsetX = 0.0f;
                scaler.jitterOffsetY = 0.0f;
                scaler.reset = frame == 0 ? YES : NO;
                [scaler encodeToCommandBuffer:cmd];
                [cmd commit];
                [cmd waitUntilCompleted];
                if ([cmd status] != MTLCommandBufferStatusCompleted) {
                    fprintf(stderr, "temporal frame %d failed: %s\n", frame,
                            [cmd error] ? [[[cmd error] localizedDescription] UTF8String] : "unknown");
                    return 1;
                }
            }
            id<MTLCommandBuffer> rbcmd = [q commandBuffer];
            MTLTextureDescriptor *rtd2 = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:32 height:24 mipmapped:NO];
            rtd2.usage = MTLTextureUsageShaderRead; rtd2.storageMode = MTLStorageModeShared;
            id<MTLTexture> rb = [dev newTextureWithDescriptor:rtd2];
            id<MTLBlitCommandEncoder> blit = [rbcmd blitCommandEncoder];
            [blit copyFromTexture:out sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
                        sourceSize:MTLSizeMake(32,24,1) toTexture:rb destinationSlice:0 destinationLevel:0
                  destinationOrigin:MTLOriginMake(0,0,0)];
            [blit endEncoding];
            [rbcmd commit];
            [rbcmd waitUntilCompleted];
            uint8_t got[32 * 24 * 4];
            [rb getBytes:got bytesPerRow:32 * 4 fromRegion:MTLRegionMake2D(0,0,32,24) mipmapLevel:0];
            const uint8_t *c = &got[(12 * 32 + 16) * 4];
            if (c[3] != 255 || c[0] < 150 || c[1] < 60 || c[2] < 20) {
                fprintf(stderr, "temporal pixel = %u,%u,%u,%u\n", c[0], c[1], c[2], c[3]);
                return 1;
            }
            puts("pc-metal-mfxt: PASS");
            [color release]; [depth release]; [motion release];
            if (reactive != nil) [reactive release];
            [out release]; [rb release]; [q release]; [scaler release];
            [dev release];
            return 0;
        }
        puts("pc-metal-mfxt: unavailable");
        [dev release];
    }
    return 0;
}
"""


def test_metalfx_temporal_capability_and_offscreen_encode(tmp_path):
    """Weak-linked MetalFX Temporal probe: on macOS 13+ with supportsDevice create a 16x12 -> 32x24 temporal scaler
    with depth/motion (and reactive mask on 14.4+), encode two frames offscreen and read back the colour; on older or
    unsupported systems it exits cleanly."""
    if CLANGXX is None:
        pytest.skip("no clang++")
    src = tmp_path / "mfxt_probe.mm"
    src.write_text(METALFX_TEMPORAL_PROBE)
    exe = tmp_path / "mfxt_probe"
    r = run([CLANGXX, "-std=gnu++17", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-objc-arc",
             "-mmacosx-version-min=11.0", str(src), "-framework", "Metal", "-framework", "MetalFX",
             "-framework", "Foundation", "-Wl,-weak_framework,MetalFX", "-o", str(exe)])
    assert r.returncode == 0, r.stderr
    p = run([str(exe)])
    if p.returncode == 77:
        pytest.skip("no Metal device available on this host")
    assert p.returncode == 0, p.stdout + p.stderr
    assert "pc-metal-mfxt: PASS" in p.stdout or "pc-metal-mfxt: unavailable" in p.stdout
