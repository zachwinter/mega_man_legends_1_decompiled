# Playing on iPhone and iPad

Mega Man Legends for iOS is the native PC port built for iPhone/iPad (iOS 16 or later). **The app contains no
game disc, no game data and no assets.** You import your own legally owned NTSC-U *Mega Man Legends* disc image
(SLUS-00603) into the app; it is copied into the app's sandbox read-only for play and never uploaded.

For the build, bundle, simulator and device compile/link commands, see
[Building and running on iOS](building-ios.md). For the desktop config file keys and controls, see
[Playing on Linux / macOS](playing.md); they apply to the iOS build as well.

## Supported disc images

- a `.chd` disc image (the recommended single-file form), or
- a `.cue` sheet together with the `.bin` file it names (select both in Files), or
- a single `.bin` file (the importer writes a single-track `MODE2/2352` `.cue` for it).

Every import is checked read-only against the US executable fingerprint (`ROCK_NEO.EXE`'s SHA-1, the same check as
the desktop launcher). A foreign release, a non-disc file, an incomplete image, a CUE whose BIN is missing or a
corrupt/unreadable file is rejected with a reason and the previous import (if any) is left untouched.

## First run: import your disc image

On a fresh install the app opens an onboarding screen: the app name/icon, an explanation that the disc image is not
included, an **Import Disc Image…** button and the available free space.

1. Put your own image somewhere the Files app can see (On My iPhone/iPad, iCloud Drive, or a connected file
   provider).
2. Tap **Import Disc Image…**.
3. In the Files picker choose `MML.chd`, or select the `.cue` **and** its `.bin` together (tap Select, tick both,
   then Open), or choose a single `.bin`.
4. The app copies the selected files into its own Documents folder, shows progress, checks the US disc fingerprint,
   and on success saves the image in the player's `config.ini`. The game then starts.

The import is stored under the app's visible Documents folder:

```text
Documents/Mega Man Legends PC/config.ini        disc=import/current/<name>.cue (or .chd), cards, settings
Documents/Mega Man Legends PC/import/current/   the imported image files (cue + bin, or chd)
Documents/Mega Man Legends PC/import/incoming/  temporary picker copies (removed after each import)
```

The config stores a path relative to `config.ini` (`disc=import/current/...`), so it keeps working if the app
container's absolute path changes. The imported files are the durable copy; no security-scoped bookmark is needed
after import. The picker source files are not modified or moved.

### Dropping files through Finder or Files

The app's Info.plist sets `UIFileSharingEnabled` and `LSSupportsOpeningDocumentsInPlace`, so **Documents** appears in
the Files app under **On My iPhone/iPad → Mega Man Legends** (and in Finder's file sharing window for the
Simulator/device when supported). You can drop `MML.cue` + `MML.bin` or `MML.chd` directly into the top level of
**Documents**. When the onboarding screen is showing and it finds those files it offers an
**Import MML.cue and MML.bin found in Documents** (or **Import MML.chd found in Documents**) button; tap it to
copy/validate the image the same way as the picker. The originals stay in Documents; the import lives in
`Documents/Mega Man Legends PC/import/current`.

## Later launches and replacing the image

On each launch the saved `config.ini` disc is validated again.

- **Valid saved image:** onboarding is skipped and the game starts directly (a short `pc_game: ios disc: configured
  image valid: ...` line is logged).
- **Missing, corrupt or foreign saved image:** onboarding opens with the reason (for example *The saved disc image
  could not be used: file not found* or *this is not Mega Man Legends (USA)*). Import a valid replacement; the old
  image stays in place until the new one validates.
- **Picker cancelled / import rejected:** the onboarding screen stays up with the error and the Import button
  enabled so you can retry with another file.

To replace a working image with another one:

1. **In the game:** press and hold with **three fingers** for about a second on the game screen. A native **Disc
   Image** menu appears; choose **Replace Disc Image…**, pick the new `.chd` / `.cue`+`.bin` / `.bin` with the Files
   picker, and wait for validation. The new image is saved for the next launch (close and reopen the app from the
   app switcher to play it). If validation fails, the menu shows the reason and the current image is unchanged.
2. **Through Files:** open **On My iPhone/iPad → Mega Man Legends → Mega Man Legends PC → import → current**, delete
   or move the imported image files, and reopen the app. Onboarding then reports the missing saved image and lets
   you import a replacement.

There is no full in-game options/settings screen yet; the three-finger menu (or the Files route above) is the
documented replacement entry until that screen exists.

## Clear error reasons

The onboarding screen (and the stderr diagnostics) gives the reason for a rejected import, including:

- *Unsupported file "…". Choose a .chd disc image, a .cue with its .bin, or a single .bin.*
- *Select the .cue file together with its .bin file (choose both in Files).*
- *cannot open the BIN file named by this CUE* (the cue names a BIN that was not selected or does not match)
- *this is not Mega Man Legends (USA)* (foreign release or not a game disc)
- *cannot read this disc image: …* / *cannot open this CHD file* / *the file is empty*
- *Not enough free space to import this disc image: need … available*
- file-name checks (too long, hidden/dot name, or characters the CUE/config format cannot carry)

The exact same messages are printed as `pc_game: ios import: rejected: ...` lines on stderr for logs.

## Settings, saves and data

Config and memory cards live in `Documents/Mega Man Legends PC` (visible in Files and backed up with the app);
`config.ini` keeps the standard desktop format and keys, including `disc=`, `card1=`/`card2_path=` and all display,
audio and binding settings. A relative `disc=`/`card1=`/`card2_path=` resolves beside `config.ini`. App-support
scratch/metadata is under `Library/Application Support/Mega Man Legends PC`. See
[Building and running on iOS](building-ios.md) for the lifecycle, audio session and card persistence details.

## Graphics, renderer and upscaling

On a physical iPhone/iPad the app defaults to the native **Metal presenter + R1 Metal GPU renderer**
(`--presenter metal --gpu-renderer metal`), with a conservative device-scaled VRAM factor and the software GPU kept
as the 1x authority/fallback. You can override the renderer with `MML_IOS_GPU_RENDERER=soft` or `metal` and the
R1 scale with `[display] gpu_scale=1..8` (or `MML_IOS_ARGS='--gpu-scale N'`; `MML_IOS_SCALE` is the window
`--scale`, not the GPU scale). `gpu_scale=0`/unset uses the device policy default and startup logs the effective
scale and why it was clamped.

| Device | Default R1 scale | Max R1 scale | Texture cap | Target budget for R1 targets |
|---|---|---|---|---|
| iPhone (modern Apple GPU) | 2x | 4x | 16384 | min(working set/8, RAM/8, 256 MiB) |
| iPad (modern Apple GPU) | 3x | 6x | 16384 | min(working set/6, RAM/6, 384 MiB) |
| Old/pre-Apple7 GPU or unknown | 2x | 3x (iPhone) / 4x (iPad) | 8192 | capped at 192 / 256 MiB |
| iOS Simulator | 2x | 3x | 8192 | 192 MiB (R1 itself falls back to software; see below) |

The target accounting includes color + raw + depth (`12` bytes/scaled pixel) and reserves the R2/MetalFX Temporal
auxiliary RGBA16Float texture (`20` bytes total). Low Power Mode or serious/critical thermal pressure lowers the
default/max scale and budget and appends the reason in the startup log. If a VRAM or auxiliary allocation fails the
renderer retries at a lower scale down to 1x (logging the clamp reason) or falls back to the software GPU.

**Upscalers:**

- **Off** (default): the Metal presenter draws the R1/software picture with the configured fit/filter.
- **FSR 1** (`fsr1`): our MSL EASU+RCAS pass over either the software picture or R1 at output resolution; works on
  both Simulator (software GPU picture) and device.
- **MetalFX Spatial / Temporal** (`metalfx-spatial`, `metalfx-temporal`): available only on iOS 16+ physical
  devices whose GPU passes `supportsDevice:` (Temporal's reactive mask needs iOS 17.4+); unsupported OS, GPU or
  MetalFX entries remain listed and greyed with the reason. The iOS Simulator SDK has no `MetalFX.framework`, so
  Simulator builds compile without MetalFX and grey Spatial/Temporal with
  `MetalFX is not available in the iOS Simulator build (needs a physical iPhone/iPad)`.
- **FSR 2.3 / 3.1 and all DLSS entries** are always greyed (no Metal/AMD backend on Apple platforms; no NVIDIA
  hardware/driver).

**Known Simulator limitation:** the Simulator Metal backend rejects framebuffer-fetch shaders (`[[color(0)]]`
render-target reads), which R1 needs for mask/blend/dither read-modify-write. The Simulator build therefore logs
`the iOS Simulator does not support Metal framebuffer fetch ([[color(0)]]); R1 needs a physical iPhone/iPad` and
uses the software GPU through the Metal presenter. R1 and MetalFX device behavior is validated on hardware in
issue #30; see the device checklist in [Building and running on iOS](building-ios.md).

## Developer / Simulator notes

The iOS app has no command line. `pc_main.c` still synthesizes the player arguments and keeps these environment
overrides for smoke tests and local checks (pass them through `SIMCTL_CHILD_*` with `xcrun simctl launch`):

| Variable | Effect |
|---|---|
| `MML_IOS_DISC` / `MML_IOS_CUE` | explicit disc path; bypasses the onboarding screen (the disc is opened by the normal `--play` path) |
| `MML_IOS_IMPORT_SOURCE` | test hook: runs the real import backend before the game on a colon-separated list of container paths (`.../MML.chd` or `.../MML.cue:.../MML.bin`); logs `ios import: imported ...` or `ios import: rejected: ...` and exits 2 on failure. The imported files are copied to `import/current` and saved in `config.ini` exactly like the picker |
| `MML_IOS_HEADLESS=1` | headless smoke (`--headless --no-audio`), bypasses onboarding (the old `Documents/MML.cue` fallback scan still applies only in this mode) |
| `MML_IOS_FRAMES=N` | exit after N game passes |
| `MML_IOS_ARGS` | extra player arguments (an explicit `--cue`/`--chd` also bypasses onboarding) |
| `MML_IOS_PRESENTER`, `MML_IOS_GPU_RENDERER`, `MML_IOS_UPSCALER`, `MML_IOS_UPSCALE_QUALITY`, `MML_IOS_SCALE`, `MML_IOS_CARD1`, `MML_IOS_CARD1_SCRATCH` | as in `docs/building-ios.md`; `MML_IOS_SCALE` is the window `--scale`, while the R1 GPU scale is `--gpu-scale N` in `MML_IOS_ARGS` or `gpu_scale=` in `config.ini` (0/unset uses the device default 2 on iPhone, 3 on iPad) |

`simctl` has no UI tap injection, so the Files picker itself is a manual step (tap **Import Disc Image…**, choose
a file, confirm the game reaches the title). The import backend, config persistence, relaunch skip, replacement and
invalid-file rejection are checked programmatically with `MML_IOS_IMPORT_SOURCE`; see `docs/building-ios.md`
("Simulator smoke") for the exact commands. No game data or test disc is committed.

Known limitations: the Files picker needs a `.cue` and its `.bin` selected together (it does not browse a folder);
a standalone `.bin` import assumes one `MODE2/2352` track; the in-game replacement menu appears in the current
window on the next launch rather than restarting the running game; app icon/launch assets, touch controls and a
full options screen remain later iOS issues.
