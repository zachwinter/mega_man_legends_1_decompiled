# Playing on macOS

This page covers the macOS player paths, disc selection, command-line overrides and backups, and the `.app` bundle.
For prerequisites, the Linux-generated metadata snapshot, building on macOS, the release package and Linux-only
tasks, see [Building and playing on macOS](building-macos.md). The launcher pages, config keys, controls and
troubleshooting in [Playing on Linux](playing.md) apply to macOS too; the only difference is where player settings
and cards live by default.

## Building, testing and smoke checks

On macOS build the PC port with `make mac` (Apple clang/Mach-O, arm64 by default); it automatically uses
`config/ps1_metadata.us.json` when present, or you can point `tools/pc/configure_pc.py --metadata` at it as
described in [pc-metadata.md](pc-metadata.md). Add `MAC_ARCH=x86_64` for an Intel tree or `MAC_ARCH=universal`
(or `make mac-universal`) for a universal arm64+x86_64 build/lipo/app bundle; see
[Building on macOS](building-macos.md#architectures-and-the-universal-build-issue-24). The full setup guide is in
[Building and playing on macOS](building-macos.md). `make mac-test` runs the macOS runtime/unit pytest group (no disc,
PS1 artifacts or game data; tests needing optional clang++/SDL3 skip), and `make mac-smoke DISC=/path/to/image`
runs a headless boot check through the built `build/pc/pc_game` and `tools/pc/game_run.py` on your own
CUE/BIN or CHD. `make mac-smoke` accepts `DISC`, `PRESS`, `PRESS_FILE`, `FRAMES`, `TIMEOUT`, `TRACE=1`,
`DUMP`, `LOG` and `MAC_SMOKE_ARGS`; it refuses a missing disc or program with exit 2 and writes only under
`build/` (default log `build/pc/mac-smoke/pc_game.log`). See the [command reference](commands.md#macos-support-issue-13)
for options and exit codes.

| Area | macOS support |
|---|---|
| `make mac`, `make mac-universal`, `make mac-app`, `make dist-macos`, `make mac-test`, `make mac-smoke`, native `pc_game`/launcher and player paths | Supported on macOS arm64 by default and universal arm64+x86_64 (details in [commands.md](commands.md)); Intel GPU/MetalFX runtime behaviour is covered by policy tests, not local Intel hardware |
| `make check`, the PS1 matching build (`make`, `make disc`, `make expected`), snapshot generation (`tools/pc/ps1_metadata.py`), extraction/verification, `make pc-test`/`pc_functest`, `make pc-check`/`make hygiene`, `make pc-san`/`pc-san-test` (not verified on macOS) | Linux x86-64 host only (or a Linux container/MJS job) |
| Redux oracle tools (`make redux`, `make smoke`, `pc-vram`, `pc-gte`, `pc-cd`, `pc-xa`, `pc-data`, `pc-gtelib`, `pc-libcard`, `pc-card-image`, `pc-gtemat`, `redux_*`) and `tools/ci_local.sh`/MJS jobs | Linux x86-64 host only; `tools/mjs/Containerfile` is the Linux image |

## App bundle

Build the bundle with `make mac-app` (it runs `make mac` first, using the metadata snapshot when present) or
directly with the tool once a PC build exists (see
[Building and playing on macOS](building-macos.md#build-on-macos)):

```sh
make mac-app
# or, with a PC build already present:
.venv/bin/python tools/pc/macos_app.py --version 1.0
```

The output is `build/pc/Mega Man Legends.app` (arm64) or `build/pc-universal/Mega Man Legends.app` with
`MAC_ARCH=universal` / `make mac-universal`. `tools/pc/macos_app.py` copies the built program into
`Contents/MacOS/pc_game` (it prefers `release/pc_game` when present, else `pc_game`, so the release
program that holds no checkout path is used automatically; `--build-dir build/pc-universal` selects the universal
tree), writes `Contents/Info.plist` (`CFBundleIdentifier` =
`org.mml1.MegaManLegends`, `CFBundleName`/`CFBundleDisplayName` = `Mega Man Legends`, executable `pc_game`, version,
minimum macOS 11.0, `NSHighResolutionCapable`, `LSApplicationCategoryType` = `public.app-category.games`, and
`CFBundleIconFile` = `AppIcon`), and writes `Contents/Resources/AppIcon.icns`. `--arch universal` checks before
signing that the lipo'd executable has both arm64 and x86_64 slices (a thin program is refused), and ad-hoc
signing runs after the lipo copy; `--check APP --arch universal` verifies both slices of an existing bundle. The icon is generated from the project's
own desktop icon drawing (`pc_desktop_icon_pixels`: white MML1 on a cyan rounded square) as a 16–1024 px iconset, with
`iconutil` when available and a pure-Python ICNS writer otherwise; no external art or game data is included. When
`codesign` is installed the tool ad-hoc signs and verifies the bundle (`codesign --force --deep --sign -`);
`--no-sign` skips signing and `--icns-method python` forces the fallback writer. `MAC_APP_VERSION` (or `--version`) sets
the bundle version, and `--min-system-version` sets `LSMinimumSystemVersion` (default `11.0`). `--out DIR` or an
`--out ...app` path selects the output location; `--check APP` verifies an existing bundle.

## Launching the app bundle

Double-click `Mega Man Legends.app` in Finder (or `open "build/pc/Mega Man Legends.app"`). With no arguments the program
runs in player mode and opens the launcher by default, where **Disc** opens the native file picker for your CHD or
BIN/CUE image (or pick a recent one). **Start** saves the absolute disc path to the config under Application Support
and starts the game. If **Skip launcher on startup** is enabled, a normal launch starts the configured disc directly;
hold Shift at launch or run `Contents/MacOS/pc_game --launcher` to force the launcher. With no disc configured, the
first-run message names the config file and how to set `disc=` or pass `--chd`/`--cue`.

The bundle contains no disc image and needs no write access of its own: disc and card paths come from the config
(`~/Library/Application Support/Mega Man Legends PC/`, or an absolute `XDG_CONFIG_HOME`/`XDG_DATA_HOME` override), so
running from Finder, from `/Applications`, or from outside the checkout uses the same paths as running `pc_game`
directly (see below). Relative `disc=` or card paths in the config resolve from the config file's directory. To override
for one launch, pass arguments through `open` or run the bundle executable directly:

```sh
open "build/pc/Mega Man Legends.app" --args --play --chd /path/to/MEGAMAN_LEGENDS.chd
"build/pc/Mega Man Legends.app/Contents/MacOS/pc_game" --launcher --chd /path/to/MEGAMAN_LEGENDS.chd
```

## Code signing and distribution

`make mac-app` ad-hoc signs for local use. Distributing the bundle to other Macs requires an Apple Developer ID
Application certificate, hardened runtime, a secure timestamp and notarization; no keys, certificates or notarization
profiles are stored in this repository. The tool accepts `--sign-identity 'Developer ID Application: ...'` to run the
`codesign` step with `--options runtime --timestamp` instead of ad-hoc signing (it does not notarize).
`make dist-macos` verifies the ad-hoc or Developer ID signature when `codesign` is present (pass `--no-sign` or
`--sign-identity` through `DIST_MACOS_ARGS`), but it does not notarize: public distribution still requires the release owner
to run notarization with their own keychain profile, for example:

```sh
codesign --force --deep --options runtime --timestamp --sign "Developer ID Application: NAME (TEAMID)" "Mega Man Legends.app"
ditto -c -k --keepParent "Mega Man Legends.app" "Mega Man Legends.app.zip"
xcrun notarytool submit "Mega Man Legends.app.zip" --keychain-profile "AC_PASSWORD_PROFILE" --wait
xcrun stapler staple "Mega Man Legends.app"
spctl --assess --type execute --verbose=4 "Mega Man Legends.app"
```

`make dist-macos` (issue #15) builds the release zip `build/dist/mml-pc-<version>-macos-arm64.zip` around this bundle
(default `MAC_ARCH=arm64`), or `build/dist/mml-pc-<version>-macos-universal.zip` with `MAC_ARCH=universal` (or
`make dist-macos-universal`), adding `THIRD_PARTY_NOTICES.txt`, `LICENSE` and `README-FIRST.txt`; the tool validates
the Mach-O executable/architecture (both arm64 and x86_64 for universal), the bundle, the third-party notices from the
Mach-O link map and the code signature when present. See the
[release package section](building-macos.md#release-package-signing-and-notarization) of the macOS guide for the full
release procedure.

## Config and saves

On macOS the player files live in the standard Application Support folder for the app:

- Config: `~/Library/Application Support/Mega Man Legends PC/config.ini`
- Card 1: `~/Library/Application Support/Mega Man Legends PC/card1.mcd`
- Card 2 (when enabled): `~/Library/Application Support/Mega Man Legends PC/card2.mcd`

The config folder is created when you first save from the launcher or start directly; a blank card
file is created when the persistent card is first opened. The game opens the disc image read-only.
Disc and card paths in the config file that are not absolute are resolved from the config directory,
so relative paths stay inside `~/Library/Application Support/Mega Man Legends PC/`.

An absolute `XDG_CONFIG_HOME` or `XDG_DATA_HOME` overrides its own default root on macOS too, for
tests or portable setups. Those roots keep the Linux layout: `$XDG_CONFIG_HOME/mml-pc/config.ini`
and `$XDG_DATA_HOME/mml-pc/card1.mcd` (and `card2.mcd`). Empty or relative XDG values are ignored
and use the native Application Support location. The two variables are independent: setting only
one moves only that file group. `HOME` must be absolute when the native location is used.

## Provisional Metal presenter (issue #18)

The default picture path is unchanged: the software GPU picture goes through the existing SDL3
`SDL_Renderer` window (`pc_game: video=cocoa renderer=metal` or another SDL renderer driver).
A provisional, opt-in Metal presenter is available on macOS for testing before the 2.0 in-game
options menu exists (design: [renderer-macos.md](design-2.0/renderer-macos.md)):

```sh
build/pc/pc_game --play --cue /path/to/MML.cue --presenter metal
# or in config.ini under [display]: presenter=metal  (default: auto)
```

`--presenter auto|sdl|metal` overrides the config key for one run; `auto` (the default) and
`sdl` keep the original SDL_Renderer path. `metal` creates an `SDL_WINDOW_METAL` window with
high-pixel-density backing, renders the software GPU display area (320x240 or other display
area) through our MSL fullscreen-quad pipeline into a `CAMetalLayer` drawable, and presents at
the same absolute 60 Hz pacing (`--test-late`, `--perf-log`, `--frames` and fullscreen/F11 work
unchanged). The picture keeps the existing nearest/linear filter and 4:3/integer/stretch fit
(black bars are the render pass clear); the drawable follows window resize and Retina backing
pixels. No CPU-GPU readback happens during play.

Startup logs the selected device and MetalFX capability probe:

```
pc_game: video=cocoa presenter=metal device=Apple M1 Max family=metal4 arch=arm64 gpu=apple metal_fx_spatial=1 metal_fx_temporal=1 metal_fx_temporal_reactive=1 max_gpu_scale=8
```

If Metal or the window/pipeline cannot start, `pc_game` prints a warning and falls back to the
existing SDL_Renderer path. The capability probe also reports `architecture`/`gpu_kind` and the conservative R1
scale cap in `pc_metal_query_caps` and `pc_metal_query_upscaler_caps`. On macOS 11/12, or on an Intel GPU,
MetalFX Spatial/Temporal are greyed out with a reason (`needs macOS 13 or later` / `MetalFX is not supported on
Intel GPUs` / `graphics device does not support MetalFX`), while the base Metal presenter and FSR 1 still work.
On an x86_64 slice under Rosetta the capability probe reports `arch=x86_64`; a real Intel GPU is the one case
that cannot be runtime-validated on an Apple-silicon host. The build precompiles `src/pc/gpu/metal/presenter.metal` to
`build/pc/presenter.metallib` (the presenter also embeds the same MSL source as a runtime
fallback, so the `.app` bundle needs no extra file). MetalFX is weak-linked and queried with
`@available(macOS 13.0, *)` plus `supportsDevice:`; full MetalFX spatial/temporal scaling is
issue #19, and macOS 11/12 show the MetalFX flags as 0 while the base Metal presenter still runs.
The option is provisional and will be replaced by the 2.0 graphics options menu.

## Provisional upscalers: FSR 1 and MetalFX Spatial (issue #19)

A post-processing/upscaler layer is available on the Metal presenter path, opt-in and off by
default so the existing SDL/software path and Metal output are unchanged when it is off:

```sh
build/pc/pc_game --play --cue /path/to/MML.cue --presenter metal --upscaler fsr1
build/pc/pc_game --play --cue /path/to/MML.cue --upscaler metalfx-spatial \
  --upscale-quality performance
# or in config.ini under [display]: upscaler=off|fsr1|metalfx-spatial|metalfx-temporal,
# upscale_quality=native|quality|balanced|performance|ultra-performance
```

`--upscaler` and `--upscale-quality` override the `[display]` keys (`upscaler`, default `off`;
`upscale_quality`, default `quality`). Selecting an upscaler with `presenter=auto` chooses the
Metal presenter on macOS; with `presenter=sdl` the upscaler is disabled with a warning. If the
selected upscaler is unavailable (for example MetalFX on macOS 11/12 or a GPU without MetalFX
support, or FSR 1 without a Metal device), startup logs the reason, disables upscaling, and
keeps the selected presenter running. Startup also logs the selected upscaler and quality.

- **FSR 1** (`fsr1`): the project's own MSL port of AMD FidelityFX Super Resolution 1 EASU
  (edge-adaptive spatial upsampling) and RCAS (robust contrast adaptive sharpening), run as
  Metal full-screen passes over the finished software picture and into the fit rectangle
  (`4:3`, `integer` or `stretch`), at the drawable's true backing-pixel resolution. The build
  precompiles `src/pc/gpu/metal/upscaler.metal` to `build/pc/upscaler.metallib` and the
  presenter also embeds the same MSL source as a runtime fallback, so the `.app` bundle needs
  no extra file. The shader carries AMD's MIT notice and `tools/pc/notices.py --platform macos`
  includes it in `THIRD_PARTY_NOTICES.txt`; no AMD file is fetched, copied or committed.
- **MetalFX Spatial** (`metalfx-spatial`): Apple's `MTLFXSpatialScaler`, created only on
  macOS 13+ after `@available(macOS 13.0, *)` and `supportsDevice:` checks (MetalFX is
  weak-linked, so macOS 11/12 keep running with the entry greyed out). It scales the finished
  picture into the fit rectangle at the drawable's backing resolution.

Quality scales are Native/AA 1.0x, Quality 1.5x, Balanced 1.7x, Performance 2.0x and Ultra
Performance 3.0x. With the current software picture and the R1 GPU renderer the internal picture
is the display area at the chosen R1 scale N (320x240 or the game's display area at N x N), so
the quality choice is accepted/logged while the capability query reports it fixed; wiring the
quality choice to a render-resolution policy is a follow-up. `pc_metal_query_upscaler_caps`
and `pc_upscaler_caps_init` expose every entry (including greyed FSR 2.3/3.1 and DLSS reasons, and
MetalFX Temporal with its OS/device/reactive-mask capability) for that menu. MetalFX Temporal is
described in the P6 section below.

## Provisional scaled GPU renderer: R1 (issue #20)

A provisional, opt-in Metal GPU renderer is available behind `--gpu-renderer metal` (or
`[display] gpu_renderer=metal`), default `soft` so the existing software GPU and SDL/software
path are unchanged when it is off:

```sh
build/pc/pc_game --play --cue /path/to/MML.cue --window --gpu-renderer metal --gpu-scale 4
# optional upscaling over the scaled GPU picture:
build/pc/pc_game --play --cue /path/to/MML.cue --window --gpu-renderer metal --gpu-scale 4 --upscaler fsr1
# or in config.ini under [display]: gpu_renderer=soft|metal, gpu_scale=1..8 (0 = default 4)
```

`gpu_scale` (N, 1..8, default 4) multiplies the 1024x512 VRAM render targets and is clamped at
startup by a pure-C device cap policy (`src/pc/gpu/cap_policy.{c,h}`): the device's 2D texture limit
(16384 Apple/AMD, 8192 Intel/unknown) and a working-set budget for the 12 bytes per scaled pixel of color/raw/depth
targets (Apple silicon keeps the existing 8x cap and min(recommended/4, 512 MiB) budget; Intel is conservatively
capped at 4x with min(recommended/8, 256 MiB); discrete/AMD at 6x with min(recommended/4, 384 MiB); a zero or
absurd working-set/texture limit is sanitized instead of becoming unlimited). Startup logs
`pc_game: gpu_renderer=metal scale=... requested=... [cap=...] policy_max=... [policy=...] device=...`, so the
effective cap and its reason are visible. If Metal still refuses a target allocation the renderer retries at a
lower scale down to 1x instead of crashing/OOMing; if even 1x fails it falls back to the software GPU. The iOS build
uses the same policy with conservative iPhone/iPad defaults and caps (2x default/4x max on iPhone, 3x/6x on iPad,
lower under Low Power Mode or thermal pressure, plus R2/temporal auxiliary budget); see
[Building and running on iOS](building-ios.md). The GPU renderer keeps a 1 MiB 1x CPU VRAM
shadow for uploads, fills, copies and the blocking mask rules, and issues the first GP0/GP1 slice
through the shared GPU front end (`src/pc/gpu/gpu_front.{c,h}`): fills/clear, flat/Gouraud/
textured polygons (4-bit and 8-bit CLUT, 15-bit direct), rectangles/sprites, lines/polylines,
A0h uploads, GP0(E1h..E6h) draw mode/texture window/area/offset/mask, and GP1 display
state/blank/display area including 24-bit packed display. The Metal presenter takes the scaled
VRAM picture at the drawable's Retina/backing size with the existing fit/filter/fullscreen and
resize handling; FSR 1 and MetalFX Spatial run over the scaled GPU display source when selected.

`metal` needs the Metal presenter; selecting it with `--presenter sdl` logs a warning and uses
the Metal presenter, and if Metal cannot start the program logs the reason and falls back to the
software GPU and the SDL path. The Metal GP0 path uses Metal's rasterizer rather than gpu_soft's
fixed-point rasterizer, so edges, exact half-texel texture ties and dithered Gouraud interpolation
can differ by a few pixels (the offscreen comparison test documents the tolerance); primitive
draws update the GPU render target and leave the 1x CPU shadow at its previous upload/fill/copy
contents until a VRAM-copy path is added in a follow-up. Headless runs and `--dump-gpu-at` keep
using the software GPU as the port authority. The option is provisional and will be replaced by
the 2.0 graphics options menu.

### R2 precise vertices and per-vertex depth (issue #21)

R2 is automatic when the R1 Metal renderer is active; the software renderer, 1.0 path and headless
runs do not change (the GTE hook table lives outside `ps1ram` and never writes game memory or GTE
results). The PC GTE (`src/pc/gte/gte.c`) records each SWC2 screen-word store's sub-pixel x/y
(projected in 16.16, before 11-bit clamping) and per-vertex size depth (SZ3) keyed by the host
address of the screen word, in a fixed 32768-entry table outside ps1ram. Entries live for the
current and previous game pass (advanced at the frame-loop top, so the ordering table drawn next
still finds its vertices); a manual copy/derive hook propagates the split-quad grids, model vertex
arrays and billboard extrapolation. The Metal decoder looks up each polygon vertex word: a hit uses
the sub-pixel position and its SZ3/65535 depth, a miss falls back to the integer screen word and
depth 1.0 (far). The depth attachment is Depth32Float at N x N VRAM size; Metal NDC z is 0 (near)
to 1 (far), matching Metal's clip-space convention. Depth compare is Always (colour keeps painter
order until the flicker options), depth writes are enabled. Sub-pixel jitter plumbing
(`pc_gte_vertex_set_jitter`, `pc_metal_gpu_set_jitter`) is applied in the renderer only, never to
GTE registers or game state; it defaults to 0. Offscreen Metal tests check precise-versus-fallback
geometry, the depth readback and the integer-fallback parity tolerance; the pure GTE test checks
table records, misses, manual copies, reset/frame generations, capacity and instrumentation.

### P5 flicker fixes: F1 near-plane clipping and F2 depth-tested opaque 3D (issue #22)

An opt-in "Fix flicker" option is available with the provisional R1 Metal GPU renderer and R2 precise
vertices; it is off by default and the software/headless/1.0 paths keep today's pixels and state:

```sh
build/pc/pc_game --play --cue /path/to/MML.cue --window --gpu-renderer metal --gpu-scale 4 --fix-flicker on
# or in config.ini under [display]: fix_flicker=off|on|f1|f2  (default off)
```

`--fix-flicker` overrides `fix_flicker`: `on` enables both fixes, `f1` only near-plane clipping, `f2`
only depth-tested opaque 3D and `off` disables them. The option needs the Metal R1 GPU renderer and
R2; on the software GPU, a platform without Metal, or with R2 disabled, startup logs the reason and
keeps the renderer running with the fixes disabled. Startup logs `pc_game: fix_flicker=... f1=...
f2=...` when active.

- **F2 depth-tested opaque 3D:** opaque 3D polygons whose vertices hit the R2 table are drawn with a
  depth compare of `LessEqual` (writes on) using each vertex's R2 depth; a small depth bias pulls
  depth-tested vertices toward the camera for decals/shadows. Semi-transparent polygons (GP0
  semi-transparency bit), 2D primitives and any polygon with an R2 miss keep the game's painter's
  order and do not read or write the depth attachment. With F2 off, the depth compare stays `Always`
  and the colour is unchanged from R2.
- **F1 near-plane clipping:** the PC-only `PC_HOOK` sites at the game's near reject tests (shadow
  quad under `0x30`, effect sprites/squares and model billboard under `0xC0`, model faces under
  `0xC1`), the one-sided tile winding reject in `Tile_draw`/`Tile_draw_subdivided` and saturated or
  oversized GP0 polygons record the R2 raw vertices and primitive words in a PC-side list (never in
  game memory or ordering tables). At the end of the `DrawOTag` walk the Metal backend clips each
  captured polygon against a near plane on the CPU using homogeneous camera-space coordinates (so a
  vertex behind the camera clips correctly, with perspective-correct UV/colour) and submits the
  resulting triangles through the normal Metal pipeline. Rejected/saturated polygons with an R2 miss
  stay dropped (the safe fallback). Effect/model line primitives and whole-model centre rejections
  are unchanged. Captures and clipping never write game memory; `--fix-flicker off` leaves every hook
  a no-op.
- **Integration and tests:** the fixes work with the R1 Metal sink, FSR 1/MetalFX Spatial, fullscreen,
  resize and the present pacing because they only add/modify primitives in the Metal backend's queued
  command list. `tests/test_pc_flicker.py` covers option defaults, rejection/classification and CPU
  clipping; `tests/test_pc_gpu_metal.py` adds offscreen F2 painter/depth/semi/2D and F1 clipped
  geometry checks; `tests/test_pc_gte_vertices.py` checks R2 homogeneous vertices and CPU projection.

### P6 MetalFX Temporal with motion vectors, jitter, and reactive mask (issue #23)

MetalFX Temporal is opt-in and off by default alongside FSR 1 and MetalFX Spatial; it requires the
R1 Metal GPU renderer with R2 precise vertices/depth (the software picture path, the software GPU
and the 1.0 options-off path are unchanged):

```sh
build/pc/pc_game --play --cue /path/to/MML.cue --window --gpu-renderer metal --gpu-scale 4 \
  --upscaler metalfx-temporal --upscale-quality quality
# or in config.ini under [display]:
#   gpu_renderer=metal, upscaler=metalfx-temporal, upscale_quality=quality
```

`upscaler=metalfx-temporal` is accepted by `--upscaler` and `[display]` alongside `off`, `fsr1`
and `metalfx-spatial`. It is macOS 13+ (`MTLFXTemporalScaler`, weak-linked and created only after
`@available(macOS 13.0, *)` plus `supportsDevice:`); on macOS 11/12, an unsupported device or an Intel GPU
(MetalFX is Apple-silicon-only in this port's capability policy) the capability entry is greyed with its reason, the
option is disabled with a logged reason, and the presenter stays on the safe path. The reactive mask is enabled only on macOS 14.4+ when the scaler
accepts it (`MTLFXTemporalScalerDescriptor.reactiveMaskTextureEnabled`, R8Unorm); on older systems
the scaler runs without the mask and the 2D/HUD pixels are kept on a zero-motion fallback. If the
R1 GPU renderer/R2 are not active (for example `gpu_renderer=soft`), startup logs that MetalFX
Temporal needs the Metal R1 renderer with R2 and disables upscaling; an encode failure falls back to
MetalFX Spatial (or plain presentation) with a logged message.

`upscale_quality` selects the temporal internal render resolution against the output fit rectangle
with the shared quality scales (Native/AA 1.0x, Quality 1.5x, Balanced 1.7x, Performance 2.0x,
Ultra Performance 3.0x: `pc_upscaler_quality_internal_size`), and startup/the first presented frame
log the internal and output sizes. The shared R2/R1 temporal inputs are:

- **Motion vectors:** a Metal input pass derives per-pixel camera motion by inverting each pixel's
  R2 depth with the current GTE camera matrix and projecting it with the previous pass's camera
  (the game's scratchpad camera matrix at 0x08 plus H/OFX/OFY), matching
  `pc_temporal_camera_motion`. Moving objects are keyed by `(object record, model vertex source)`
  in a bounded PC-side table (`pc_temporal_object_motion`; model draw hooks tag the R2 screen words);
  keyed hits override the camera vector per pixel, and history misses become reactive.
- **Jitter:** a Halton(2,3) sub-pixel offset (`pc_temporal_jitter_offset`) is applied only in the
  R1 Metal renderer vertex path via `pc_metal_gpu_set_jitter` (and passed as the scaler's
  `jitterOffsetX/Y`); GTE registers, game memory and game outputs are never changed. Option-off
  leaves jitter at zero.
- **Reactive mask / 2D:** the R1 render pass writes an auxiliary RGBA16Float texture alongside
  colour/depth: R2 misses, 2D rectangles/sprites/lines and moving-object history misses are reactive
  1.0, semi-transparent primitives 0.5, opaque R2 hits 0.0. On macOS 14.4+ this feeds MetalFX's
  reactive mask so text/HUD and missed motion do not smear; on older systems the HUD/2D auxiliary
  state is kept out of the motion override as far as the API allows (unverified visually).
- **History reset:** first frame, display-area change, scene/stage change, camera cut
  (`pc_temporal_camera_discontinuity`), CD/load checkpoints, renderer resets, window resize and
  upscaler option changes all invalidate history (`pc_temporal_state_begin_frame` /
  `temporal_pending_reset`). F1/F2 flicker options keep working because temporal only reads the
  same R1 colour/depth/aux textures.
- **Pacing:** the R1 renderer exposes a frame serial per flushed game pass
  (`pc_metal_gpu_frame_serial`); the second 60 Hz presentation of one 30 Hz game pass reuses the
  temporal output instead of advancing the scaler twice.
- **Diagnostics and tests:** startup logs `upscaler=metalfx-temporal temporal=1 reactive_mask=...`
  and the first presented frame logs `internal=WxH output=WxH reactive_mask=...`.
  `tests/test_pc_temporal.py` covers camera reprojection, jitter, resets, reactive classification
  and object keys; `tests/test_pc_presenter.py` covers option/quality/capability entries;
  `tests/test_pc_metal_macos.py` checks weak-linked temporal capability and an offscreen temporal
  encode/readback (colour, depth, motion, reactive mask on 14.4+); `tests/test_pc_gpu_metal.py`
  checks the R1 auxiliary texture (hit/2D/miss reactive values and keyed moving-object motion).
  Ghosting/reset quality in live scenes was not visually verified on the local disc smoke; judge it
  in windowed play and report specific cuts/text boxes if adjusting thresholds.

## Disc selection and CLI overrides

Run the built program with no arguments (using its absolute path if you are outside the checkout) to
open the launcher and choose your CHD or BIN/CUE image under **Disc**:

```sh
/path/to/MML1/build/pc/pc_game
```

Start directly with a disc for one run:

```sh
/path/to/MML1/build/pc/pc_game --play --chd /path/to/MEGAMAN_LEGENDS.chd
# Or: --play --cue /path/to/MML.cue
```

`--chd` / `--cue` override the configured `[game] disc` value. `--launcher` opens the launcher even
when a disc is set; `--no-launcher` starts directly with the configured disc. If no disc is set,
the first-run message names the config file created under Application Support and shows how to set
`disc=` or pass `--chd` / `--cue`. `--no-launcher`, `--play --headless` and the launcher all use the
same native config and card paths.

Card overrides keep their existing behavior: `--card1 PATH` / `--card2 PATH` choose a card file for
one run, `--no-card1` / `--no-card2` disable a slot, and `--card1-scratch` / `--card2-scratch` play
from memory without writing the persistent card. In the config file, `[cards] card1=` and
`card2_path=` also accept relative paths beside the config file. Use `--card1-scratch` for a bounded
headless check that leaves your own card untouched:

```sh
/path/to/MML1/build/pc/pc_game --play --headless --frames 2 --card1-scratch \
  --chd /path/to/MEGAMAN_LEGENDS.chd
```

Developer invocations (`--card1` defaults from `tools/pc/game_run.py`, `make pc-game`, etc.) keep
their existing `mml-port/cards/` paths under the XDG data root; only player mode uses the
Application Support folder.

## Backups

Quit the game before backing up or replacing a card; the card is written back on exit. Copy
`config.ini` (controls, display, audio and launcher settings), `card1.mcd` and, if used,
`card2.mcd` from `~/Library/Application Support/Mega Man Legends PC/` to a backup location. To
restore, quit the game and copy the files back to the same folder, keeping the card files at their
full 131,072-byte size. Scratch cards (`--cardN-scratch`) never modify the files on disk.
