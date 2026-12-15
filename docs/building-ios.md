# Building and running on iOS (bring-up spike, issue #25)

This guide covers the first iOS milestone of the native PC port: an arm64 iOS build of the C/Objective-C++ game
core, runtime, Metal presenter/R1 renderer and support libraries, a minimal `Mega Man Legends.app` bundle, and a
bounded Simulator smoke that reaches the game's title screen. It also describes the iphoneos device slice compile
and link check. This is a spike for milestone **iOS 1: iPhone port**; it is not the final iOS UI, distribution or
input design.

**This repository contains no game data, disc image or assets, and no signing certificates, teams or provisioning
profiles.** You need your own NTSC-U *Mega Man Legends* disc image (SLUS-00603) for the Simulator smoke; keep it
outside the repository (for the smoke below it is copied only into the Simulator app's sandbox Documents folder).

## Current state

- `configure_pc.py --platform ios --ios-sdk iphonesimulator|iphoneos` writes an arm64 iOS Ninja graph in
  `build/ios-sim` or `build/ios-device` with minimum iOS **16.0** (`configure_pc.IOS_MIN_VERSION`). The target
  triple is `arm64-apple-ios16.0-simulator` or `arm64-apple-ios16.0` with the matching Xcode SDK sysroot.
- Static SDL3 3.4.16, libchdr (with bundled codecs) and Dear ImGui are built for the same SDK and architecture.
  SDL3 uses UIKit video, CoreAudio and the Metal renderer; there is no desktop Cocoa/OpenGL/X11 backend. Dear
  ImGui is compiled for iOS so the tree stays ready for the launcher work, but this spike's app does not link it.
- `tools/pc/build_metal_shader.py --sdk iphonesimulator|iphoneos` precompiles `presenter.metallib`,
  `upscaler.metallib` and `gpu.metallib` with `ios-metal2.3` and min iOS 16.0; the runtime MSL source fallback is
  still present when the Metal command-line toolchain is absent.
- `tools/pc/ios_app.py` writes the flat iOS app bundle (`Info.plist`, `PkgInfo`, `pc_game`, and any non-empty
  `.metallib` files), validates it, and ad-hoc signs with `codesign` when available. The Info.plist uses
  `PC_APP_ID`/`PC_APP_NAME` from `src/pc/sdl/app_identity.h`, minimum iOS 16.0, arm64, iPhone + iPad device
  families, landscape-only orientations, hidden status bar, an empty `UILaunchScreen` (native resolution), the
  `UIApplicationSceneManifest` routing SDL3's `SDLUIKitSceneDelegate`, indirect input events, and file sharing
  keys for the spike's Documents disc import.
- The iOS app has no command line. `pc_main.c` (compiled with `-DPC_IOS=1 -DPC_RELEASE`) synthesizes the player
  arguments: `--play --presenter metal --gpu-renderer metal`, a disc from `MML_IOS_DISC`/`MML_IOS_CUE` or else
  `$HOME/Documents/MML.cue` (then `$HOME/Documents/MML.chd`), and optional env controls `MML_IOS_HEADLESS=1`
  (`--headless --no-audio`), `MML_IOS_FRAMES=N` (`--frames N`), `MML_IOS_ARGS`, `MML_IOS_PRESENTER`,
  `MML_IOS_GPU_RENDERER`, `MML_IOS_UPSCALER`, `MML_IOS_UPSCALE_QUALITY`, `MML_IOS_SCALE`, `MML_IOS_CARD1` and
  `MML_IOS_CARD1_SCRATCH`. This is a temporary spike path for #27 to replace with a real iOS front end.
- **Verified on this host (Apple M1 Max, Xcode 27.2, iPhoneSimulator 27.2 SDK, iOS 26.5 iPhone 17 Pro
  Simulator):** both SDK slices configure, build and link; the Simulator app launches, opens a UIKit SDL3 window
  (`video=uikit`) with the Metal presenter (`presenter=metal`, device `Apple iOS simulator GPU`), reaches the
  game's title state (`stage 1`, window `0x14` at pass 142) and renders the opening/title sequence in landscape.
  The device `iphoneos` slice is compile/link-checked only (not installed on a physical device).
- **Known Simulator limits documented by this spike:** the Simulator SDK has no `MetalFX.framework`, so the
  Simulator build compiles without MetalFX (`PC_METALFX=0`) and reports it unavailable; the iphoneos slice links
  it weakly and compiles the MetalFX code. The Simulator Metal device rejects framebuffer-fetch shaders
  (`[[color(0)]]` render-target reads: `reading from a rendertarget is not supported`), so the R1 GPU renderer
  falls back to the software GPU; the picture is still presented through the Metal presenter and the Simulator
  smoke reaches the title. The R1 renderer on a physical iOS device has not been run here.
- **Verified desktop:** the shared C/Objective-C++ changes keep the macOS build path unchanged; run
  `PC_JOBS=2 make mac` and the targeted pytest suite (below) after touching shared code.

## Prerequisites

On an Apple silicon Mac:

- **Xcode 27.2** (or a version with the iPhoneOS and iPhoneSimulator SDKs; the tool used
  `xcrun --sdk iphonesimulator --show-sdk-path` and `xcrun --sdk iphoneos --show-sdk-path`). Command-line
  `xcodebuild`/`xcrun simctl` are enough; no Xcode GUI project is needed.
- CMake 3.25+ with Ninja, pkg-config, Python 3.14 in `.venv` (`.venv/bin/python`), Git, and the pinned
  `bin/sdl3-src`, `tools/libchdr` and `tools/imgui` sources already present (`make setup`/`make tools` as in
  [Building and playing on macOS](building-macos.md)).
- A Simulator runtime/device: `xcrun simctl list devices available` (for example an iOS 26.5 iPhone 17 Pro).
- For the Simulator smoke, your own legally obtained NTSC-U disc as `MML.cue` + `MML.bin` (or a supported CHD).
  Do not commit it. No Apple signing identity/team is required for Simulator; the device bundle is ad-hoc signed
  for validation only.

Keep memory use bounded: use at most 2 parallel build jobs (`PC_JOBS=2`, `ninja -j2`, `cmake --build ... --parallel
2`), do not run multiple Simulators at once, and keep smoke runs frame- or timeout-bounded.

## Build the iOS Simulator slice and app bundle

From the repository worktree:

```sh
# Configure and build the Simulator arm64 slice (build/ios-sim/).
.venv/bin/python tools/pc/configure_pc.py --platform ios --ios-sdk iphonesimulator \
    --metadata config/ps1_metadata.us.json
PC_JOBS=2 nice -n 19 ninja -f build/ios-sim/build.ninja -j2

# Write and validate the app bundle (build/ios-sim/Mega Man Legends.app).
.venv/bin/python tools/pc/ios_app.py --platform simulator --build-dir build/ios-sim
```

The Makefile wrappers are equivalent (they use `IOS_METADATA` for the snapshot, default
`config/ps1_metadata.us.json`):

```sh
PC_JOBS=2 make ios-sim
PC_JOBS=2 make ios-app
```

The first build configures and builds SDL3 (`build/ios-sim/sdl3`), libchdr (`build/ios-sim/chdr`), the game
archives (`libgame.a`, `libpcovl.a`, `libpcstubs.a`, `libpcrt.a`, `libpcsdl.a`), Dear ImGui (`libimgui.a`), the
three `.metallib` shader files, `syms.o`, and `build/ios-sim/pc_game`. The app bundle contains `pc_game`,
`Info.plist`, `PkgInfo` and the non-empty `.metallib` files; no game data is copied. `--no-sign` skips ad-hoc
`codesign`, `--version V`/`--min-version V` change the plist versions, and `--check APP` verifies an existing
bundle.

### Device slice compile/link check

```sh
.venv/bin/python tools/pc/configure_pc.py --platform ios --ios-sdk iphoneos \
    --metadata config/ps1_metadata.us.json
PC_JOBS=2 nice -n 19 ninja -f build/ios-device/build.ninja -j2
.venv/bin/python tools/pc/ios_app.py --platform device --build-dir build/ios-device
# or: PC_JOBS=2 make ios-device ios-device-app
```

This builds the arm64 `arm64-apple-ios16.0` slice against the iPhoneOS SDK (with `MetalFX` weak-linked), links
`build/ios-device/pc_game` and ad-hoc signs the device bundle for metadata/signature checking. Installing on a
physical iPhone still needs an Apple development team/provisioning profile outside this repository; that is
deferred to the device/on-hardware issues. Inspect the slices with:

```sh
lipo -info build/ios-sim/pc_game build/ios-device/pc_game
otool -l build/ios-sim/pc_game | grep -A4 LC_BUILD_VERSION
otool -l build/ios-device/pc_game | grep -A4 LC_BUILD_VERSION
```

## Simulator smoke (headless and Metal window)

These commands are examples with the iOS 26.5 iPhone 17 Pro device
`68EFE570-533C-41F1-B0F1-B013FCAFF8FA`; use any available device from `xcrun simctl list devices available`.
All copied disc files stay inside the Simulator's data container, never the repository.

```sh
UDID=68EFE570-533C-41F1-B0F1-B013FCAFF8FA
xcrun simctl boot "$UDID"
xcrun simctl bootstatus "$UDID" -b
xcrun simctl install "$UDID" "build/ios-sim/Mega Man Legends.app"

# Copy the local disc into the app sandbox's Documents folder for the spike.
DATA=$(xcrun simctl get_app_container "$UDID" org.mml1.MegaManLegends data)
mkdir -p "$DATA/Documents"
cp /path/to/your/MML.cue /path/to/your/MML.bin "$DATA/Documents/"
```

Bounded headless smoke (no window; reaches the title state and exits at the frame bound):

```sh
SIMCTL_CHILD_MML_IOS_HEADLESS=1 \
SIMCTL_CHILD_MML_IOS_FRAMES=300 \
SIMCTL_CHILD_MML_IOS_ARGS='--trace-state' \
  xcrun simctl launch --console "$UDID" org.mml1.MegaManLegends
```

A successful run logs the synthesized arguments, `pc_game: stage visit pass=142 stage=1 win=20 ...`,
`pc_game: state ... stage=1 window=0x00000014` (the title), and `pc_game: frames 300 reached`, then exits.
The `MML_IOS_FRAMES`/`--frames` bound is the exit rule; there is no interactive iOS input yet.

Metal window smoke (UIKit SDL3 window + Metal presenter; R1 falls back to the software GPU on the Simulator
because of framebuffer fetch, as noted above):

```sh
SIMCTL_CHILD_MML_IOS_FRAMES=600 \
SIMCTL_CHILD_MML_IOS_ARGS='--trace-state' \
  xcrun simctl launch --console "$UDID" org.mml1.MegaManLegends
```

Expected startup lines include:

```text
pc_game: ios args: pc_game --play --presenter metal --gpu-renderer metal --cue .../Documents/MML.cue ...
pc_game: video=uikit presenter=metal device=Apple iOS simulator GPU family=common arch=arm64 gpu=apple ... max_gpu_scale=6
pc_game: gpu_renderer=metal unavailable: ... reading from a rendertarget is not supported; using the software GPU
```

The process reaches the title state and renders the opening sequence; to bound a manual capture, take a screenshot
with `xcrun simctl io "$UDID" screenshot /tmp/...` while it runs and `xcrun simctl terminate "$UDID"
org.mml1.MegaManLegends` when done. Stop the Simulator afterwards with `xcrun simctl shutdown "$UDID"` (and remove
the app/disc copy from the container if desired; `xcrun simctl uninstall "$UDID" org.mml1.MegaManLegends`).

On a launch warning about `UIApplicationSupportsIndirectInputEvents`, the plist already sets that key; an older
bundle built before this change can be rebuilt with `tools/pc/ios_app.py`.

## iOS-specific code guards

- `src/pc/gpu/metal/metal_presenter.mm`: include `<TargetConditionals.h>`; MetalFX is imported and enabled only
  when `TARGET_OS_OSX || (TARGET_OS_IPHONE && !TARGET_OS_SIMULATOR)` (`PC_METALFX`), since Xcode 27's
  iPhoneSimulator SDK lacks `MetalFX/MetalFX.h` and the framework. Availability checks use
  `@available(iOS 16.0, macOS 13.0, *)` (and `iOS 17.4`/`macOS 14.4` for the reactive mask). `MTLGPUFamilyMac2` is
  macOS-only; `MTLGPUFamilyMetal4` is compiled only where the SDK declares it (macOS and iphoneos; not the
  simulator SDK).
- `src/pc/gpu/metal/metal_gpu.mm`: on iOS (`TARGET_OS_IPHONE`) the depth attachment uses
  `MTLStorageModePrivate` (the tile-based GPU/Simulator rejects `MTLStorageModeShared` for depth textures); the
  depth readback used by tests blits to a shared buffer instead of calling `getBytes:` on the private texture.
- `tools/pc/configure_pc.py`: iOS architecture flags (`--platform ios`, `--ios-sdk`, `--metadata` snapshot),
  UIKit/Metal/Foundation/QuartzCore frameworks, weak MetalFX only on iphoneos, C/ObjC++ rules, Mach-O arena
  validation (`tools/pc/macho_arena.py` passes for both slices), no desktop launcher/test programs. Desktop
  Darwin/Linux/Windows generation is unchanged.
- `tools/pc/build_sdl3.py`, `tools/pc/build_libchdr.py`: `--ios-sdk iphonesimulator|iphoneos` configures CMake
  with `CMAKE_SYSTEM_NAME=iOS`, `CMAKE_OSX_SYSROOT`, `CMAKE_OSX_ARCHITECTURES=arm64`,
  `CMAKE_OSX_DEPLOYMENT_TARGET=16.0`.
- `tools/pc/build_metal_shader.py`: `--sdk macosx|iphonesimulator|iphoneos` selects the metal compiler SDK and
  `-std=ios-metal2.3` with `-mios-simulator-version-min=16.0`/`-mios-version-min=16.0`.
- `tools/pc/ios_app.py`: iOS bundle writer/validator (`Info.plist`, `PkgInfo`, arm64 Mach-O check, metallibs,
  ad-hoc codesign when available, `--check`).
- `src/pc/gpu/cap_policy.c`: MetalFX reason text now names macOS 13 / iOS 16.
- `src/pc/game/pc_main.c`: `#include <SDL3/SDL_main.h>` and synthesized iOS arguments under `#ifdef PC_IOS`; the
  SDL3 iOS app delegate/scene entry (`SDL_main`/`SDL_RunApp`) is linked. Coroutines/ucontext and the Mach-O arena
  layout work on the Simulator and device slices (verified by the Simulator runs and the post-link arena check).

## Verification and tests

Targeted unit tests (no disc, no data; include `test_pc_ios.py` for the bundle writer and Metal shader SDK flags):

```sh
.venv/bin/python -m pytest -q \
  tests/test_pc_build_macos.py tests/test_configure_pc.py tests/test_pc_macos_app.py \
  tests/test_pc_cap_policy.py tests/test_pc_ios.py
```

The Simulator smoke and device compile/link commands above are the end-to-end checks. `PC_JOBS=2 make mac`
still builds the existing macOS desktop binary; no game data is committed by any of these commands.

## Known gaps / remaining for #26-#30

- **Physical device run and signing:** the iphoneos slice compiles/links and ad-hoc signs a bundle, but has not
  been installed/run on real hardware; a development team, provisioning profile and device signing are deferred,
  and no certs/teams are committed.
- **R1 GPU renderer on Simulator:** blocked by the Simulator Metal backend rejecting framebuffer fetch
  (`[[color(0)]]` render-target reads) at pipeline creation. The software GPU path with the Metal presenter is
  proven; a non-framebuffer-fetch R1 shader path or a device test is follow-up work. MetalFX is not in the
  Simulator SDK and is compile-disabled there; iphoneos compiles/links it weakly but it is untested on device.
- **Real iOS front end:** replacing the temporary synthesized CLI/env defaults and `Documents/MML.*` disc import
  with an on-device path/import UI and configuration; app icon, launch assets and a proper files/bundle flow.
- **Input and lifecycle:** touch controls/virtual pad, gamepad support, suspend/resume/background handling,
  audio route changes, orientation/safe-area/full-screen presentation and performance on device.
- **Packaging:** asset catalog/icons, release signing, App Store/TestFlight packaging and notices are outside this
  spike.
