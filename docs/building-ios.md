# Building and running on iOS (issues #25-#30)

This guide covers the iOS port bring-up: an arm64 iOS build of the C/Objective-C++ game core, runtime, Metal
presenter/R1 renderer and support libraries, a minimal `Mega Man Legends.app` bundle, the sandbox runtime, and the
first-run disc-image import/onboarding screen (issue #27), the iOS Metal renderer/upscaler bring-up and
iPhone/iPad scale policy (issue #28), touch controls/controllers (issue #29), and the device packaging/signing,
original icon/launch assets, validation runner and performance pass (issue #30). Playing/importing your own disc
image as a user is covered in [Playing on iPhone and iPad](playing-iphone.md).

**This repository contains no game data, disc image or assets, and no signing certificates, teams or provisioning
profiles.** You need your own NTSC-U *Mega Man Legends* disc image (SLUS-00603) for the Simulator smoke; keep it
outside the repository (for the smoke below it is copied only into the Simulator app's sandbox Documents folder).
The app itself ships no disc: on a normal launch it opens the onboarding/import screen until a valid image is
imported or configured.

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
- **Metal renderer/upscaler bring-up (issue #28):** the Metal presenter, R1/R2 Metal GPU renderer, MetalFX
  Temporal inputs and FSR 1 passes compile for both iOS slices. `metal_presenter.mm` compiles MetalFX only where
  `<MetalFX/MetalFX.h>` exists and is not the Simulator (`TARGET_OS_OSX || (TARGET_OS_IPHONE &&
  !TARGET_OS_SIMULATOR)`): the iphoneos slice weak-links `MetalFX`, the Simulator slice neither compiles nor links
  it. Availability is queried with `@available(iOS 16.0, macOS 13.0, *)`, `supportsDevice:` and
  `@available(iOS 17.4, macOS 14.4, *)` for the reactive mask; unsupported OS/device entries stay listed and
  greyed with their reason (on Simulator: `MetalFX is not available in the iOS Simulator build (needs a physical
  iPhone/iPad)`). FSR 1 is the project's own MSL pass. Both the presenter and R1 renderers embed exact copies of
  `presenter.metal`/`upscaler.metal`/`gpu.metal` as runtime MSL fallbacks, and all three precompiled `.metallib`
  files are copied into the app bundle.
- **iPhone/iPad scale and memory policy (issue #28):** `src/pc/gpu/cap_policy.{c,h}` adds iOS-aware R1 caps from
  `recommendedMaxWorkingSetSize`, `NSProcessInfo.physicalMemory`, GPU family and thermal/Low-Power state. Desktop
  keeps its 8x cap, default 4x and existing budgets unchanged; iPhone defaults to 2x (max 4x), iPad to 3x (max 6x),
  with working-set/device-memory budgets capped at 256/384 MiB; pre-Apple7/unknown GPUs cap at 3x/4x with an 8K
  texture limit. Low Power Mode or serious/critical thermal pressure lowers the caps/budgets, iOS creation budgets
  the RGBA16Float R2/temporal auxiliary texture too (20 bytes per scaled pixel instead of 12 for color/raw/depth),
  and a failed VRAM or temporal-aux allocation retries down to 1x with the clamp reason logged. Startup logs
  `gpu_renderer=metal scale=... requested=... default=... [cap=...] policy_max=... [policy=...]` and the video line
  includes `default_gpu_scale`/`scale_reason`.
- **Touch controls and Bluetooth controllers (issue #29):** the on-screen overlay is a native non-interactive UIKit
  view (`src/pc/gpu/metal/ios_runtime.mm`) above the SDL/Metal view, drawing the pure-C layout of
  `src/pc/runtime/touch_pad.{c,h}` (d-pad, left analog or rotary stick, Triangle/Square/Circle/Cross,
  L1/L2/R1/R2, Select/Start, optional horizontal camera drag mapped to L1/R1, safe-area/notch/Dynamic Island insets,
  8-way diagonals, deadzone, multitouch finger capture, opacity/scale/lefty/haptic). SDL finger events in `src/pc/sdl/pad_sdl.c` feed the same
  layout and OR the touch mask with keyboard/gamepad (controller and touch coexist; Bluetooth MFi/Xbox/DualSense come
  through SDL3's iOS GCController backend with hotplug/removal logs; focus loss and lifecycle pause/resume release
  all held keys/touches and re-enumerate controllers, avoiding stuck inputs). `[touch]` config keys (`enabled`,
  `opacity`, `scale`, `layout`, `deadzone`, `lefty`, `camera_drag`, `haptic`, plus issue #32's `rotary_*` camera
  tunables) are loaded in `src/pc/game/user_config.c` and persisted in `config.ini`; issue #32 adds the rotary layout
  (radial 8-way arrows + unwrapped angular twist -> L1/R1 with activation/deadzone/threshold/hysteresis/gain/invert
  and hold or pulse camera output, overlay ring/ticks/knob/turn arc, deterministic frame tick and engage haptics);
  startup logs the `pc_game: ios touch: rotary ...` settings line. `MML_TOUCH_INJECT` is the scripted touch test hook
  through the real SDL finger ->
  pad mask path, and `UIImpactFeedbackGenerator` supplies optional light button haptics. Desktop input is unchanged
  (touch stays off on desktop unless the test hook forces it).
- `tools/pc/ios_app.py` writes the flat iOS app bundle (`Info.plist`, `PkgInfo`, `pc_game`, the three
  `.metallib` files, and the project's original app-icon/launch PNGs plus `Assets.car` when Xcode's `actool` is
  available), validates it, and ad-hoc signs with `codesign` when available. The icon and launch images are drawn
  at build time by the project's own `pc_desktop_icon_pixels` (`src/pc/sdl/app_identity.c` via
  `tools/pc/macos/app_icon.c`); no game art or third-party art is embedded. The Info.plist uses
  `PC_APP_ID`/`PC_APP_NAME` from `src/pc/sdl/app_identity.h`, minimum iOS 16.0, arm64, iPhone + iPad device
  families, landscape-only orientations, hidden status bar, a `UILaunchScreen` naming the `LaunchLogo` image,
  `CFBundleIconName`/`CFBundleIcons` (`AppIcon`), the `UIApplicationSceneManifest` routing SDL3's
  `SDLUIKitSceneDelegate`, indirect input events, and `UIFileSharingEnabled` + `LSSupportsOpeningDocumentsInPlace`
  (required by `--check` too) so the app's Documents folder is visible in Files/Finder for disc-image import.
  `--check` validates the arm64 `LC_BUILD_VERSION` platform/minimum OS (iOS 16+), plist orientations/status
  bar/scene/file-sharing keys, icon/launch PNG dimensions and optional `Assets.car`, and all three metallibs
  (a valid `MTLB` library or the empty runtime-source fallback marker).
- **Device packaging/signing and validation (issue #30):** `tools/pc/ios_device.py` embeds a user-supplied
  provisioning profile (`embedded.mobileprovision`), writes the app's entitlements plist, signs with the user's
  identity/team/profile (`--generate-entitlement-der`, `--timestamp=none` for development, `--timestamp` for
  App Store distribution), verifies the signed bundle, packages a `Payload/` `.ipa`, and installs/launches with
  `xcrun devicectl`. `tools/pc/ios_device_check.py` is the repeatable checklist and bounded simulator/device
  validation runner (title -> New Game -> first ruin, Metal/FSR1/flicker log checks, perf CSV/RSS/optional
  `--audio-wav`/frame dumps, report JSON/Markdown under `build/ios-check/`). No signing identity, team, profile
  or packaged IPA is committed; `.gitignore` and `tools/check_hygiene.py` reject those extensions.
- **Developer outputs on iOS:** on iOS `pc_main.c`'s release data root (`PC_DATA_ROOT`, used to confine
  `--perf-log`, `--audio-wav`, `--dump-frame`, `--spu-snaps`) is the writable sandbox folder
  `$HOME/Documents/Mega Man Legends PC`, creating `build/` there; captures are therefore visible in the Files
  app and can be copied back to `build/ios-check/` (the Simulator runner does this automatically). Player
  discs/cards/config still use the existing sandbox paths, and desktop build roots are unchanged.
- `src/pc/game/user_import.{c,h}` is the pure-C import path/plan/state/copy/swap/config layer (unit-tested); the
  iOS-only `src/pc/gpu/metal/ios_runtime.mm` presents the UIKit onboarding screen and Files document picker
  (`UIDocumentPickerViewController` with `UniformTypeIdentifiers`), shows progress/storage/errors, and installs the
  in-game three-finger long-press **Disc Image → Replace Disc Image…** menu once the SDL window exists. The
  importer copies the selected `.chd`, `.cue`+`.bin`, or single `.bin` (a single-track `MODE2/2352` `.cue` is
  generated) into `$HOME/Documents/Mega Man Legends PC/import/current`, validates it with `pc_user_disc_check`
  (the US `ROCK_NEO.EXE` SHA-1 fingerprint), then atomically swaps it in and writes the relative
  `disc=import/current/<name>` path plus a recent entry into `config.ini`. A rejected import leaves the previous
  image and `config.ini` unchanged and shows the reason for retry.
- The iOS app has no command line. Before synthesizing the player arguments, `pc_main.c` (compiled with
  `-DPC_IOS=1 -DPC_RELEASE`) calls `pc_ios_first_run(config, documents)`: when `config.ini` has no disc yet or its
  saved disc fails validation it shows the onboarding screen until an import succeeds; a valid saved disc skips
  onboarding and the normal `--play` path uses `config.ini`'s `disc=` unchanged (relative paths resolve beside the
  config file). Explicit `MML_IOS_DISC`/`MML_IOS_CUE`, `MML_IOS_HEADLESS=1` (`--headless --no-audio`), or an
  explicit `--cue`/`--chd` in `MML_IOS_ARGS` bypass onboarding (the old `$HOME/Documents/MML.cue` scan remains only
  as a headless-smoke fallback). `MML_IOS_IMPORT_SOURCE` is the test hook that runs the same import backend on a
  colon-separated `.chd`/`.bin` path or `.cue:.bin` pair inside the container before launch and exits 2 with
  `ios import: rejected: ...` on a bad file. Other env controls: `MML_IOS_FRAMES=N` (`--frames N`),
  `MML_IOS_ARGS`, `MML_IOS_PRESENTER`, `MML_IOS_GPU_RENDERER`, `MML_IOS_UPSCALER`, `MML_IOS_UPSCALE_QUALITY`,
  `MML_IOS_SCALE`, `MML_IOS_CARD1` and `MML_IOS_CARD1_SCRATCH`.
- **Verified on this host (Apple M1 Max, Xcode 27.2, iPhoneSimulator 27.2 SDK, iOS 26.5 iPhone 17 Pro
  Simulator, issues #25-#28):** both SDK slices configure, build and link; the Simulator app launches, opens a
  UIKit SDL3 window (`video=uikit`) with the Metal presenter (`presenter=metal`, device `Apple iOS simulator GPU`),
  reaches the game's title state (`stage 1`, window `0x14` at pass 142) and renders the opening/title sequence in
  landscape. A fresh container shows the onboarding screen; importing a local `MML.cue`+`MML.bin` through
  `MML_IOS_IMPORT_SOURCE` copies/validates it into `Documents/Mega Man Legends PC/import/current`, saves
  `disc=import/current/MML.cue` in `config.ini`, and launches to the title (headless and normal window); a relaunch
  with that valid config skips onboarding and reaches the title with no `--cue` argument (the config disc applies);
  a replacement `NewMML.cue`+`NewMML.bin` replaces `import/current` and updates `disc=`; a fake `bad.chd` is
  rejected (`cannot open this CHD file`) with config and current image unchanged; removing the configured image
  shows onboarding with `The saved disc image could not be used: file not found`. The Simulator Files picker button
  itself is a manual tap (simctl has no UI tap injection; documented below). The device `iphoneos` slice is
  compile/link-checked only (not installed on a physical device). Issue #28 re-verified both slices configure/build/
  link with weak `MetalFX` on iphoneos and no MetalFX link on iphonesimulator, all three `.metallib` files build
  for both SDKs and are embedded in the bundles, and a bounded 600-pass Simulator title smoke (log below) reaches
  `stage=1 window=0x14` through the Metal presenter + software GPU with the explicit Simulator fallback line.
- **Known Simulator limits (issue #28):** the Simulator SDK has no `MetalFX.framework`, so the Simulator build
  compiles without MetalFX (`PC_METALFX=0`) and reports it unavailable with the Simulator-specific reason; the
  iphoneos slice links it weakly and compiles the MetalFX code. The Simulator Metal backend rejects framebuffer
  fetch (`[[color(0)]]` render-target reads: `reading from a rendertarget is not supported`), which the R1
  primitive shader needs for mask/blend/dither read-modify-write. `metal_gpu.mm` therefore rejects R1 on
  `TARGET_OS_SIMULATOR` with the clear reason `the iOS Simulator does not support Metal framebuffer fetch
  ([[color(0)]]); R1 needs a physical iPhone/iPad` and the front end falls back to the software GPU; the picture
  is still presented through the Metal presenter and the Simulator smoke reaches the title. R1 on a physical iOS
  device has not been run on this host; see the #30 device checklist below.
- **Verified host (issue #29):** both iOS slices build/link and the iPad/iPhone simulator app builds/signs; the
  Simulator executes the native touch overlay (startup log `pc_game: ios touch: enabled=1 ... window=874x402
  safe=62,0,812,382`, `overlay installed`, screenshot shows the overlay within the safe area) and `MML_TOUCH_INJECT`
  scripted touches drive SDL finger events through the pure-C layout/hit-test into the pad mask: START/Cross opened
  New Game (`stage=0 window=0x14`) and reached the first ruin (`stage=0 window=0x13`, `area=1 play=1`), with d-pad
  movement and Cross taps (masks `0x0008`/`0x4000`/`0x0010`/`0x0030`). The touch/input unit probes, `[touch]` config
  parse/save tests and the SDL dummy injection/coexist/focus-loss tests pass; `PC_JOBS=2 make mac` builds cleanly.
  Host note: this Xcode lacks the downloadable Metal Toolchain component (`metal`/`metallib` stubs fail and
  `xcrun --find metallib` returns nothing), so the shader precompile step writes the runtime MSL source fallback
  markers and `test_ios_metallibs_compile_for_simulator_and_device` skips (it does not indicate a shader error);
  `R1`/physical-device controller/touch validation stays #30.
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
`Info.plist`, `PkgInfo`, the original icon/launch PNGs (plus `Assets.car` when `actool` ran) and the three
`.metallib` files (an empty file is the runtime-MSL-source fallback marker when the downloadable Metal Toolchain
component is absent); no game data is copied. `--no-sign` skips ad-hoc `codesign`, `--version V`/`--min-version
V` change the plist versions, `--bundle-id ID` overrides the identifier for a user's provisioning profile, and
`--check APP` validates the arm64 Mach-O/platform/minimum OS, plist keys, icons/launch image, and metallibs.

### Device slice compile/link check

```sh
.venv/bin/python tools/pc/configure_pc.py --platform ios --ios-sdk iphoneos \
    --metadata config/ps1_metadata.us.json
PC_JOBS=2 nice -n 19 ninja -f build/ios-device/build.ninja -j2
.venv/bin/python tools/pc/ios_app.py --platform device --build-dir build/ios-device
# or: PC_JOBS=2 make ios-device ios-device-app
```

This builds the arm64 `arm64-apple-ios16.0` slice against the iPhoneOS SDK (with `MetalFX` weak-linked), links
`build/ios-device/pc_game` and writes/validates the ad-hoc-signed device bundle with the original icon/launch
assets. That ad-hoc bundle is only a compile/link/packaging check; install it on a physical iPhone with your own
Apple developer team/profile using the signing workflow below. Inspect the slices with:

```sh
lipo -info build/ios-sim/pc_game build/ios-device/pc_game
otool -l build/ios-sim/pc_game | grep -A4 LC_BUILD_VERSION
otool -l build/ios-device/pc_game | grep -A4 LC_BUILD_VERSION
```

## Device signing, packaging and installation (issue #30)

**No signing identity, Apple team, provisioning profile, certificate or game data is in this repository.** The
device workflow uses your own Apple ID/team and profile from the Mac's keychain/Xcode; signed outputs and
entitlements stay under `build/ios-device/` (ignored), never committed. `make ios-device-app` validates the
unsigned/ad-hoc device bundle; `tools/pc/ios_device.py` does the real device signing.

### 1. Prepare the device and Xcode

- On the iPhone/iPad: update to iOS 16+, unlock, connect/trust this Mac, enable **Settings → Privacy &
  Security → Developer Mode** (reboot when asked), and keep the device unlocked while installing.
- In Xcode: **Xcode → Settings → Accounts → + → Apple ID**, sign in, select the team and click **Manage
  Certificates**. Xcode can create the Apple Development certificate and a development provisioning profile for
  your bundle id (`org.mml1.MegaManLegends` by default, or a custom `IOS_BUNDLE_ID`; personal/free teams may need a
  custom bundle id if the default is not available to your team).
- Check identities and profiles (metadata only, no secrets printed):
  ```sh
  security find-identity -v -p codesigning
  .venv/bin/python tools/pc/ios_device.py profiles
  xcrun devicectl list devices
  ```
  Profiles downloaded from the Apple Developer portal can be passed by path too. `--profile-uuid UUID` searches
  `~/Library/MobileDevice/Provisioning Profiles` and `~/Library/Developer/Xcode/UserData/Provisioning Profiles`.

### 2. Personal/free Apple ID team (7-day development profile)

A free personal team gives an **Apple Development** certificate and a development profile valid about 7 days
(limited registered devices). Build the validated device bundle, sign it, and install it:

```sh
PC_JOBS=2 make ios-device-app
make ios-device-signed \
  IOS_SIGN_IDENTITY='Apple Development: Your Name (TEAMID)' \
  IOS_PROFILE_UUID=<profile-uuid>
# or IOS_PROFILE=/path/to/profile.mobileprovision; add IOS_BUNDLE_ID=com.you.mmltest if the profile uses one
make ios-device-install IOS_DEVICE_UDID=<device-udid-or-name>
# equivalent direct commands:
xcrun devicectl device install app --device <udid> "build/ios-device/signed/Mega Man Legends.app"
xcrun devicectl device process launch --device <udid> --console org.mml1.MegaManLegends
```

`ios-device-signed` calls `tools/pc/ios_device.py sign`; add `IOS_DEVICE_SIGN_ARGS=--dry-run` first to print the
profile/entitlement checks and the exact `codesign`/verification commands without writing anything. The signed bundle is
`build/ios-device/signed/Mega Man Legends.app`, with `embedded.mobileprovision` and the entitlements plist beside
it (`build/ios-device/signed/Mega Man Legends.entitlements`). A personal profile expires after ~7 days: rebuild
with the same command (`make ios-device-signed`) and reinstall. If iOS asks you to trust the developer certificate,
follow **Settings → General → VPN & Device Management**.

### 3. Paid team (development, ad-hoc or TestFlight/App Store)

The same `sign` command accepts any development, ad-hoc, enterprise or App Store distribution profile; it reads
the profile kind (`development`, `ad-hoc`, `app-store`, `enterprise`), checks the team/bundle-id wildcard, expiry,
provisioned devices and embedded entitlements, and refuses mismatches. For a distribution/TestFlight build use a
profile whose `get-task-allow` is false and no `ProvisionedDevices` (`kind=app-store`), sign with your
`Apple Distribution: ...` identity, and package the `.ipa`:

```sh
make ios-device-ipa \
  IOS_SIGN_IDENTITY='Apple Distribution: Your Team (TEAMID)' \
  IOS_PROFILE=/path/to/AppStore.mobileprovision \
  IOS_TEAM=TEAMID IOS_IPA=build/ios-device/MegaManLegends.ipa
# validates and packages the signed app; the IPA is Payload/Mega Man Legends.app/...
.venv/bin/python tools/pc/ios_device.py check "build/ios-device/signed/Mega Man Legends.app"
```

Upload the distribution IPA from the App Store Connect API key/keychain with Apple's **Transporter** app or
`xcrun altool --upload-app --type ios -f build/ios-device/MegaManLegends.ipa --apiKey KEY --apiIssuer ISSUER`
(keep API keys out of the repo/environment files), then distribute it through TestFlight in App Store Connect.
A development/ad-hoc IPA can also be installed on registered devices with Apple Configurator or Xcode. An App
Store listing, privacy metadata, export compliance and third-party notices for the App Store are outside this
document; the app contains no game data and users import their own disc.

There is intentionally no generated `.xcodeproj`: the C/CMake/Ninja build and `ios_device.py` are the complete
command-line workflow (Xcode is only used for its SDK, `actool`, `codesign`, profiles, `devicectl` and optional
profile management). Xcode's **Window → Devices and Simulators** (or `xcrun devicectl`) shows install/launch logs
if you prefer the GUI.

### 4. Repeatable validation checklist and performance runner

`tools/pc/ios_device_check.py` (also `make ios-device-checklist`, `make ios-check-sim`, `make ios-check-device`)
records the checklist and runs bounded scenarios on a booted Simulator or an attached physical device, writing
all logs/reports/perf data under `build/ios-check/<mode>-<timestamp>/`:

```sh
.venv/bin/python tools/pc/ios_device_check.py list
# Simulator bounded title/New Game/perf/import smoke (local disc copied into the container only, never repo):
.venv/bin/python tools/pc/ios_device_check.py run --simulator 68EFE570-533C-41F1-B0F1-B013FCAFF8FA \
    --disc /path/to/your/MML.cue --out build/ios-check/sim
# Physical device (after signing and importing your own disc once in the app):
.venv/bin/python tools/pc/ios_device_check.py run --device <udid-or-name> \
    --app "build/ios-device/signed/Mega Man Legends.app" --out build/ios-check/device
# Evaluate a console log captured by hand (e.g. from Xcode/devicectl):
.venv/bin/python tools/pc/ios_device_check.py analyze-log build/ios-check/device-manual.log --mode device
```

Scenarios are frame- and timeout-bounded (`--frames`, `--perf-frames`, `--timeout` default 120 s, max 300 s):
`title` (video/GPU/scale/reason/title/frame-bound), `simulator-regression` (explicit R1 framebuffer-fetch
fallback and greyed MetalFX), `newgame-ruin` (MML_TOUCH_INJECT START/Cross computed from the logged safe-area
touch layout), `metal-r1` (Metal + FSR1 + fix-flicker log checks; visual parity remains manual), `perf`
(`--perf-log build/perf.csv`, optional `--audio-wav build/audio.wav` and `--frame-dumps 60,120` PNGs; Simulator
samples host RSS and copies CSV/WAV/PNGs into the report directory), and scripted Simulator import.
Device `Documents/Mega Man Legends PC/build/` holds the perf CSV/WAV/PNGs (visible in Files; copy them to the Mac
for the report). Simulator `--keep-disc` leaves the copied disc files in the container (otherwise they are removed
after the run). Manual items stay `MANUAL` in `report.md`/`report.json`: Files picker/import taps, multi-touch
and haptics, Bluetooth gamepad pairing, card save/continue across relaunch, suspend/resume and audio route/
interruption, battery/thermal notes. The report exits non-zero only on an automated failure.

## Diagnostic logging (issues #25-#30)

Every iOS launch writes a session log automatically, even without Xcode or `devicectl --console`:

- `Documents/Mega Man Legends PC/logs/ios-last.log` — stdout/stderr tee of the current launch (previous launch kept as
  `ios-prev.log`). Visible under **Files → On My iPhone → Mega Man Legends**; with a mounted device the host can read it
  through `xcrun devicectl device info mountpoint --device <udid>` → `AppDataContainers/<bundle>/Documents/Mega Man Legends PC/logs/`.
  `MML_IOS_LOG=0` disables the file tee; `MML_IOS_LOG=1` is accepted for compatibility (the tee is always on by default).
- Structured lines use `pc_game: <monotonic seconds> <LEVEL> <tag> <key=value ...>` (`TRACE/DEBUG/INFO/WARN/ERROR`) from
  `src/pc/runtime/pc_log.{c,h}`; legacy `pc_game: ...` lines remain and are captured by the same tee.
- Filter levels with `MML_LOG` (environment): `off`, `error`, `warn`, `info`, `debug`, `trace`, or per-tag overrides such as
  `MML_LOG=debug,cd=trace,metal=debug` (tags: `boot`, `cd`, `loader`, `game`, `video`, `metal`, `touch`, `ios`, `audio`,
  `heartbeat`, ...). Default is `info` on iOS and `warn` on desktop; `make ios-device-check` / `pc_game --dump-frame` etc.
  remain separate high-rate artifacts (`--perf-log`, `--audio-wav`, PNG dumps).
- What the built-in traces cover: disc path + CUE/BIN/CHD open and sector count, every CD command/read/sector/error, loading
  font start/end, boot/exe load, pass/vblank heartbeats with `stage`/`window`/`main`/`sub`/CD sector counters, first
  present/drawable size/layer bounds, touch overlay/frame geometry, lifecycle/audio events, presenter errors and
  `nextDrawable` failures. Use `MML_LOG=cd=trace,metal=debug,heartbeat=debug` for detailed CD/Metal runs; compile with
  `PC_JOBS=2 make ios-app` / `make ios-device-app` after changing native code.
- Crash reports remain in `Settings → Privacy & Security → Analytics & Improvements → Analytics Data` (or
  `devicectl device copy from --domain-type systemCrashLogs --source pc_game-<timestamp>.ips ...`); include the newest
  `ios-last.log` plus any `.ips` when reporting a device issue.

## Simulator smoke (headless and Metal window)

These commands are examples with the iOS 26.5 iPhone 17 Pro device
`68EFE570-533C-41F1-B0F1-B013FCAFF8FA`; use any available device from `xcrun simctl list devices available`.
All copied disc files stay inside the Simulator's data container, never the repository.

```sh
UDID=68EFE570-533C-41F1-B0F1-B013FCAFF8FA
xcrun simctl boot "$UDID"
xcrun simctl bootstatus "$UDID" -b
xcrun simctl install "$UDID" "build/ios-sim/Mega Man Legends.app"

# Copy the local disc into the app sandbox's Documents folder (runtime state only; never the repository).
DATA=$(xcrun simctl get_app_container "$UDID" org.mml1.MegaManLegends data)
mkdir -p "$DATA/Documents"
cp /path/to/your/MML.cue /path/to/your/MML.bin "$DATA/Documents/"
```

### Onboarding and import checks (issue #27)

Fresh install (no `config.ini` and no imported disc): launch normally and take a screenshot while it waits on
onboarding, then terminate it:

```sh
xcrun simctl launch "$UDID" org.mml1.MegaManLegends
sleep 4
xcrun simctl io "$UDID" screenshot /tmp/mml-onboarding.png
xcrun simctl terminate "$UDID" org.mml1.MegaManLegends
```

The log shows `pc_game: ios disc: no disc configured; showing onboarding` and
`pc_game: ios onboarding: shown (import picker ready)`. To exercise the **Files picker** itself, tap **Import Disc
Image…** in the Simulator (no UI tap injection is available in `simctl`), select `MML.chd` or select the `.cue`
and its `.bin` together, and watch the progress/validation; the same flow is what a device uses.

The import backend can be driven end to end (covering copy, validation, config persistence, replacement and
rejection) without taps: copy the local disc into the container's `Documents` as above and run the test hook:

```sh
# Valid import + headless title run (the hook runs before onboarding/args).
SIMCTL_CHILD_MML_IOS_IMPORT_SOURCE="$DATA/Documents/MML.cue:$DATA/Documents/MML.bin" \
SIMCTL_CHILD_MML_IOS_HEADLESS=1 \
SIMCTL_CHILD_MML_IOS_FRAMES=300 \
SIMCTL_CHILD_MML_IOS_ARGS='--trace-state' \
  xcrun simctl launch --console "$UDID" org.mml1.MegaManLegends
```

Expected: `pc_game: ios import: imported $DATA/Documents/Mega Man Legends PC/import/current/MML.cue -> .../config.ini`,
`config.ini` has `disc=import/current/MML.cue` (relative), `import/current/` holds `MML.cue` and `MML.bin`, the
args line has a disc (the headless fallback picks `Documents/MML.cue` when present, or the config disc when it is
removed), and the run reaches `stage=1 window=0x00000014` and `frames 300 reached`.

Remove the top-level `$DATA/Documents/MML.cue`/`MML.bin` copies and launch normally (no `MML_IOS_IMPORT_SOURCE`):
the log shows `pc_game: ios disc: configured image valid: .../import/current/MML.cue`, onboarding is skipped, the
args line has no `--cue` (the config disc applies), and the Metal window reaches the title (`video=uikit`,
`pc_game: ios disc: three-finger long-press replace menu installed`, `state ... window=0x00000014`, `frames` bound).

Replacement: prepare a second valid cue/bin under new names (for example `NewMML.cue` naming `NewMML.bin`) in
`$DATA/Documents`, then run `MML_IOS_IMPORT_SOURCE="$DATA/Documents/NewMML.cue:$DATA/Documents/NewMML.bin"` with
`MML_IOS_HEADLESS=1 MML_IOS_FRAMES=5`: `import/current` now holds only `NewMML.cue`+`NewMML.bin`, `config.ini`
has `disc=import/current/NewMML.cue`, and the old files are gone. Rejection: pass a fake `bad.chd` (for example a
text file) to `MML_IOS_IMPORT_SOURCE`; it logs `pc_game: ios import: rejected: cannot open this CHD file`, exits 2,
and leaves `config.ini` and `import/current` byte-identical (the staging folder is removed).

A missing/corrupt configured image opens onboarding with the error: delete `import/current/MML.cue` (or replace it
with a foreign file), launch normally, and the screen shows `The saved disc image could not be used: ...`; the log
has `pc_game: ios disc: configured image unusable: ...`. On a successful import the app leaves onboarding and opens
the game window.

### Touch controls overlay and injected touch smoke (issue #29)

The game window's start-up log includes the effective touch settings and the safe-area layout, for example:

```text
pc_game: ios touch: enabled=1 layout=dpad scale=100 opacity=55 deadzone=20 lefty=0 camera_drag=0 haptic=1 window=844x390 safe=59,0,785,369
pc_game: ios touch: overlay installed
```

`MML_TOUCH_INJECT` drives the real SDL finger -> `touch_pad.c` layout/hit-test -> pad mask path without UI automation.
The script is a comma/semicolon list of `FRAME:phase:ID[:X:Y]` events (`phase` = `down`/`move`/`up`/`cancel`, coordinates
normalized 0..1 in the SDL window, `FRAME` counting video-pump frames from 0); each event logs
`pc_game: touch inject: frame=... down id=... x=... y=... mask=0x....`. On the iOS 26.5 iPhone 17 Pro Simulator here
the landscape window is logged as `window=874x402 safe=62,0,812,382`, giving safe-area layout centres START
`(0.537, 0.077)`, Cross `(0.808, 0.838)` and d-pad up `(0.143, 0.711)` (use `pc_touch_layout_compute` / the startup
log's geometry for another device/window). Tapping START then Cross at the `config/pc_play_area2.press` route's
pass timings (window pump frames are about 2x the pass number on this host) opens New Game and enters the first ruin:

```sh
UDID=68EFE570-533C-41F1-B0F1-B013FCAFF8FA
DATA=$(xcrun simctl get_app_container "$UDID" org.mml1.MegaManLegends data)
# New Game menu: START at pump frame 470, Cross at 748/790; 1000 frames is bounded (< 4 s of game time after load).
SIMCTL_CHILD_MML_IOS_DISC="$DATA/Documents/MML.cue" \
SIMCTL_CHILD_MML_IOS_FRAMES=1000 \
SIMCTL_CHILD_MML_IOS_ARGS='--trace-state' \
SIMCTL_CHILD_MML_TOUCH_INJECT='470:down:1:0.5373:0.0769;482:up:1;748:down:2:0.8083:0.8375;756:up:2;790:down:3:0.8083:0.8375;798:up:3' \
  xcrun simctl launch --console "$UDID" org.mml1.MegaManLegends | tee "$HOME/.cache/mml-tmp/touch-newgame.log"
```

The run logs `mask=0x0008` (START) / `mask=0x4000` (CROSS) and reaches `state ... pass=396 cd=9 ... stage=0
window=0x00000014`, `state ... pass=404 cd=9 ... stage=0 window=0x00000013` and `stage visit ... stage=0 win=19
area=0` (New Game menu -> first-ruin window; a later `play=1` depends on timing/controllable player, and playable
movement is a manual confirmation). An extended 2300-frame injected route (START/CROSS on the menu, d-pad up and
up+right for movement, Cross taps for the tutorial) adds movement masks `0x0010`/`0x0030`/`0x4000`. The hook also
works with a desktop dummy/real window (it forces the touch
path on for desktop tests); the Simulator starts with a virtual `Gamepad` exposed by SDL/GCController, logged as
`pc_game: ios input: gamepad connected "Gamepad" (open=1)`. A screenshot of the running title shows the native overlay
inside the safe area with the d-pad, face diamond, L1/L2/R1/R2 and Select/Start.

Pure-C tests in `tests/test_pc_ios.py` cover layout/hit-test/deadzone/multitouch/camera-drag/config clamping;
`tests/test_pc_sdl_macos.py` covers SDL finger events, the injection script, touch+gamepad coexist and focus-loss
release; `tests/test_pc_user.py` covers `[touch]` config defaults/parse/save/validation. Physical multi-touch, haptics
and Bluetooth controller hardware remain for #30.

### Bounded headless smoke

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
pc_game: ios disc: configured image valid: .../Documents/Mega Man Legends PC/import/current/MML.cue
pc_game: ios args: pc_game --play --presenter metal --gpu-renderer metal --frames 600 ...
pc_game: video=uikit presenter=metal device=Apple iOS simulator GPU family=common arch=arm64 gpu=apple metal_fx_spatial=0 metal_fx_temporal=0 metal_fx_temporal_reactive=0 max_gpu_scale=3 default_gpu_scale=2 scale_reason=iOS Simulator conservative cap
pc_game: gpu_renderer=metal unavailable: the iOS Simulator does not support Metal framebuffer fetch ([[color(0)]]); R1 needs a physical iPhone/iPad; using the software GPU
```

The process reaches the title state and renders the opening sequence; to bound a manual capture, take a screenshot
with `xcrun simctl io "$UDID" screenshot /tmp/...` while it runs and `xcrun simctl terminate "$UDID"
org.mml1.MegaManLegends` when done. Stop the Simulator afterwards with `xcrun simctl shutdown "$UDID"` (and remove
the app/disc copy from the container if desired; `xcrun simctl uninstall "$UDID" org.mml1.MegaManLegends`).

On a launch warning about `UIApplicationSupportsIndirectInputEvents`, the plist already sets that key; an older
bundle built before this change can be rebuilt with `tools/pc/ios_app.py`.

## iOS-specific code guards

- `src/pc/gpu/metal/metal_presenter.mm`: includes `<TargetConditionals.h>` and (on iOS) UIKit; MetalFX is imported
  and enabled only when `TARGET_OS_OSX || (TARGET_OS_IPHONE && !TARGET_OS_SIMULATOR)` and
  `__has_include(<MetalFX/MetalFX.h>)` (`PC_METALFX`), since Xcode 27's iPhoneSimulator SDK lacks
  `MetalFX/MetalFX.h` and the framework. Availability checks use `@available(iOS 16.0, macOS 13.0, *)` (and
  `iOS 17.4`/`macOS 14.4` for the reactive mask); the caps probe greys Simulator MetalFX with its own reason,
  fills platform/form-factor/GPU-family/device-memory/thermal/low-power fields from UIKit/NSProcessInfo, and
  `set_upscaler` re-checks availability so switching to a greyed entry fails with the reason. `MTLGPUFamilyMac2` is
  macOS-only; `MTLGPUFamilyMetal4` is compiled only where the SDK declares it (macOS and iphoneos; not the
  simulator SDK).
- `src/pc/gpu/metal/metal_gpu.mm`: on iOS (`TARGET_OS_IPHONE`) the depth attachment uses
  `MTLStorageModePrivate` (the tile-based GPU/Simulator rejects `MTLStorageModeShared` for depth textures) and
  device-info fills the same iOS policy fields; R1 is rejected on `TARGET_OS_SIMULATOR` with the framebuffer-fetch
  reason, and `set_temporal_inputs` retries at lower scale if the RGBA16Float auxiliary texture does not fit (it
  also looks for `gpu.metallib` in the app bundle like the presenter's SDL base-path lookup). The depth readback
  used by tests blits to a shared buffer instead of calling `getBytes:` on the private texture.
- `tools/pc/configure_pc.py`: iOS architecture flags (`--platform ios`, `--ios-sdk`, `--metadata` snapshot),
  UIKit/Metal/Foundation/QuartzCore/AVFoundation/UniformTypeIdentifiers frameworks, weak MetalFX only on iphoneos,
  C/ObjC++ rules, Mach-O arena validation (`tools/pc/macho_arena.py` passes for both slices), no desktop
  launcher/test programs. Desktop Darwin/Linux/Windows generation is unchanged.
- `tools/pc/build_sdl3.py`, `tools/pc/build_libchdr.py`: `--ios-sdk iphonesimulator|iphoneos` configures CMake
  with `CMAKE_SYSTEM_NAME=iOS`, `CMAKE_OSX_SYSROOT`, `CMAKE_OSX_ARCHITECTURES=arm64`,
  `CMAKE_OSX_DEPLOYMENT_TARGET=16.0`.
- `tools/pc/build_metal_shader.py`: `--sdk macosx|iphonesimulator|iphoneos` selects the metal compiler SDK and
  `-std=ios-metal2.3` with `-mios-simulator-version-min=16.0`/`-mios-version-min=16.0`.
- `tools/pc/ios_app.py`: iOS bundle writer/validator (`Info.plist`, `PkgInfo`, arm64 Mach-O platform/min-OS
  load-command check, original icon/launch PNGs + `Assets.xcassets`/`Assets.car`, all three metallibs, ad-hoc
  codesign when available, `--check`); `verify_bundle` requires landscape-only/hidden-status-bar/file-sharing keys
  and validates icons, launch image and metallibs. `tools/pc/ios_device.py` is the user-profile device signer/
  packager/installer; `tools/pc/ios_device_check.py` is the checklist/bounded validation runner.
- `src/pc/game/user_import.{c,h}`: pure-C import plan/path/state/copy/staging-swap/config logic with the relative
  `disc=import/current/...` config value; `tests/test_pc_ios.py` builds it with a synthetic disc-check double.
- `src/pc/gpu/metal/ios_runtime.mm` + `src/pc/sdl/ios_runtime.h`: iOS-only AVAudioSession/container-home bridge
  plus the UIKit onboarding/import controller (`UIDocumentPickerViewController` with `.cue`/`.bin`/`.chd` content
  types, `asCopy` picker copies staged then moved into `import/incoming`, background copy/validate with progress,
  error/storage labels, legacy `Documents/MML.*` import button) and the three-finger long-press replace menu.
  `configure_pc.py` links `AVFoundation` and `UniformTypeIdentifiers` on both iOS SDK slices.
  `src/pc/runtime/app_lifecycle.{c,h}` is the pure-C lifecycle state machine, `src/pc/card/card_path.c` the testable
  default card path rule, and `src/pc/sdl/{video,audio}.c` + `src/pc/gpu/metal/metal_presenter.mm` add the
  pause/resume/low-memory hooks.
- `src/pc/gpu/cap_policy.{c,h}`: iOS-aware scale/default/budget policy (iPhone/iPad/old GPU/low-memory/thermal/low
  power/Simulator), `20`-byte temporal-aux budget, `PcGpuScalePolicy.default_scale`, iOS Simulator MetalFX greying
  with its reason; desktop policy values unchanged.
- `src/pc/game/frontend.c` + `src/pc/sdl/video.c`: on iOS an unset `gpu_scale` uses the device policy default
  (2 phone / 3 iPad, desktop stays 4), the effective scale/default/cap/policy and `default_gpu_scale`/`scale_reason`
  are logged, and temporal-aux allocation failure logs the clamp reason before disabling MetalFX Temporal.
- `src/pc/runtime/touch_pad.{c,h}`: pure-C normalized touch layout/hit-test/deadzone/multitouch/camera-drag/snapshot
  state machine with `PcTouchConfig` clamping and `PC_PAD_*` mask output; `src/pc/sdl/pad_sdl.c` wires SDL finger
  events, the injected touch script (`MML_TOUCH_INJECT`), viewport/safe-area insets and the ORed touch mask into
  `pc_pad_sdl_mask`, and `src/pc/sdl/video.c` keeps the viewport current, calls the haptic/overlay refresh hooks and
  releases input on lifecycle pause/resume. `src/pc/gpu/metal/ios_runtime.mm` draws the native UIKit overlay
  (`PcIosTouchOverlayView`, `pointInside:` always NO so SDL gets the touches) and `UIImpactFeedbackGenerator` haptics;
  `src/pc/game/user_config.c` adds `[touch]` parsing/saving and the `PcUserConfig` touch fields. No extra framework or Info.plist key is needed (UIKit/CoreGraphics are already linked; the plist stays
  landscape-only fullscreen with hidden status bar).
- `src/pc/game/pc_main.c`: `#include <SDL3/SDL_main.h>` and synthesized iOS arguments under `#ifdef PC_IOS`; the
  SDL3 iOS app delegate/scene entry (`SDL_main`/`SDL_RunApp`) is linked. Coroutines/ucontext and the Mach-O arena
  layout work on the Simulator and device slices (verified by the Simulator runs and the post-link arena check).

## Verification and tests

Targeted unit tests (no disc, no data; include `test_pc_ios.py` for the bundle writer/icon+launch assets/Mach-O
platform/minimum-OS/file-sharing keys and `test_pc_ios_device.py` + `test_pc_ios_check.py` for device
packaging/signing commands, profile/entitlements/touch-layout/perf-log/checklist pure logic, Metal
shader SDK flags, iOS shader compilation/runtime-fallback source sync and iOS ObjC++ compile checks, the iOS
card-path rule, the pure-C lifecycle state machine and the pure-C import plan/path/state/config/copy/swap flow;
`test_pc_cap_policy.py` for the mocked iPhone/iPad/old-GPU/low-memory/thermal/Simulator scale and MetalFX policies;
plus the desktop Metal/GPU/presenter/temporal suites):

```sh
.venv/bin/python -m pytest -q \
  tests/test_pc_build_macos.py tests/test_configure_pc.py tests/test_pc_macos_app.py \
  tests/test_pc_cap_policy.py tests/test_pc_ios.py tests/test_pc_ios_device.py \
  tests/test_pc_ios_check.py tests/test_pc_metal_macos.py \
  tests/test_pc_gpu_metal.py tests/test_pc_presenter.py tests/test_pc_temporal.py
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
| Imported disc image (issue #27) | `$HOME/Documents/Mega Man Legends PC/import/current/<name>.cue`/`.bin` or `.chd` |
| Import staging/temp (cleared) | `$HOME/Documents/Mega Man Legends PC/import/{staging,incoming}` |
| Memory cards | `$HOME/Documents/Mega Man Legends PC/card1.mcd` (card 2: `card2.mcd`) |
| User-visible documents root | `$HOME/Documents` (`PcUserPaths.documents`) |
| App-support cache/metadata root | `$HOME/Library/Application Support/Mega Man Legends PC` (`PcUserPaths.app_support`) |

`Documents/Mega Man Legends PC` is inside the File Sharing/open-in-place `Documents` folder (the Info.plist keeps
`UIFileSharingEnabled` and `LSSupportsOpeningDocumentsInPlace`), is backed up with the app, and is visible in the
Files app; relative `disc=`/`card1=`/`card2_path=` entries in `config.ini` resolve beside the config file there.
The `Application Support` root remains available for app-support cache/metadata. The iOS default card path uses the
same rule as `pc_user_paths` (`src/pc/card/card_path.c`).

The imported disc is stored under `Documents/Mega Man Legends PC/import/current` and configured as the relative
`disc=import/current/<name>.cue` (or `.chd`) in `config.ini`; `pc_ios_first_run` validates that path before the
game starts and opens onboarding with the reason when it is missing/unusable. Explicit `MML_IOS_DISC`/`MML_IOS_CUE`
or an explicit `--cue`/`--chd` in `MML_IOS_ARGS` bypass onboarding; `MML_IOS_HEADLESS=1` bypasses onboarding and
keeps the old `$HOME/Documents/MML.cue` then `.chd`, `Documents/Mega Man Legends PC/MML.cue`/`.chd`,
`Library/Application Support/Mega Man Legends PC/MML.cue`/`.chd` fallback scan; otherwise the config `disc=` path
applies. No fork/exec or desktop launcher/helper is compiled into the iOS program.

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

## Device validation checklist (issue #30)

No physical iPhone/iPad, Apple signing identity/team or provisioning profile is attached to this host, so the
signing/install path and every hardware-only row below remain **physical-device validation** (the issue stays
open/blocked until they are run on a real iPhone/iPad). The host-side packaging, bundle validation, signed-command
generation, Simulator title/New Game smoke, perf/memory harness and pure tests are implemented and verified; run
the checklist runner on the device after installing your own signed build and importing your own disc through
onboarding/Files, and record results in `build/ios-check/.../report.md`:

1. **Signing/install:** `tools/pc/ios_device.py sign` with your development or distribution profile embeds
   `embedded.mobileprovision`, signs and verifies the bundle; `devicectl install` succeeds on your registered
   device (personal/free 7-day profile or paid development/ad-hoc/TestFlight). Confirm the app icon and launch
   logo appear on the home screen and launch cleanly in landscape.
2. **Startup/renderer:** log shows `video=uikit presenter=metal`, the device name/GPU family and
   `metal_fx_spatial`/`metal_fx_temporal` per device, and `pc_game: gpu_renderer=metal scale=... requested=...
   default=2 [cap=...] policy_max=4 policy=iOS iPhone conservative cap ...` (iPad default 3 / max 6; old GPU 3/4
   with an 8K texture cap). No `gpu_renderer=metal unavailable` fallback line; `fsr1` and `off` both present the
   title in landscape.
3. **R1 parity and seams:** title, opening, menus and first-stage gameplay have no seams/regressions on tiled
   rectangles, scaled VRAM edges, 24-bit display modes, semi-transparent sprites (ABR 0-3), mask bit set/check and
   dithered Gouraud fills; compare against `MML_IOS_GPU_RENDERER=soft` and record any device-only differences.
4. **Upscalers:** FSR 1 over both the software picture and R1 (`MML_IOS_UPSCALER=fsr1`) shows no seams/artifacts;
   `MML_IOS_UPSCALER=metalfx-spatial` and `metalfx-temporal` are either available and render correctly (including
   reactive-mask availability on iOS 17.4+, `temporal=1 reactive_mask=1`) or greyed cleanly with the logged OS/
   device reason; FSR 2.3/3.1 and DLSS remain greyed; unsupported selections never crash.
5. **R2/P5:** precise vertices/jitter and flicker options (`MML_IOS_ARGS='--fix-flicker on|f1|f2'`) behave like
   desktop (depth/motion inputs, F1 near clipping, F2 depth-tested opaque 3D vs painter semi/2D), with option-off
   close to software output.
6. **Memory/thermal/lifecycle:** Low Power Mode and sustained play reduce/keep the logged scale without OOM or
   jetsam; background/foreground, interruption and memory warnings preserve the renderer and resume cleanly;
   orientation changes/resizes rebuild drawables and attachments; FSR/MetalFX targets plus R1/R2 depth/aux fit
   the logged budgets on the device's screen size/scale. Record battery %, thermal state and memory/scale clamp
   reasons after 15+ min at defaults (iPhone 2x max 4x / iPad 3x max 6x; policy caps are capped by working set/6-8
   and 128-384 MiB, lowered by Low Power Mode/thermal pressure; see [Playing on iPhone and iPad](playing-iphone.md)).
7. **Simulator regression:** on Simulator, R1 still logs the explicit framebuffer-fetch fallback reason, runs the
   software GPU through the Metal presenter to the title, and MetalFX Spatial/Temporal remain greyed with the
   Simulator reason; `ios_device_check.py run --simulator` reports PASS for title/New Game/first ruin/perf and the
   scripted import when a local disc is supplied.
8. **Disc import, saves, audio and touch/controllers:** fresh install shows onboarding and the Files picker
   imports `.chd`/`.cue`+`.bin`/`.bin` with validation/progress/relative `disc=import/current/...`; the
   three-finger menu replaces it; a bad file leaves config/current untouched. Card save/continue survives relaunch
   (`Documents/Mega Man Legends PC/card1.mcd` + `.lock`). Background/resume, lock, audio route change and
   interruption recover the session; no stuck inputs. On device verify the overlay clears the Dynamic
   Island/notch and home indicator in both landscape orientations, simultaneous d-pad/analog + face + shoulder
   multi-touch, `[touch]` scale/opacity/layout/deadzone/lefty/camera_drag/haptic settings, camera drag and the
   three-finger menu without stray presses, light haptics, and no stuck inputs across background/resume. Pair MFi,
   Xbox and DualSense controllers via Settings → Bluetooth; verify startup detection, hotplug, disconnect/
   reconnect, OR coexistence with the touch overlay, custom `[gamepad]` bindings, and the `ios input: gamepad`
   log lines.

## Known gaps / remaining for #28-#30

- **Physical device run (remaining for #30):** the iphoneos slice compiles/links, the signed-bundle workflow,
  profile/entitlements embedding, IPA packaging, `devicectl` install/launch commands, icon/launch assets and the
  validation/perf runner are implemented and tested without real secrets/hardware; no physical iPhone/iPad is
  attached to this host, so real-device signing/install and every hardware row in the checklist above (R1/R2
  framebuffer fetch, shared-storage targets, Depth32Float, MetalFX Spatial/Temporal/reactive mask, real
  memory/thermal/battery behavior, audio route/interruption, multi-touch/haptics, Bluetooth controllers, card
  save/continue across relaunch) remain unvalidated on hardware. Do not claim them until the checklist is run on a
  device.
- **R1 GPU renderer on Simulator:** blocked by the Simulator Metal backend rejecting framebuffer fetch
  (`[[color(0)]]` render-target reads) at pipeline creation. R1 performs mask-bit checks/sets, semi-transparency
  blending, dithering and 5-bit quantization as read-modify-write against the color attachment, so a clean
  non-framebuffer-fetch variant would need a ping-pong/render-target-copy path for every primitive and was not
  adopted for #28 (it would risk device R1; it remains follow-up if Simulator R1 is wanted). The software GPU
  path with the Metal presenter is proven and the Simulator now refuses R1 with an explicit reason. MetalFX is not
  in the Simulator SDK and is compile-disabled there with a Simulator-specific grey reason; iphoneos compiles/links
  it weakly and it is untested on device.
- **iOS front end follow-ups:** first-run onboarding, Files document-picker import (`.chd`, `.cue`+`.bin`, single
  `.bin`), validation/rejection, config persistence, relaunch skip and the three-finger replace menu are implemented
  and tested (#27), and config/cards/import live in the container sandbox; the original app icon/launch assets are
  generated and validated (#30). Remaining: a full in-game options/settings screen, folder-based picker browsing
  (the picker requires selecting a `.cue` and its `.bin` together; a standalone `.bin` assumes one `MODE2/2352`
  track), and live reload/restart of the running game after a replace (the new image is used on the next launch).
- **Input and presentation on device:** the touch controls overlay, controller hotplug/priority/coexist and
  safe-area layout are implemented and tested in pure C/SDL dummy tests plus injected-touch Simulator smoke (issue
  #29). Real multi-touch, haptics, Bluetooth controller hardware, physical orientation/safe-area changes and device
  performance remain for physical hardware (#30); there is no in-game options screen yet (`[touch]` keys are
  edited in `config.ini`). Runtime lifecycle, sandbox paths, AVAudioSession interruption/route hooks, card flushing
  and save persistence are implemented and covered by pure tests plus the simulator background/resume smoke (issue
  #26); real hardware interruption/route-change/memory-warning behavior and thermal/GPU validation remain for #30.
- **Packaging:** original app icon/launch assets and `Assets.car` are generated and checked; device signing/TestFlight
  uses the user's own profile/team via `tools/pc/ios_device.py` (no certs/profiles/teams committed). App Store
  listing/privacy metadata/export compliance and release notices for an App Store submission are outside this repo's
  scope (personal sideload/TestFlight distribution only).
