# Playing on Linux

For macOS building, prerequisites, the metadata snapshot and release packaging, see
[Building and playing on macOS](building-macos.md); for macOS paths, disc selection, command-line overrides and
backups, see [Playing on macOS](playing-macos.md). The launcher, config keys and controls below apply to both.

Build from your own NTSC-U Mega Man Legends disc (SLUS-00603), following
[Build and run from your own disc](building-from-your-disc.md#first-build). That guide covers CHD
and BIN/CUE inputs and the initial extraction needed for the build. The game opens your image read-only.

## First run

Run the built program with no arguments, using its absolute path if you are outside the checkout:

```sh
/path/to/MML1/build/pc/pc_game
```

The launcher opens on a normal desktop start. Choose your disc and select **Start** to save
your settings and open the game. Close the game window or press Escape to quit. F11 toggles
desktop fullscreen. The taskbar and window switcher list the launcher and the game as
**Mega Man Legends**, with a blue `MML` icon (a source build's program is `build/pc/pc_game`; in the
release archive it is called `Mega Man Legends`). GNOME's dock
and app grid (and other desktops on Wayland) take the name and icon from a desktop entry instead;
see "Dock name and icon" below.

After Start the game reads its first files from the disc and has no picture of its own yet. During
that time the window shows **Loading...** at the bottom right, in the game's own font (read from your
disc). It goes away when the game draws its first picture. Later loads look as they do on the PlayStation.

At the title, press Return (Start), then use the arrow keys to choose New Game and Z (Cross)
to confirm the menus. Wait through the opening scene, or use Start to skip it. The first ruin
then shows the player, HUD and Roll's tutorial messages; Z also advances those messages.
Keep the default controls below in mind: the arrow keys move, and Q/W (L1/R1) turn.

If an X11 launch exits with `X_GLXCreateContext` / `BadValue` on a remote or restricted display,
try SDL's EGL context path and software renderer:

```sh
SDL_VIDEO_DRIVER=x11 SDL_VIDEO_FORCE_EGL=1 SDL_RENDER_DRIVER=software /path/to/MML1/build/pc/pc_game
```

This still opens a desktop window and uses the same player settings. If no desktop is available,
the bounded headless command at the end of this guide can check startup; it does not verify display,
keyboard/gamepad interaction or audible output.

To choose an image for one run, use player mode explicitly:

```sh
/path/to/MML1/build/pc/pc_game --play --chd /path/to/MEGAMAN_LEGENDS.chd
# Or: --play --cue /path/to/MML.cue
```

No arguments, `--play`, and `--launcher` use player settings. Existing developer invocations, including
`make pc-game` and `tools/pc/game_run.py`, retain their developer defaults: headless unless `--window`,
repository disc fallback, and the existing card paths. Use `--play` when adding options to a player run.

## Launcher

The launcher opens at 800x660. The banner spans the full window width at its own proportions
(267 px tall at the default width) and follows the window when you resize it; on a short window
the page area scrolls.

- **Disc** opens the system file picker, or the built-in browser when the system picker is
  unavailable. Choose your own US CHD or CUE, or choose a previously used image from the recent
  list. Start becomes available when the executable fingerprint matches.
- **Display** sets the monitor, pixel filter, aspect or scaling mode, window scale and fullscreen.
- **Audio** sets the device latency, volume and mute. Latency 0 uses the backend default.
- **Controls** captures the next keyboard key or controller input for a selected binding.
  Each button shows its input; a binding left at its default shows the default input (for
  example `Up`, `Return` or `a`; Start's second default key, Keypad Enter, is not shown), and
  `None` when there is no default. Reset restores the default for one binding. Reset all
  restores the whole layout.
- **Memory cards** sets card 1's path and optionally enables card 2 with its own path.
  Relative paths are resolved beside the config file.
- **Advanced** selects an SDL renderer and can skip the launcher on later starts.
- **Generic settings pages** appended to the sidebar from the shared option registry (`src/pc/game/settings_registry.{c,h}`,
  the same metadata/defaults/validators the iOS Settings panel uses): **Controls / Touch**, **Motion / Gestures**,
  **Display / Renderer** (presenter, GPU renderer/scale, upscaler/quality, flicker fix and the rest of `[display]`),
  **Audio options** (volume, mute, audio latency) and **Disc / About** (skip launcher and the replace-disc action).
  They auto-render a widget per option kind (checkbox, slider/stepper, enum combo, action button) with help text,
  default/reset buttons (**Reset section**, **Reset all settings**) and a **(restart)** badge for options that only
  take effect on the next launch. Changes are kept in memory and saved to `config.ini` when you press **Start**, as
  with the other pages. All `[touch]`/`[motion]` CLI/INI options are also listed in the config table below.

Use Tab and Enter or the gamepad's directional pad and confirm button to navigate. For a
native file picker, close the picker first to return to the launcher. Quit, Escape and the
window close control leave the config file as it was.

Use `--launcher` to open the launcher even with a disc argument or with Skip enabled.
Holding Shift at startup also overrides Skip when the desktop driver exposes the startup
modifier state. Shift may go undetected if the game has no focused window, which is
expected on Wayland. Use `--launcher` in that case. An explicit `--chd` or `--cue`
starts directly by default. `--no-launcher` starts directly using the configured
disc if needed. Headless runs go directly to the game.

### Dock name and icon

GNOME's dock, the app grid and other Wayland desktops name a window after an installed desktop
entry that matches its app id (`org.mml1.MegaManLegends`); without one they show a generic gear
icon. To add one, run once:

```sh
/path/to/pc_game --install-desktop
```

(in the release archive the program is `"Mega Man Legends"`). It writes the entry and its icons into
your own `$XDG_DATA_HOME` (default `~/.local/share`), without `sudo`; nothing is installed unless you
ask. It also puts a **Mega Man Legends** shortcut with the desktop icon (white **MML1** on cyan) on your
desktop (your desktop folder as `xdg-user-dir DESKTOP` names it, usually `~/Desktop`; without one it
says so and skips it). If GNOME shows the shortcut greyed out, right-click it and choose **Allow
Launching** (the install already asks `gio` to mark it trusted, which GNOME usually accepts). After
that, start the game from the app grid or the desktop (**Mega Man Legends**) or as before. The entry
starts the program that wrote it: if you move that program, run `--install-desktop` again from its
new place. `--uninstall-desktop` removes the entry, the icons and the desktop shortcut. GNOME may need
the app restarted, and on some setups a log-out, to pick up a new icon. The running game's own window
icon stays white **MML** on blue. Windows needs none of this: `Mega Man Legends.exe` carries the
desktop icon itself.

A program file cannot carry its own icon on Linux. Instead, each time the launcher opens on your
desktop, the program makes sure the 256-pixel desktop icon exists under
`$XDG_DATA_HOME/icons/hicolor/256x256/apps/` and sets it as the program file's custom icon
(`gio set ... metadata::custom-icon`, silently; nothing else is installed). GNOME Files shows it the
next time it reads the folder: press **F5** (or reopen the folder) if a Files window was already open;
if Files still shows an older picture, quit it with `nautilus -q` and open it again (it caches icon
images). Copying the program to another place starts without the icon until the launcher has opened
there once.

In a source checkout `make install-desktop` (and `make uninstall-desktop`) does the same for
`build/pc/pc_game`, without the desktop shortcut.

## Config and saves

On Linux, config is `$XDG_CONFIG_HOME/mml-pc/config.ini`, falling back to
`$HOME/.config/mml-pc/config.ini`. Player card 1 is `$XDG_DATA_HOME/mml-pc/card1.mcd`, falling back
to `$HOME/.local/share/mml-pc/card1.mcd`. Empty or relative XDG directory values use the HOME
fallback. On macOS, both default to `~/Library/Application Support/Mega Man Legends PC/`
(`config.ini`, `card1.mcd`, `card2.mcd`); see [Playing on macOS](playing-macos.md). An absolute
`XDG_CONFIG_HOME` or `XDG_DATA_HOME` overrides that root on macOS too. On iOS the container's
`Documents/Mega Man Legends PC/` holds `config.ini` and the cards (File Sharing/open-in-place,
visible in Files; `XDG_*` is ignored), with `Library/Application Support/Mega Man Legends PC/` for
app-support cache/metadata; see [Building and running on iOS](building-ios.md) and [Playing on iPhone and iPad](playing-iphone.md).
Config directories are created when you first save from the launcher or start directly; data directories and a blank card are created when the
persistent card is first opened. Back up the card while the game is closed. Card 2 is absent by default;
explicit `--card1 PATH` / `--card2 PATH`, scratch and disabled-card options still work (see
[Memory cards](pc-card.md#memory-card)). Developer card defaults remain under `mml-port/cards/`.

For example:

```ini
[game]
disc=/absolute/path/to/MEGAMAN_LEGENDS.chd
scale=2
fullscreen=false
audio_latency=67

[keyboard]
cross=Space
start=Return

[gamepad]
cross=south
l2=left_trigger
```

| `[game]` key | Value and default |
| --- | --- |
| `disc` | CHD or CUE filename; no default. Relative paths are relative to the config directory. `--chd` / `--cue` overrides it. |
| `scale` | Integer 1–8; default 2 (640 × 480 initially). `--scale N` overrides it. |
| `fullscreen` | `true` / `false` or `1` / `0`; default false. `--fullscreen` starts fullscreen; F11 toggles it. |
| `audio_latency` | Integer 20–180, in milliseconds; omitted uses the backend's 66.7 ms trough target. `--audio-latency MS` overrides it. |

| Section | Key | Value and default |
| --- | --- | --- |
| `[display]` | `monitor` | Integer 0–2,147,483,647. Default 0 for the primary display. Positive numbers select a display in SDL's enumeration order, starting at 1. A display that is missing at startup falls back to the primary. On Wayland the compositor places windowed windows. |
| `[display]` | `filter` | `nearest` (default) or `linear` for texture scaling. |
| `[display]` | `fit` | `4:3` (default) letterboxes the game picture. `integer` scales in whole multiples and `stretch` fills the window. |
| `[display]` | `renderer` | `auto` (default) or a renderer compiled into SDL. The Linux static build provides `opengl`, `opengles2`, `vulkan`, `gpu` and `software`. `SDL_RENDER_DRIVER` overrides this setting. Startup can fall back to software. |
| `[display]` | `presenter` | Provisional macOS option (issue #18): `auto` (default) / `sdl` keep the existing SDL_Renderer path, `metal` selects the opt-in Metal presenter for the software picture (`--presenter auto|sdl|metal` overrides it). See [Playing on macOS](playing-macos.md#provisional-metal-presenter-issue-18). |
| `[display]` | `upscaler` | Provisional macOS option (issue #19): `off` (default), `fsr1` (FSR 1 EASU+RCAS Metal passes) or `metalfx-spatial` (macOS 13+ MetalFX Spatial). Default off keeps every existing path unchanged; an upscaler switches presenter `auto` to Metal, logs its reason and disables itself when unavailable. `--upscaler off|fsr1|metalfx-spatial` overrides it. See [Playing on macOS](playing-macos.md#provisional-upscalers-fsr-1-and-metalfx-spatial-issue-19). |
| `[display]` | `upscale_quality` | Provisional macOS option (issue #19): `native` (Native/AA, 1.0x), `quality` (default, 1.5x), `balanced` (1.7x), `performance` (2.0x) or `ultra-performance` (3.0x). The software picture's internal resolution is fixed at 320x240, so quality is logged and applies with the scaled GPU renderer (R1). `--upscale-quality` (also `--upscaler-quality`) overrides it. |
| `[touch]` | `enabled`, `opacity`, `scale`, `layout`, `deadzone`, `lefty`, `camera_drag`, `haptic`, `rotary_gain`, `rotary_threshold`, `rotary_hysteresis`, `rotary_deadzone`, `rotary_activation`, `rotary_invert`, `rotary_camera`, `rotary_pulse_period`, `rotary_pulse_duty` | iOS on-screen controls (issues #29/#32); defaults `1`, `55`, `100`, `dpad`, `20`, `0`, `0`, `1`, `100`, `30`, `8`, `1`, `35`, `0`, `hold`, `8`, `50`. `layout=rotary` is the combined radial-arrows + twist L1/R1 camera stick (clockwise -> R1 by default; `rotary_camera` `hold`/`pulse`/`off`). Full values, layout, gestures and controller pairing/troubleshooting are in [Playing on iPhone and iPad](playing-iphone.md#touch-controls-and-controllers). The settings parse on every platform and are ignored by the desktop window unless touched controls are active on iOS or the `MML_TOUCH_INJECT` test hook is set. |
| `[motion]` | `enabled`, `mode`, `camera_source`, `tilt_sensitivity`, `tilt_full_scale`, `tilt_deadzone`, `tilt_hysteresis`, `invert_x`, `invert_y`, `smoothing_ms`, `rotation_full_scale`, `camera_sensitivity`, `camera_threshold`, `camera_hysteresis`, `camera_pulse`, `camera_pulse_period`, `camera_pulse_duty`, `recenter_on_start`, `debug`, `debug_interval`, `gesture_hold_ms`, `lift_button`, `lift_threshold`, `lift_confirm_frames`, `lift_cooldown_ms`, `shake_button`, `shake_threshold`, `shake_window_ms`, `shake_cooldown_ms`, `twist_button`, `twist_threshold`, `twist_cooldown_ms`, `flick_button`, `flick_threshold`, `flick_cooldown_ms` | Native iOS CoreMotion controls (issue #33); all off by default (`enabled=0`, `mode=off`, lift gesture `cross` at 0.35 g, optional shake/twist/flick buttons `none`). `mode=off|camera|move|both`; `camera_source=roll|twist|pitch_rate`; tilt/rotation are recentered, filtered, deadzoned and ORed with touch/gamepad; `debug=1` logs raw/calibrated motion to `ios-last.log`. Full values, tuning table, lift-to-jump and gesture thresholds are in [Playing on iPhone and iPad](playing-iphone.md#touch-controls-and-controllers). Parsed on every platform (ignored on desktop), validated in `PcMotionConfig` for the settings UI (#34). |
| `[audio]` | `volume` | Integer 0–100, default 100. Controls the output device. |
| `[audio]` | `mute` | 0 (default) or 1 to silence the device. WAV recordings use the original samples. |
| `[cards]` | `card1` | Path to the first card. Empty by default, using the player card path above. `--card1 PATH` or `--no-card1` overrides it. |
| `[cards]` | `card2` | 0 (default) leaves port 2 empty. 1 enables it. `--card2 PATH` enables it for one run and `--no-card2` disables it. |
| `[cards]` | `card2_path` | Path to the second card when enabled. Empty by default, using `card2.mcd` beside the default card 1 path. |
| `[launcher]` | `skip` | Launcher preference, 0 (default) or 1. |
| `[launcher]` | `recent1` | Most recent disc path. Empty by default. |
| `[launcher]` | `recent2` | Second recent disc path. Empty by default. |
| `[launcher]` | `recent3` | Third recent disc path. Empty by default. |
| `[launcher]` | `recent4` | Fourth recent disc path. Empty by default. |
| `[launcher]` | `recent5` | Fifth recent disc path. Empty by default. |
| `[launcher]` | `recent6` | Sixth recent disc path. Empty by default. |
| `[launcher]` | `recent7` | Seventh recent disc path. Empty by default. |
| `[launcher]` | `recent8` | Eighth recent disc path. Empty by default. |

Keys and section names are case-sensitive. Blank lines and whole lines starting with `#` or `;`
are ignored. Leading and trailing whitespace is trimmed from unquoted values. Spaces inside a path,
`=`, `#`, `;` and UTF-8 characters are literal. Relative paths resolve from the config directory.
Card and recent paths can use double quotes to keep edge whitespace or to escape a character with
`\"`, `\\`, `\n`, `\r` or `\t`. The existing `[game]` disc value is also literal unless the
preceding line is `# mml-pc: quoted disc paths`, which enables the same double-quoted path syntax for
that assignment. Shell expansion and trailing comments are unsupported. Invalid entries warn on one
line and use the default. Unknown keys or sections also warn. Settings are loaded at startup, so
restart after edits.

## Controls

The config keys in the first column work in both `[keyboard]` and `[gamepad]`. Missing entries keep
these defaults. Keyboard values are SDL scancode names, such as `Z`, `Space`, `Return`, `Right Shift`
or `Up`. Gamepad values are SDL mapping names, such as `a`, `b`, `x`, `y`, `back`, `start`, `leftstick`,
`rightstick`, `leftshoulder`, `rightshoulder`, `dpup`, `dpright`, `dpdown`, `dpleft`; the positional aliases
`south`, `east`, `west`, `north` and the axes `left_trigger`, `right_trigger` also work. `none` disables a
binding. Escape and F11 are reserved for the window.

| PS1 button / config key | Keyboard | SDL gamepad |
| --- | --- | --- |
| `up`, `right`, `down`, `left` | Arrow keys | D-pad; left stick also supplies directions |
| `cross` | Z | South (A) |
| `circle` | X | East (B) |
| `square` | A | West (X) |
| `triangle` | S | North (Y) |
| `l1`, `r1` | Q, W | Left, right shoulder |
| `l2`, `r2` | 1, 2 | Left, right trigger |
| `start` | Return or keypad Enter | Start |
| `select` | Right Shift | Back / Select |
| `l3`, `r3` | Unbound | Left, right stick click |

Each configured button replaces its default binding (including both Enter keys for Start). Several
buttons may share a source. Left-stick directions remain active alongside configured digital D-pad
bindings. The bindings change host input only; the game's controls and menus are unchanged.

For a bounded headless check using the player config and paths:

```sh
/path/to/MML1/build/pc/pc_game --play --headless --frames 2 --card1-scratch
```

This skips display and audio-device settings. The scratch-card
option keeps the persistent card untouched. Further developer options are in [commands.md](commands.md).

Window startup first probes SDL video and a hidden renderer in a child process. A fatal GLX error
in that probe makes the parent select EGL before its own SDL initialization. Returned failures
still retry EGL and then software rendering; startup logs the selected backend. The desktop
check is plain `SDL_VIDEO_DRIVER=x11 build/pc/pc_game` on the user's X11 session.

## Performance

The current port models 60 fields per second: 16.667 ms per field. The virtual clock checks that
contract in `src/pc/runtime/clock.c`; many game passes span two fields. In a window,
`src/pc/sdl/video.c` disables SDL renderer vsync and uses `SDL_DelayNS` to pace presentation at that
rate. After drawing, it waits for the later of the absolute deadline and the previous
completion plus 15 ms minus the shortest of the last eight present times (capped at 15 ms).
This estimates a 15 ms gap between completions while allowing time for the renderer. If a
present completes more than two fields (33.333 ms) after its deadline, the schedule re-anchors
one field from completion.
`reanchors` counts these events, including those caused by the synthetic `--test-late` delay.
Sustained overload can still lower the attained rate. Headless developer runs advance virtual
time without wall-clock pacing.

Loading follows the original CD timing. Since 2026-12-01 that includes the CPU time the game
spends setting up a stage (the stage set-up charge, m7-cdcharge5), so a stage's first disc
reads finish when they did on the console. `build/pc/pc_game --no-stage-setup-charge` turns this off
(the behaviour before 2026-12-01, kept for comparisons); `--cd-timing off` turns off all modelled
CPU time. Faster loading is planned as an option after 1.0.

For a timing capture, build the PC program and run from the checkout:

```sh
mkdir -p build/pc/perf
nice .venv/bin/python tools/pc/game_run.py --frames 1200 --timeout 120 \
  -- --window --perf-log build/pc/perf/title.csv
.venv/bin/python tools/pc/perf_report.py build/pc/perf/title.csv --first 100
```

Add `--press-file config/pc_play_area2.press` before `--` and use `--frames 4300 --timeout 300` for
the New Game route through area 2. In player mode, `pc_game --play --perf-log ABSOLUTE_PATH` keeps
the player's settings; the log destination must still be under this checkout's `build/` directory.
Recording is opt-in; normal play does not sample these clocks or write a performance log.

The CSV contains one row per virtual field. In a window, `interval_ns` measures consecutive
`SDL_RenderPresent` completion timestamps; compositor scanout and input-to-display latency are not
measured. `game_cpu_ns` counts game-thread CPU between frontend observers, including the software
GPU and sound mixer. `thread_cpu_ns` also includes the frontend's CPU work. Both exclude sleeping
and the CSV write itself. `render_present_ns` is wall time for RGB conversion, event handling,
texture upload, drawing and presentation, excluding the timer wait in `wait_ns`. The first row has
no preceding interval or CPU sample and the summary excludes it. A headless capture installs the
software GPU too, but has no presentation, render time or timer wait; its intervals are observer
intervals, not display intervals.

`queued_frames` is the device ring depth in 44,100 Hz stereo sample frames (divide by 44.1 for ms).
`device` says whether an audio device is active. `underruns`, `stalls` and `dropped` are cumulative
backend counters: empty-ring incidents, faded stops, and discarded sample frames. A zero count
with `device=0` does not establish audio playback quality. The summary reports counter increments
inside the selected fields, plus final totals, and nearest-rank p50/p95/p99/max for times and queue
depth. Filters `--first`, `--last`, `--stage` and `--window` are inclusive; window IDs accept `0x`.
The summary also reports mean fields/s, minimum interval, intervals below 15 ms, re-anchor
increments and ending-minus-starting queue depth. Older logs without `reanchors` remain readable;
their re-anchor count is unknown.
The log stops at 216,000 rows (about one hour at 60 Hz, typically ~16 MB, at most 64 MB),
closes with one stderr message, and play continues. An interrupted capture can leave an incomplete buffered tail, which the summary refuses.

A historical desktop measurement on 2026-11-11 (Ryzen 9 5900XT, Wayland/OpenGL, scale 2, live audio)
compared the old timer with the completion-anchored timer. These are field intervals, not game-pass
times or guarantees for other systems:

| Scene / sampled fields | p95 ms before / after | maximum ms before / after | intervals below 15 ms before / after |
|---|---|---|---|
| Title / 2,200 | 19.619 / 17.871 | 32.507 / 31.695 | 863 / 0 |
| New Game through area 2 / 8,400 | 24.388 / 17.767 | 52.292 / 304.546 | 3,750 / 0 |

Mean intervals rose from 16.667 to 17.397 ms at title and from 16.672 to 17.440 ms on the area 2
route: catch-up bursts disappeared, while the timer's presentation cost lowered the attained rate.
The area 2 after capture still recorded three audio fade/stall events, with zero empty-ring underruns
or dropped frames. Its longest delay spent 288.114 ms in frontend/render work but only 3.742 ms of
thread CPU. A supplementary quiet replay with temporary SDL phase wrappers recorded no audio
events, with maximum intervals of 33.227 ms before and 30.872 ms after; no wrapped SDL call exceeded
50 ms. This does not resolve the earlier delay's cause or establish smooth audio in every scene.
Baseline logger revision: `7b91543bf`; final timing revision: `c3b90c79a`.

The subsequent absolute-deadline measurement (m7-pcperf2, timing revision `04bb90fc4`) used the
merged game at `cfbcd57d9`, Wayland/OpenGL, scale 2 and live audio. Both timers used CPUs 16-23
and `LP_NUM_THREADS=4`; the before binary substituted only the merged base's video implementation,
keeping the new timing-struct ABI. Each row covers 8,400 fields (about 140 seconds). These controlled
reruns supersede the historical numbers for the current timer; they do not reproduce its host load.

| Scene | fields/s before / after | after p50 / p95 / p99 / max ms | queue drift before / after (sample frames) |
|---|---|---|---|
| Title | 59.340955 / 60.000006 | 16.666 / 16.718 / 16.748 / 18.856 | +217 / +12 |
| New Game through area 2 | 59.231385 / 60.000072 | 16.666 / 16.714 / 16.750 / 19.351 | +144 / +220 |
| Continue, stage 16 | 59.295980 / 59.999989 | 16.666 / 16.720 / 16.761 / 21.230 | +40 / +264 |
| Continue, stage 3 | 59.245522 / 59.999975 | 16.666 / 16.708 / 16.741 / 18.484 | -269 / +431 |
| Continue, stage 27 | 59.021396 / 60.000031 | 16.666 / 16.717 / 17.219 / 23.043 | +70 / -25 |
| Longer stage-3 replay | 59.148123 / 60.000003 | 16.666 / 16.719 / 16.880 / 20.114 | +97 / +26 |
| Kattelox press-file replay | 59.259064 / 60.000017 | 16.666 / 16.709 / 16.747 / 18.656 | +133 / -24 |

All after selections met 60 Hz within 0.1%, with zero intervals below 15 ms, re-anchors, underruns,
audio stalls or dropped samples. Their queues peaked at 4,128 frames. Endpoint queue differences
include device callback timing and do not establish a long-term drift rate. The seven paired game
event recordings were byte-identical. Kattelox used `config/pc_play_kattelox.press` through pass
27,000, with passes 22,800-26,999 selected in stage 3, window `0x16`.

The earlier 304.546 ms area-2 delay was not reproduced. Temporary wrappers around texture creation,
upload, draw, present, event polling, delay and `realloc` found no call over 20 ms during the selected
area-2 interval, under either concurrent tool tests or a quiet replay. Quiet maximum interval was
18.644 ms; concurrent maximum was 30.277 ms. A separate before-timer stage-27 run did stall for
326.343 ms (309.891 ms frontend/render wall time, 8.829 ms thread CPU), so the symptom is not tied
to area-2 loading. The evidence suggests an intermittent display/driver or scheduling wait; it does
not distinguish shader work, upload synchronization or compositor blocking. No production rendering
change is justified by this evidence. The bounded recovery handles a synthetic 288 ms present stall
with one re-anchor and no burst; it does not prevent an external stall itself.

Raw captures, command manifests, binary hashes, phase wrappers and summaries are retained locally
under `build/pc/perf/m7-pcperf2/`; the task report records the full validation range.

The m7-soak3 paired headless run at `a0abad7b6` completed three hours per scenario, then
30 minutes per scenario with owned CPU pressure workers, on farm node `white-box`. The route
completed 23/3 cycles and the save/menu scenario 14/2 cycles (isolated/loaded). Independent
controller processes now enqueue presses without a game-side wait; separate sampler processes
scan files and validate saves. Recorded route presses keep their exact future pass targets.

| Scenario | duration | gaps >50 ms | maximum gap ms | minutes outside 60 Hz +/-1% | verdict |
|---|---|---|---|---|---|
| Route, no owned load | 3 h | 38 | 165.739 | 2 of 179 | FAIL |
| Save/menu, no owned load | 3 h | 30 | 166.623 | 2 of 179 | FAIL |
| Route, owned load | 30 min | 0 | none >50 | 9 of 29 | FAIL |
| Save/menu, owned load | 30 min | 0 | none >50 | 7 of 29 | FAIL |

The earlier soak2 had 10/11 isolated gaps and 1/0 loaded gaps. Its review identified 19 of
22 gaps as synchronous sampler/controller waits. That rendezvous is removed, but the new run
does not pass release timing. Of its 68 gaps, 66 occur together at elapsed 9532-9576 seconds
with 41.982-160.941 ms of game-thread runnable delay. That includes the large times attributed
to the nonblocking input queue: being descheduled inside a queue call is still possible.
"No owned load" does not mean an exclusive farm host. The remaining route gaps, at 1034.634
and 8017.725 seconds, are core waits with zero measured runnable delay and no proven call.
Wrapped libc I/O takes at most 0.012484 ms in any gap; all gaps have zero minor/major faults.
The earlier CD/card stalls were not reproduced, so no production stall fix is justified.
Resolving the two core waits is a medium follow-up: trace syscall entry/exit and sleep stacks,
including stdio flush/open/close paths not covered by the current wrappers, then repeat the
paired acceptance run. The existing budgets remain unchanged.

All four runs meet the measured memory, descriptor, file-size and virtual-clock budgets;
late RSS/heap slopes stay below 0.053 MiB/h, descriptors stay at 12 in the last half, and
virtual drift and null-sink audio counters remain zero. These are bounded route/save/attract
checks. Desktop video, real audio underruns and hardware clock drift remain user checks.
Telemetry, manifests and every gap's phases are retained under
`build/pc/soak3-r1/evidence/farm/build/pc/`; the task report records checks and the full range.
