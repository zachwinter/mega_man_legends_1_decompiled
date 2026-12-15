# Building and running on iOS (bring-up spike, issues #25 and #26)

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
- `src/pc/gpu/metal/ios_runtime.mm` + `src/pc/sdl/ios_runtime.h`: iOS-only AVAudioSession/container-home bridge;
  `configure_pc.py` links `AVFoundation` on both iOS SDK slices. `src/pc/runtime/app_lifecycle.{c,h}` is the pure-C
  lifecycle state machine, `src/pc/card/card_path.c` the testable default card path rule, and
  `src/pc/sdl/{video,audio}.c` + `src/pc/gpu/metal/metal_presenter.mm` add the pause/resume/low-memory hooks.
- `src/pc/gpu/cap_policy.c`: MetalFX reason text now names macOS 13 / iOS 16.
- `src/pc/game/pc_main.c`: `#include <SDL3/SDL_main.h>` and synthesized iOS arguments under `#ifdef PC_IOS`; the
  SDL3 iOS app delegate/scene entry (`SDL_main`/`SDL_RunApp`) is linked. Coroutines/ucontext and the Mach-O arena
  layout work on the Simulator and device slices (verified by the Simulator runs and the post-link arena check).

## Verification and tests

Targeted unit tests (no disc, no data; include `test_pc_ios.py` for the bundle writer, Metal shader SDK flags,
the iOS card-path rule and the pure-C lifecycle state machine, plus the iOS path tests in `test_pc_user.py` and the
audio suspend/resume checks in `test_pc_sdl_macos.py`):

```sh
.venv/bin/python -m pytest -q \
  tests/test_pc_build_macos.py tests/test_configure_pc.py tests/test_pc_macos_app.py \
  tests/test_pc_cap_policy.py tests/test_pc_ios.py
```

The Simulator smoke and device compile/link commands above are the end-to-end checks. `PC_JOBS=2 make mac`
still builds the existing macOS desktop binary; no game data is committed by any of these commands.

## Runtime paths, lifecycle, audio session and saves (issue #26)

The runtime now treats the iOS process as an app: paths stay in the app container, the frame loop pauses and resumes
across UIKit app lifecycle events, AVAudioSession is configured and observed explicitly, and memory cards/config are
flushed on background/termination. Desktop macOS/Linux/Windows path, lifecycle and audio behavior is unchanged.

### Sandbox paths

The app container's `HOME` (or `NSHomeDirectory()` if `HOME` is missing/relative) is the only path root on iOS;
`XDG_CONFIG_HOME`/`XDG_DATA_HOME` are ignored on iOS and no host/cwd path is consulted.

| What | iOS location |
|---|---|
| Player config | `$HOME/Documents/Mega Man Legends PC/config.ini` |
| Memory cards | `$HOME/Documents/Mega Man Legends PC/card1.mcd` (card 2: `card2.mcd`) |
| User-visible documents root | `$HOME/Documents` (`PcUserPaths.documents`) |
| App-support cache/metadata root | `$HOME/Library/Application Support/Mega Man Legends PC` (`PcUserPaths.app_support`) |

`Documents/Mega Man Legends PC` is inside the File Sharing/open-in-place `Documents` folder (the Info.plist keeps
`UIFileSharingEnabled` and `LSSupportsOpeningDocumentsInPlace`), is backed up with the app, and is visible in the
Files app; relative `disc=`/`card1=`/`card2_path=` entries in `config.ini` resolve beside the config file there. The
`Application Support` root is available for disc-import cache/metadata and other app-support data (no importer UI is in
this runtime issue). The iOS default card path uses the same rule as `pc_user_paths` (`src/pc/card/card_path.c`).
`pc_main.c`'s temporary no-command-line argument synthesis looks for a disc in this order: `MML_IOS_DISC`/`MML_IOS_CUE`
or an explicit `--cue`/`--chd` in `MML_IOS_ARGS`; `$HOME/Documents/MML.cue` then `.chd` (the #25 spike location);
`Documents/Mega Man Legends PC/MML.cue` then `.chd`; `Library/Application Support/Mega Man Legends PC/MML.cue` then
`.chd`; and finally a `disc=` path in `config.ini` (relative to the config directory). No fork/exec or desktop
launcher/helper is compiled into the iOS program.

### App lifecycle

`src/pc/runtime/app_lifecycle.{c,h}` is a pure-C state machine (unit-tested); `src/pc/sdl/video.c` installs an SDL event
watch on iOS and maps `WILL_ENTER_BACKGROUND`/`DID_ENTER_BACKGROUND`/`WILL_ENTER_FOREGROUND`/`DID_ENTER_FOREGROUND`/
`LOW_MEMORY`/`TERMINATING` to it. The front end (`src/pc/game/frontend.c`) applies the returned actions:

- **Resign active / enter background:** pause the audio output stream, release any pending Metal drawable/command
  buffer, drop the `AVAudioSession` active state, flush dirty memory cards (`pc_cardhost_flush`) and re-save changed
  config (`pc_user_config_save` skips an unchanged file), then stop presenting. `PC_HOOK(idle)` (`src/pc/runtime/hooks.c`)
  blocks in the front end's wait callback (`pc_video_pause_wait` pumps SDL events and sleeps 16 ms), so virtual time,
  sound and rendering stop while the app is inactive; duplicate events from UIKit/SDL are idempotent.
- **Foreground / become active:** reactivate `AVAudioSession`, resynchronise the Metal drawable size (releasing stale
  drawables), clear stale ring/stream audio and reset the rate control, resume the audio stream and continue the game
  loop without a crash or a stale frame. `WILL_ENTER_FOREGROUND` alone does not resume until `DID_ENTER_FOREGROUND`.
- **Audio interruption:** begin pauses the game/audio stream; end reactivates the session before SDL CoreAudio restarts
  its AudioQueue and resumes the game if the app is active (if the app is backgrounded it stays paused until active).
- **Memory warning:** frees rebuildable caches (`pc_video_lifecycle_low_memory`: cached last picture and the Metal
  presenter's RGBA upload scratch) and logs the warning count.
- **Terminating:** pauses and flushes cards/config once; exit/card-host finalizers still run their normal write-back.

No `UIBackgroundModes` (including `audio`) is declared, so iOS suspends the game in the background after the flush.

### Audio session

`src/pc/sdl/ios_runtime.mm` (+ `ios_runtime.h`) is the iOS-only Objective-C++ bridge linked with `AVFoundation`
(`configure_pc.py` adds `-framework AVFoundation` to both iOS slices):

- `pc_audio_open` sets the SDL audio category hint to `playback` and calls `pc_ios_audio_session_start()` before
  SDL opens its stream; the bridge configures `AVAudioSessionCategoryPlayback`, mode `Default`, no mixing options,
  registers interruption/route-change/media-services-reset/`UIApplicationDidBecomeActive` observers **before** SDL's
  CoreAudio listener, and activates the session before SDL resumes the stream.
- Interruption begin pauses the SDL stream and the game. Interruption end synchronously reactivates the session (with
  one retry) before SDL's AudioQueue restart runs, then reports the event on the main thread; `shouldResume` is logged
  and the game resumes once the app is active. Route changes are logged and re-apply the active playback session.
  Media-services reset reconfigure the session and reset/reopen the SDL stream state. `pc_ios_audio_session_stop`
  deactivates with `NotifyOthersOnDeactivation` and removes observers on device close.
- `pc_audio_set_suspended` (`src/pc/sdl/audio.c`) pauses/resumes the SDL device, clears the stream and ring, and resets
  the dynamic rate control under the stream lock, keeping the audio stats invariant (`frames_in = frames_device +
  queued + dropped`). Desktop audio code paths are unchanged.

### Cards and saves in the sandbox

The card host's existing pinned-directory, `flock` sidecar lock, temporary-file + `fsync` + `renameat` + directory
`fsync` write-back and Darwin `F_GETPATH` naming all work in the simulator container (paths under
`Library/Developer/CoreSimulator/Devices/.../Containers/Data/Application/<UUID>/Documents/...`; `F_GETPATH` is in the
iOS SDK). The simulator checks below verify the default card is created in `Documents/Mega Man Legends PC` through the
same atomic write-image path, its `.lock` sidecar is created, and config/card bytes survive terminate/relaunch and a
copy into a freshly installed app container. Host contention/rename/crash tests remain in `pc_cardtest`
(`src/pc/cardtest/host_test.c`) and `tests/test_pc_card_host.py`.

Lifecycle/audio diagnostics on stderr (bounded smoke logs):

```text
pc_game: ios sandbox: config=.../Documents/Mega Man Legends PC/config.ini ... app_support=.../Library/Application Support/Mega Man Legends PC
pc_game: ios audio: AVAudioSession category=AVAudioSessionCategoryPlayback mode=AVAudioSessionModeDefault (...)
pc_game: ios lifecycle: will_resign_active detail=0 actions=0x5 state=inactive paused=1
pc_game: ios lifecycle: did_become_active detail=0 actions=0x2 state=active paused=0
```

Bounded simulator lifecycle check (background via Settings, foreground again; the game's frame bound still exits):

```sh
UDID=68EFE570-533C-41F1-B0F1-B013FCAFF8FA
SIMCTL_CHILD_MML_IOS_FRAMES=500 SIMCTL_CHILD_MML_IOS_ARGS='--trace-state' \
  xcrun simctl launch --console "$UDID" org.mml1.MegaManLegends &
sleep 4
xcrun simctl launch "$UDID" com.apple.Preferences      # background the game
sleep 4
xcrun simctl launch "$UDID" org.mml1.MegaManLegends    # foreground and resume
```

The log shows `will_resign_active` with `actions=0x5` (pause+flush), `did_enter_background`, `will_enter_foreground`,
`did_become_active` with `actions=0x2` (resume), then the title state and `frames 500 reached`; the audio summary shows
device frames continuing after resume. Config/card persistence can be checked by running a short
`MML_IOS_HEADLESS=1 MML_IOS_FRAMES=5` launch twice after editing
`Documents/Mega Man Legends PC/config.ini` (for example `disc=../import/MML.cue` with the disc moved under
`Documents/import/`); `simctl uninstall` + `install` + copying `Documents` into the new container preserves the same
card bytes.

## Known gaps / remaining for #26-#30

- **Physical device run and signing:** the iphoneos slice compiles/links and ad-hoc signs a bundle, but has not
  been installed/run on real hardware; a development team, provisioning profile and device signing are deferred,
  and no certs/teams are committed.
- **R1 GPU renderer on Simulator:** blocked by the Simulator Metal backend rejecting framebuffer fetch
  (`[[color(0)]]` render-target reads) at pipeline creation. The software GPU path with the Metal presenter is
  proven; a non-framebuffer-fetch R1 shader path or a device test is follow-up work. MetalFX is not in the
  Simulator SDK and is compile-disabled there; iphoneos compiles/links it weakly but it is untested on device.
- **Real iOS front end:** replacing the temporary synthesized CLI/env defaults and `Documents/MML.*` disc import
  with an on-device path/import UI and configuration (the config/cards/roots now live in the container sandbox,
  `Documents/Mega Man Legends PC` and `Library/Application Support/Mega Man Legends PC`; app icon, launch assets
  and a proper files/bundle flow are still future work).
- **Input and presentation on device:** touch controls/virtual pad, gamepad UI, orientation/safe-area/full-screen
  presentation and performance on device. Runtime lifecycle, sandbox paths, AVAudioSession interruption/route hooks,
  card flushing and save persistence are implemented and covered by pure tests plus the simulator background/resume
  smoke (issue #26); real hardware interruption/route-change/memory-warning behavior and thermal/GPU validation remain
  for the physical-device issue (#30).
- **Packaging:** asset catalog/icons, release signing, App Store/TestFlight packaging and notices are outside this
  spike.
