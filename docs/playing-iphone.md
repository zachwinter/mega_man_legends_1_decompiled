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

1. **In the game:** tap the **gear button** at the bottom centre (or press and hold with **three fingers** for about
   a second and choose **Settings**), open **Disc Image / About** and tap **Replace Disc Image…**; or from the
   three-finger **Game Menu** choose **Replace Disc Image…** directly. Pick the new `.chd` / `.cue`+`.bin` / `.bin`
   with the Files picker and wait for validation. The new image is saved for the next launch (close and reopen the
   app from the app switcher to play it). If validation fails, the menu shows the reason and the current image is
   unchanged.
2. **Through Files:** open **On My iPhone/iPad → Mega Man Legends → Mega Man Legends PC → import → current**, delete
   or move the imported image files, and reopen the app. Onboarding then reports the missing saved image and lets
   you import a replacement.

The in-game **Settings** panel (gear button or three-finger Game Menu → Settings) also has **Disc Image / About**
with the current disc path, config/log paths and the **Replace Disc Image…** action; see "In-game settings" below.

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

## Installing the app on your iPhone/iPad

Build, sign and install the app with your own Apple ID team and provisioning profile using the CLI workflow in
[Building and running on iOS](building-ios.md) ("Device signing, packaging and installation"): personal/free
Apple ID teams (7-day development profile) sign and install directly with `make ios-device-signed` +
`make ios-device-install` (or `xcrun devicectl device install app`); paid teams use the same command for
development/ad-hoc profiles or a distribution profile + `.ipa` for TestFlight/App Store Connect. The app icon
and launch logo are original project-drawn assets (no game art); no certificates, teams, profiles or game data
are included in the repository.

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

## Touch controls and controllers

The game is playable without a keyboard or a physical controller. In landscape the 4:3 picture is centred and the
on-screen controls are laid out inside the window's safe area (clear of the Dynamic Island/notch and the home
indicator):

- **Left side:** virtual **d-pad** (default), **left analog** stick (`layout=analog`), or the **rotary touch stick**
  (`layout=rotary`, below), mapped to the PS1 d-pad directions with 8-way diagonals. A 20 % centre deadzone ignores
  accidental light touches (`deadzone=0..50`).
- **Right side:** **△ Triangle**, **□ Square**, **○ Circle**, **✕ Cross** in a diamond (Triangle top, Square left,
  Circle right, Cross bottom).
- **Shoulders:** **L1/L2** at the top-left, **R1/R2** at the top-right. L1/R1 also turn the camera as on the
  keyboard/gamepad defaults.
- **Top centre:** **SELECT** and **START**. START opens the game's menus/skips scenes, SELECT is the PS1 Select
  button.
- **Bottom centre:** a small **gear button** opens the native Settings panel. A **three-finger long-press** on the
  game screen opens the **Game Menu** with **Settings** and **Replace Disc Image…** entries. The panel (and a
  separate system pause) suspends the game and audio while open; backgrounding the app also pauses the game.

Touches are multitouch-safe: a finger is captured by the control it starts on, so moving with the left thumb while
firing with the right (and holding a shoulder) works at the same time. Finger IDs on the virtual d-pad keep steering
while the thumb slides (clamped to the control), a face/shoulder button releases when slid far off and re-presses when
slid back, and touches that start on the empty gameplay area are ignored (unless camera drag is enabled below) so
resting a palm on the screen does not press buttons. Touches are released on focus loss, backgrounding and resume, so
no button stays stuck. The overlay is a non-interactive view above the Metal/SDL picture; it does not intercept
touches from SDL. Only the small gear button sibling above the overlay and the three-finger long-press recognizer are
interactive, and they are disabled/hidden while the Settings panel is open. The app is landscape-only, `UIRequiresFullScreen`, hides the
status bar and defers the home-indicator edge swipe; the first swipe only reveals the indicator.

**Rotary touch stick (`layout=rotary`, issue #32):** one fixed-centre control replaces the d-pad/analog on the
movement side while the face buttons and L1/L2/R1/R2 shoulders stay where they are. Its **radial offset** from the
centre maps to the same 8-way arrows (with the normal `deadzone`), and twisting the finger **around the centre** turns
the camera: clockwise -> R1, counter-clockwise -> L1. Angular motion is unwrapped continuously across the
+/-180 degree seam; twist inside the **activation radius** (`rotary_activation`) is ignored so touching near the
centre cannot spin the camera. Twisting accumulates after a small per-update angular deadzone (`rotary_deadzone`) and
engages after `rotary_threshold` scaled degrees, then holds the camera direction until the finger reverses by
`rotary_hysteresis`, moves inside the activation radius, or lifts (so the camera bit cannot stay stuck). `rotary_gain`
scales angular sensitivity (100 % = 1:1), and `rotary_invert=1` swaps the clockwise/counter-clockwise directions.
`rotary_camera=hold` (default) continuously holds the engaged L1/R1 bit; `rotary_camera=pulse` emits L1/R1 at the
configured `rotary_pulse_period` (video frames) and `rotary_pulse_duty` (percent on-time) for a slower, analog-like
camera turn; `rotary_camera=off` keeps only the radial arrows. Arrows, camera L1/R1 and any simultaneous face/shoulder
fingers are ORed into one mask; the top L1/R1 buttons remain as a fallback and a new arrow/camera engagement gives the
usual light haptic tap. Because one thumb provides both the radial direction and the angular twist, sweeping between
two radial directions also counts as twist while outside the activation radius - tune the threshold/hysteresis/gain,
use `rotary_camera=off`, or use the default d-pad/analog layouts/camera drag if that is unwanted. The overlay draws
the outer ring, 16 rotation ticks, the lit radial arrows, a knob for the thumb offset and a warm (R1) or cool (L1)
turning arc while the camera direction is engaged; `rotary_dir`/`rotary_turn` are also in the pure-C snapshot for
a future settings preview.

**Optional touch camera drag:** with `camera_drag=1` in `[touch]`, a horizontal drag that starts on empty screen area
outside the controls turns the camera left (L1) or right (R1) past a small threshold; vertical movement is ignored and
returning to the start releases it. It is off by default so stray touches cannot turn the camera; the L1/R1 buttons
always work. There is no separate right-side camera stick; `camera_drag`, the L1/R1 buttons and the rotary stick cover
camera turning.

**Touch settings** live in the `[touch]` section of `config.ini` (`Documents/Mega Man Legends PC/config.ini`, visible
in Files). Open the in-game **Settings → Controls / Touch** panel to tune them live while playing; editing `config.ini`
while the game is closed also works. Invalid values warn on stderr and use the default. The same validated settings are
exposed through the pure-C `PcTouchConfig` API (`pc_touch_config_init`, `pc_touch_config_clamp`,
`pc_touch_layout_name/parse`, `pc_touch_camera_mode_name/parse`, `pc_touch_config_set_option`) and the shared settings
registry (`src/pc/game/settings_registry.{c,h}`):

| `[touch]` key | Values and default |
|---|---|
| `enabled` | `1` (default) shows the overlay; `0` disables the touch controls completely (controller/keyboard still work). |
| `opacity` | Integer 15–100 %, default 55. Overall overlay transparency. |
| `scale` | Integer 50–150 %, default 100. Control size; layouts clamp to stay inside the safe area. |
| `layout` | `dpad` (default), `analog`, or `rotary` for the left movement control. |
| `deadzone` | Integer 0–50, percent of the movement control radius, default 20. Larger ignores more movement near the centre. |
| `lefty` | `0` (default) or `1`: swap the movement control and face-button sides; L/R shoulder groups stay on the left/right. |
| `camera_drag` | `0` (default) or `1`: horizontal drag on empty area maps to L1/R1 camera turn. |
| `haptic` | `1` (default) or `0`: light haptic tap when a touch button/direction/camera direction is newly engaged (physical device only). |
| `rotary_gain` | Integer 25–400 %, default 100. Rotary angular sensitivity; 100 = 1:1, 200 doubles twist travel. |
| `rotary_threshold` | Integer 5–180 scaled degrees, default 30. Twist needed to engage camera L1/R1. |
| `rotary_hysteresis` | Integer 0–90 scaled degrees, default 8. Reverse twist needed to release/switch an engaged camera direction. |
| `rotary_deadzone` | Integer 0–45 degrees, default 1. Per-update angular jitter ignored before accumulation. |
| `rotary_activation` | Integer 0–100 % of the stick radius, default 35. Twist inside this radius is ignored and releases any latch. |
| `rotary_invert` | `0` (default, clockwise -> R1) or `1` (clockwise -> L1). |
| `rotary_camera` | `hold` (default; latched L1/R1), `pulse` (period/duty L1/R1), or `off` (radial arrows only). |
| `rotary_pulse_period` | Integer 2–120 frames, default 8. Pulse mode period. |
| `rotary_pulse_duty` | Integer 5–100 %, default 50. Pulse mode on-time within the period. |

**Native motion controls (CoreMotion, issue #33):** off by default (`[motion] enabled=0`) so touch, controllers and
existing behavior are unchanged until you opt in. Enable it live in **Settings → Motion / Gestures** (turn **Motion
controls** on and choose a mode), or by editing the `[motion]` section of `Documents/Mega Man Legends PC/config.ini`
(visible in Files) while the app is closed and relaunching. The app samples `CMDeviceMotion` at 60 Hz on a
background queue (gravity, user acceleration, rotation rate), compensates for landscape left/right orientation,
low-pass filters with `smoothing_ms`, subtracts a recentered neutral pose (captured on start with
`recenter_on_start=1`), and maps the result to PS1 pad bits that are **ORed** with touch and controllers — motion never
overrides a held touch/button, and a motion bit releases normally. All motion outputs are off when `enabled=0`; in
`mode=off` gestures still work if you only want lift-to-jump.

- **`mode=off|camera|move|both`:** `move` maps relative tilt roll/pitch to the 8-way d-pad arrows (with radial
  deadzone/hysteresis, sensitivity, invert_x/invert_y); `camera` maps a camera source to L1/R1 (`roll` = tilt roll,
  `twist` = rotation rate around the screen normal, `pitch_rate` = rotation rate around screen up; `camera_threshold` /
  `camera_hysteresis` in percentage points of full scale, optional `camera_pulse` at period/duty frames); `both` runs
  arrows and camera together; `off` disables tilt/rotation outputs (gestures only).
- **Physical lift-to-jump (Cross by default):** rapid upward acceleration of the phone (projected onto world up from
  gravity) above `lift_threshold` (hundredths of g, default `35` = 0.35 g) for `lift_confirm_frames` (2 at 60 Hz)
  presses the configured `lift_button` (`cross` by default, any PS1 button or `none`) for `gesture_hold_ms` (90 ms),
  then releases; `lift_cooldown_ms` (350 ms) prevents repeats. Rest and walking-like motion (~0.15 g) are below the
  default threshold, and an above-threshold period must fall below half the threshold before it can re-arm. The
  other gesture detectors are opt-in (`*_button=none` by default): `shake_button` fires on opposing acceleration
  peaks above `shake_threshold` (0.60 g) within `shake_window_ms`; `twist_button` fires after `twist_threshold`
  degrees of twist around the screen normal; `flick_button` fires on a fast tilt rotation above `flick_threshold`
  deg/s. Each action has its own cooldown and can be mapped to any PS1 button (`cross`, `circle`, `square`,
  `triangle`, `l1`, `r1`, `l2`, `r2`, `up/down/left/right`, `start`, `select`, `l3`, `r3`, `none`).
- **Recenter / neutral pose:** `recenter_on_start=1` (default) captures the pose at launch as neutral; the game also
  recenters on resume from background. To tune a new comfortable pose, hold the phone in that pose and tap **Recenter
  motion** in **Settings → Motion / Gestures** (it calibrates when the panel closes and the game resumes); you can
  also relaunch. `invert_x`/`invert_y` flip the horizontal/vertical direction; `smoothing_ms` (`0..500`, default 60;
  0 = raw) sets the low-pass time constant.
- **Diagnostics / tuning:** startup logs the resolved config and sensor status in `logs/ios-last.log`
  (`pc_game: ios motion: enabled=... mode=...`, `pc_game: ios motion: gestures ...`, and
  `pc_game: ios motion: sensor=available interval_ms=16 ...`; on a device without device motion, or the Simulator,
  `sensor=unavailable reason=...` and the game keeps running with motion inert). Set `debug=1` (with `debug_interval`,
  default 30 frames) to log raw screen-frame gravity/acceleration/rotation, calibrated tilt, lift and mask for tuning.
  Haptics give the usual light tap when a motion button/direction or gesture first engages.
- **Simulator / no-sensor fallback:** the Simulator has no motion sensors; CoreMotion is never started there and the
  log records `sensor=unavailable reason=iOS Simulator has no motion sensors` with no crash. The desktop build parses
  `[motion]` for config compatibility but never feeds the mapper (no sensor bridge); `MML_MOTION_FORCE=1` on desktop is
  only a test hook for the pure-C path. `NSMotionUsageDescription` is in Info.plist.

All `[motion]` keys (defaults tuned conservatively; tune them live in **Settings → Motion / Gestures** or edit
`config.ini` while closed; invalid values warn and use the default; the same validated settings are exposed through the
shared settings registry and the pure-C `PcMotionConfig` API with
`pc_motion_config_init/clamp/set_option`, `pc_motion_mode_name/parse`, `pc_motion_camera_source_name/parse`,
`pc_motion_button_name/parse` for the issue #34 settings UI):

| `[motion]` key | Values and default |
|---|---|
| `enabled` | `0` (default, off) or `1`. |
| `mode` | `off` (default; gestures only), `camera`, `move`, or `both`. |
| `camera_source` | `roll` (default; tilt roll), `twist` (rotation around screen normal), or `pitch_rate` (rotation around screen up). |
| `tilt_sensitivity` | Integer 25–400 %, default 100. Scales tilt arrow/camera-roll deflection. |
| `tilt_full_scale` | Integer 10–80 degrees, default 30. Tilt angle for full deflection. |
| `tilt_deadzone` | Integer 0–45 degrees, default 8. Release threshold for movement. |
| `tilt_hysteresis` | Integer 0–30 degrees, default 3. Extra tilt above `tilt_deadzone` needed to engage arrows. |
| `invert_x` / `invert_y` | `0` (default) or `1`: flip horizontal (arrows and camera) / vertical tilt. |
| `smoothing_ms` | Integer 0–500 ms, default 60. Low-pass time constant (0 = no smoothing). |
| `rotation_full_scale` | Integer 20–720 deg/s, default 120. Rotation rate for full twist/pitch-rate deflection. |
| `camera_sensitivity` | Integer 25–400 %, default 100. |
| `camera_threshold` | Integer 5–100 % of full scale, default 35. Engages L1/R1. |
| `camera_hysteresis` | Integer 0–50 percentage points below the threshold, default 10. Releases L1/R1. |
| `camera_pulse` | `0` (default hold L1/R1) or `1` pulse at `camera_pulse_period` frames / `camera_pulse_duty` %. |
| `camera_pulse_period` / `camera_pulse_duty` | Integer 2–120 frames (default 8) / 5–100 % (default 50). |
| `recenter_on_start` | `0` or `1` (default 1). Capture neutral pose on launch/enable. |
| `debug` / `debug_interval` | `0`/`1` (default 0) and frames 1–600 (default 30) for raw tuning logs. |
| `gesture_hold_ms` | Integer 20–500 ms, default 90. How long a triggered gesture button is held. |
| `lift_button` | PS1 button name, default `cross` (jump); `none` disables lift. |
| `lift_threshold` | Integer 10–150 (hundredths of g), default 35 = 0.35 g upward acceleration. |
| `lift_confirm_frames` | Integer 1–10 frames, default 2 consecutive frames above threshold. |
| `lift_cooldown_ms` | Integer 50–2000 ms, default 350. |
| `shake_button` | PS1 button name, default `none`. |
| `shake_threshold` | Integer 10–150 (hundredths of g), default 60. |
| `shake_window_ms` | Integer 30–1000 ms, default 180; opposing peak must arrive within it. |
| `shake_cooldown_ms` | Integer 50–2000 ms, default 400. |
| `twist_button` | PS1 button name, default `none`. |
| `twist_threshold` | Integer 15–360 degrees accumulated twist, default 90. |
| `twist_cooldown_ms` | Integer 50–2000 ms, default 400. |
| `flick_button` | PS1 button name, default `none`. |
| `flick_threshold` | Integer 30–720 deg/s tilt rotation rate, default 180. |
| `flick_cooldown_ms` | Integer 50–2000 ms, default 300. |

## In-game settings

The native **Settings** panel is available while playing, styled like the dark onboarding screen and sized for
landscape iPhones/iPads (safe areas, scrolling content, Dynamic Type labels, 44 pt controls, accessibility labels and
identifiers):

- **Open** it with the **gear button** at the bottom centre of the game screen, or with a **three-finger long-press**
  → **Settings**. Close it with **Done** (top right). The panel immediately pauses the game loop, audio device and
  presenter (releasing held touches/keys), hides the touch overlay/gear, and resumes cleanly on close; held inputs are
  released again and the touch layout/overlay is refreshed, so nothing sticks. Backgrounding while the panel is open
  keeps the panel and its values; foregrounding keeps the panel paused until you close it.
- **Grouped navigation** (left sidebar): **Controls / Touch** (overlay, opacity, scale, layout, deadzone, lefty,
  camera drag, haptics, and the rotary stick's camera/gain/threshold/hysteresis/deadzone/activation/invert/pulse
  options), **Motion / Gestures** (all `[motion]` keys: enable/mode/camera source, tilt/rotation tuning, camera
  thresholds/pulse, smoothing/invert, recenter-on-start, debug logging, and lift/shake/twist/flick buttons and
  thresholds/cooldowns/hold), **Display / Renderer** (SDL renderer, presenter, GPU renderer, GPU VRAM scale, upscaler
  and quality, flicker fix, window scale/fullscreen, monitor, filter, fit), **Audio** (volume, mute, audio latency),
  and **Disc Image / About** (current disc/config/log paths, version, skip-launcher option and **Replace Disc
  Image…**). Every option shows a value label and help text; booleans use switches, enums use segmented controls or a
  menu for long lists, numbers use sliders + steppers. Each section has **Reset section**; **Disc Image / About**
  has **Reset all settings** (resets the options, preserving disc/card paths, recent discs and input bindings).
- **Live vs restart:** touch, motion (including enabling/disabling the sensor, mode, thresholds and gesture buttons)
  and audio volume/mute apply **live** while the panel is open and persist automatically to `config.ini` using an
  atomic replace (slider changes debounce briefly; switches/steppers/menus and panel close save immediately).
  Display/renderer options (renderer, presenter, GPU renderer/scale, upscaler/quality, flicker fix, filter, fit,
  window scale/fullscreen, monitor), audio latency, skip-launcher and replacing the disc are marked **Restart
  required** and take effect the next time the app launches.
- **Motion status / recenter:** the Motion page shows the sensor state and reason (including the Simulator/no-sensor
  fallback), calibration state, last tilt/lift and mask, plus raw gravity/acceleration/rotation when a sample is
  available. Sensor sampling pauses while the panel is open, so the card explains that; **Recenter motion** requests
  a new neutral pose that is captured when you close the panel and the game resumes.
- **Persist / invalid values:** every change is validated through `user_config.c` and the touch/motion config
  validators (`pc_touch_config_set_option`, `pc_motion_config_set_option`); invalid choices are rejected by the UI and
  never corrupt `config.ini`. Values changed in the panel are written to `Documents/Mega Man Legends PC/config.ini`
  and survive relaunch; nothing is uploaded.

**Bluetooth controllers:** MFi, Xbox, DualSense/DualShock and other controllers supported by iOS's Game Controller
framework work through SDL3's gamepad layer. Pair the controller in the iOS **Settings → Bluetooth** screen (or use
the controller's pairing mode), then launch or return to the game; connected controllers are opened at startup and
hot-plugged while playing. Logs show `pc_game: ios input: gamepad connected "<name>"` / `disconnected "<name>"` and
`pc_game: ios input: N gamepad(s) at startup`.

| PS1 button | Controller default (SDL gamepad) |
|---|---|
| `cross`, `circle`, `square`, `triangle` | South (A), East (B), West (X), North (Y) |
| `l1` / `r1` | Left / right shoulder |
| `l2` / `r2` | Left / right trigger (above 50 %) |
| `start` / `select` | Start / Back (View/Share/Select) |
| `up/down/left/right` | D-pad; the left stick also supplies directions past its dead zone |
| `l3` / `r3` | Left / right stick click |

Controller input and touch are ORed together, so they coexist: a controller can be used while the overlay stays
visible, and either can supply a button at any moment. Custom bindings in `[gamepad]` continue to work as on desktop.
On focus loss, backgrounding, resume and controller disconnect all held touch/key state is released and disconnected
'gamepads are closed/re-enumerated, so there are no stuck inputs across suspend/resume or unplug/reconnect.

Controller troubleshooting: make sure the controller is paired and awake in Settings → Bluetooth and that
`[touch] enabled=0` is not needed as a workaround (touch and controller coexist); if the controller is listed in iOS
but not opened, check the log for the `ios input: gamepad` lines and reconnect it after saving/closing the game. The
iOS Simulator has no real Bluetooth stack; controller hardware, real multi-touch, haptics and device thermal behavior
are validated on a physical iPhone/iPad in issue #30.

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
| `MML_IOS_SETTINGS` | test hook: open the native Settings panel on launch; `touch`, `motion`, `display`, `audio`, `system`, `open` (Controls / Touch) or a numeric section index (`1`..`4` = Motion..Disc/About). The panel pauses the game until `Done`/close or a script closes it; logs `pc_game: ios settings: open section=...` and `panel-open-pause` |
| `MML_IOS_SETTINGS_SCRIPT` | test hook with `MML_IOS_SETTINGS`: semicolon-separated `page:<id\|N>`, `set:<section>.<key>=<value>`, `save`, `recenter`, `close`, e.g. `page:motion;set:touch.opacity=80;set:motion.enabled=1;save;close`; runs in the panel after it appears, logging each step and the live apply/save lines |
| `MML_IOS_SETTINGS_SCRIPT_DELAY_MS` | delay between scripted Settings steps in ms (default 350) |
| `MML_TOUCH_INJECT` | test hook: comma/semicolon-separated `FRAME:down|move|up|cancel:FINGER_ID[:X:Y]` events at video-pump frames in normalized window coordinates, fed through the real SDL finger -> touch-pad mapping (`FRAME` starts at 0), including `layout=rotary` twist scripts and pulse frames. Logs `pc_game: touch inject: ... mask=0x...`; startup logs `pc_game: ios touch: rotary camera=... gain=... threshold=... hysteresis=... deadzone=... activation=... invert=... pulse_period=... pulse_duty=...`; on desktop it also forces the touch path on, and in the Simulator it drives touch-only runs without UI automation |
| `MML_MOTION_FORCE` | desktop test hook: with `MML_MOTION_FORCE=1` the desktop window keeps an enabled `[motion]` config in `PcMotionPad` for direct pure-C/unit integration; there is no desktop CoreMotion bridge |

`simctl` has no UI tap injection, so the Files picker itself is a manual step (tap **Import Disc Image…**, choose
a file, confirm the game reaches the title). The import backend, config persistence, relaunch skip, replacement and
invalid-file rejection are checked programmatically with `MML_IOS_IMPORT_SOURCE`; see `docs/building-ios.md`
("Simulator smoke") for the exact commands. No game data or test disc is committed.

Known limitations: the Files picker needs a `.cue` and its `.bin` selected together (it does not browse a folder);
a standalone `.bin` import assumes one `MODE2/2352` track; the in-game replacement menu appears in the current
window on the next launch rather than restarting the running game; touch, motion, audio and display tunables are
edited in the native Settings panel (or `config.ini`), with live vs restart-required options marked in the panel. The
original app icon/launch assets and device signing/packaging workflow are in
place; physical-device checks (R1/MetalFX/thermal/battery, real multi-touch and haptics, Bluetooth controllers,
audio route/interruption, card save across relaunch) still need a real iPhone/iPad and are tracked in issue #30
(use `tools/pc/ios_device_check.py` / `make ios-device-checklist` for the repeatable checklist and logs). The
Simulator has no R1 framebuffer fetch and no MetalFX framework, so those are device-only; see the device
checklist in [Building and running on iOS](building-ios.md).
