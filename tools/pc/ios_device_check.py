#!/usr/bin/env python3
"""Repeatable iPhone/iPad validation checklist and bounded smoke/perf runner (issue #30).

    .venv/bin/python tools/pc/ios_device_check.py --list
    .venv/bin/python tools/pc/ios_device_check.py run --simulator UDID [--disc MML.cue] [--out DIR]
        [--scenarios all|title,newgame-ruin,perf,simulator-regression] [--frames N] [--timeout S]
        [--perf-log] [--audio-wav] [--frame-dumps N,N] [--keep-disc]
    .venv/bin/python tools/pc/ios_device_check.py run --device UDID [--app APP] [--out DIR]
        [--scenarios all|title,metal-r1,newgame-ruin,perf] [--timeout S] [--perf-log] [--audio-wav]
    .venv/bin/python tools/pc/ios_device_check.py analyze-log FILE [--scenario title] [--mode device|simulator]
        [--out DIR]

The runner writes every log, JSON/Markdown report, perf CSV and optional PNG/WAV under build/ios-check/ by default
(never the repository's tracked tree or committed game data). Scenario runs are bounded by --frames and --timeout;
it is intended for a physical iPhone/iPad attached to a Mac with Xcode's `devicectl` (Developer Mode, trusted) after
signing with tools/pc/ios_device.py; the simulator mode is a host-side smoke/perf diagnostic. Hardware-only checklist
items (Files picker taps, Bluetooth controller pairing, haptics/multi-touch, audio route/interruption, battery/thermal
soak, suspend/resume) stay MANUAL in the report and are described in docs/building-ios.md.
"""
import argparse
import datetime as dt
import json
import os
import plistlib
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import ios_app  # noqa: E402
import ios_device  # noqa: E402
import perf_report  # noqa: E402

APP_ID = ios_app.app_identity()[1]
DEFAULT_SIM_APP = ROOT / "build/ios-sim/Mega Man Legends.app"
DEFAULT_DEVICE_APP = ROOT / "build/ios-device/signed/Mega Man Legends.app"
DEFAULT_OUT_ROOT = ROOT / "build/ios-check"
MAX_TIMEOUT = 300

# The fixed, repeatable checklist (automated scenarios share their id with a checklist item).
CHECKLIST = [
    {"id": "package", "title": "Bundle/signing validation", "kind": "host", "scenario": None,
     "details": "tools/pc/ios_app.py --check APP; tools/pc/ios_device.py check APP; embedded development/ad-hoc/"
                "distribution profile, entitlements, arm64, iOS 16 min, landscape/hidden status bar, icon+launch assets, "
                "three metallibs; no game data or secrets in the bundle/repository."},
    {"id": "title", "title": "Bounded title smoke", "kind": "auto", "scenario": "title",
     "details": "Launch to the title in landscape; log video=uikit presenter=metal, device/GPU/scale/default and scale "
                "reason, title stage=1 window=0x00000014, and frames N reached; on Simulator R1 logs the explicit "
                "framebuffer-fetch fallback and MetalFX stays greyed."},
    {"id": "newgame-ruin", "title": "Title -> New Game -> intro -> first ruin", "kind": "auto-or-manual",
     "scenario": "newgame-ruin",
     "details": "Bounded smoke from the title into New Game and the intro/first ruin (MML_TOUCH_INJECT START/Cross or a "
                "controller); confirm playable first-ruin movement and no crash. Touch injection coordinates are computed "
                "from the logged safe-area layout; visual play is a manual confirmation."},
    {"id": "metal-r1", "title": "Metal R1 renderer", "kind": "auto-or-manual", "scenario": "metal-r1",
     "details": "Physical device only: gpu_renderer=metal scale=... with no software fallback; compare title/opening/"
                "menus/first ruin against MML_IOS_GPU_RENDERER=soft for seams, scaled VRAM edges, 24-bit, ABR 0-3, mask "
                "bit, dither/Gouraud; Simulator must still log the framebuffer-fetch fallback."},
    {"id": "fsr1-flicker", "title": "FSR1 + fix-flicker", "kind": "auto-or-manual", "scenario": "metal-r1",
     "details": "MML_IOS_UPSCALER=fsr1 over software and R1; --fix-flicker on|f1|f2 near-plane clipping / depth-tested "
                "opaque 3D; check no seams/flicker and option-off matches software. MetalFX Spatial/Temporal are either "
                "available (including iOS 17.4 reactive mask) or greyed with the logged reason; never crash."},
    {"id": "upscalers", "title": "Upscaler availability list", "kind": "manual", "scenario": None,
     "details": "Optional device runs: MML_IOS_UPSCALER=metalfx-spatial / metalfx-temporal / fsr1 / off; FSR2/3 and "
                "DLSS remain greyed. Record the video metal_fx_* fields and grey reasons."},
    {"id": "disc-import", "title": "Disc image import / Files", "kind": "manual", "scenario": "import-sim",
     "details": "Device: fresh install shows onboarding; Import Disc Image... picker selects .chd or .cue+.bin, copies, "
                "validates the US fingerprint, saves relative disc=import/current/...; replace via three-finger menu; "
                "reject a bad file leaving config/current unchanged. Simulator scripted import is automated with "
                "MML_IOS_IMPORT_SOURCE when --disc is passed."},
    {"id": "touch", "title": "Touch overlay / multi-touch", "kind": "manual", "scenario": "newgame-ruin",
     "details": "Device: overlay clears Dynamic Island/notch and home indicator in both landscape orientations; "
                "simultaneous d-pad/analog + face + shoulder multi-touch; [touch] scale/opacity/layout/deadzone/lefty/"
                "camera_drag/haptic; no stray presses from palm or three-finger Disc Image menu; no stuck input across "
                "background/resume or interruption."},
    {"id": "gamepad", "title": "Bluetooth controller", "kind": "manual", "scenario": None,
     "details": "Pair MFi/Xbox/DualSense in Settings -> Bluetooth; verify startup detection, hotplug, disconnect/"
                "reconnect, OR coexistence with touch overlay, [gamepad] bindings and 'ios input: gamepad' log lines."},
    {"id": "motion", "title": "CoreMotion tilt/gesture controls", "kind": "manual", "scenario": None,
     "details": "Physical device with [motion] enabled=1: tilt move arrows/camera L1/R1, physical lift-to-jump Cross, "
                "optional shake/twist/flick buttons, recenter/calibration, cooldowns, invert/deadzone/smoothing and OR "
                "coexistence with touch/gamepad; logs 'pc_game: ios motion: enabled=...' and 'sensor=available'; "
                "Simulator logs 'sensor=unavailable reason=iOS Simulator has no motion sensors' without crashing."},
    {"id": "save-continue", "title": "Card save/continue across relaunch", "kind": "manual", "scenario": None,
     "details": "Create a save in-game, quit from the app switcher, relaunch and Continue from the card; verify "
                "Documents/Mega Man Legends PC/card1.mcd (and .lock) survives relaunch and backup/import; check "
                "config.ini changes persist."},
    {"id": "lifecycle", "title": "Suspend/resume/lifecycle", "kind": "manual", "scenario": "lifecycle-sim",
     "details": "Background the app (Home/Settings), foreground it, lock/unlock; expect will_resign_active actions=0x5, "
                "did_enter_background, will_enter_foreground, did_become_active actions=0x2, audio/session recovery and "
                "no crash/stale frame. Simulator background/foreground is scripted by the simulator scenario."},
    {"id": "audio", "title": "Audio route and interruption", "kind": "manual", "scenario": None,
     "details": "Play with speaker and Bluetooth/headphones; change route in Control Center, take a call/Siri/Alarm "
                "interruption, verify AVAudioSession category=AVAudioSessionCategoryPlayback, pause on interruption and "
                "resume after; optional --audio-wav capture is automated in the perf scenario."},
    {"id": "perf", "title": "Performance / memory capture", "kind": "auto-or-manual", "scenario": "perf",
     "details": "Bounded run with --perf-log (CSV copied under build/ios-check), optional --audio-wav and --dump-frame PNGs; "
                "record startup scale/default/cap reason and (Simulator) sampled RSS; on device also note battery drain "
                "and thermal state during sustained play."},
    {"id": "memory-thermal", "title": "Memory / battery / thermal notes", "kind": "manual", "scenario": None,
     "details": "Measure sustained play (15+ min) at default iPhone/iPad scale: battery %, Low Power Mode behavior, "
                "thermal pressure (nominal/fair/serious/critical) and scale/budget clamp reasons in the log, no jetsam/OOM, "
                "background memory-warning recovery. Record numbers in the report notes."},
    {"id": "simulator-regression", "title": "Simulator regression", "kind": "auto", "scenario": "simulator-regression",
     "details": "Simulator: R1 explicit framebuffer-fetch fallback, software GPU through Metal presenter to title, "
                "MetalFX Spatial/Temporal greyed with the Simulator reason, scale_reason=iOS Simulator conservative cap."},
]


def checklist_by_id():
    return {item["id"]: dict(item) for item in CHECKLIST}


# ---- pure log / layout / perf helpers -----------------------------------------------------------------------------

VIDEO_RE = re.compile(
    r"pc_game: video=(\S+) presenter=(\S+) device=(.*?) family=(\S+) arch=(\S+) gpu=(\S+) "
    r"metal_fx_spatial=(\d+) metal_fx_temporal=(\d+) metal_fx_temporal_reactive=(\d+) "
    r"max_gpu_scale=(\d+) default_gpu_scale=(\d+)(?: scale_reason=(.*))?$", re.M)
GPU_RE = re.compile(
    r"pc_game: gpu_renderer=metal scale=(\d+) requested=(\d+) default=(\d+)(?: cap=(.*?))? "
    r"policy_max=(\d+)(?: policy=(.*?))? device=(.*)$", re.M)
GPU_FALLBACK_RE = re.compile(r"pc_game: gpu_renderer=metal unavailable: (.*?); using the software GPU", re.M)
TITLE_RE = re.compile(r"pc_game: (?:stage visit pass=\d+ stage=1 win=20|state .*stage=1 .*window=0x00000014)")
NEWGAME_RE = re.compile(r"pc_game: stage visit pass=\d+ stage=0 win=19\b")
NEWGAME_PLAY_RE = re.compile(r"pc_game: stage visit pass=\d+ stage=0 win=19 .*play=1")
FRAMES_RE = re.compile(r"pc_game: frames (\d+) reached")
TOUCH_RE = re.compile(
    r"pc_game: ios touch: enabled=(\d+) layout=(\w+) scale=(\d+) opacity=(\d+) deadzone=(\d+) lefty=(\d+) "
    r"camera_drag=(\d+) haptic=(\d+) window=(\d+)x(\d+) safe=([\d.]+),([\d.]+),([\d.]+),([\d.]+)")
TOUCH_ROTARY_RE = re.compile(
    r"pc_game: ios touch: rotary camera=(\w+) gain=(\d+) threshold=(\d+) hysteresis=(\d+) deadzone=(\d+) "
    r"activation=(\d+) invert=(\d+) pulse_period=(\d+) pulse_duty=(\d+)")
TOUCH_INJECT_RE = re.compile(r"pc_game: touch inject: frame=(\d+) (\w+) id=(\d+) x=([\d.]+) y=([\d.]+) mask=0x([0-9a-fA-F]+)")
MOTION_RE = re.compile(
    r"pc_game: ios motion: enabled=(\d+) mode=(\w+) camera_source=(\w+) tilt_sens=(\d+) tilt_full=(\d+) "
    r"tilt_deadzone=(\d+) tilt_hysteresis=(\d+) invert_x=(\d+) invert_y=(\d+) smoothing_ms=(\d+) "
    r"rotation_full=(\d+) camera_sens=(\d+) camera_threshold=(\d+) camera_hysteresis=(\d+) camera_pulse=(\d+) "
    r"pulse_period=(\d+) pulse_duty=(\d+) recenter_on_start=(\d+) debug=(\d+) debug_interval=(\d+)")
MOTION_GESTURES_RE = re.compile(
    r"pc_game: ios motion: gestures hold_ms=(\d+) lift=(\w+)/(\d+)/(\d+)/(\d+) "
    r"shake=(\w+)/(\d+)/(\d+)/(\d+) twist=(\w+)/(\d+)/(\d+) flick=(\w+)/(\d+)/(\d+)")
MOTION_SENSOR_RE = re.compile(r"pc_game: ios motion: sensor=(\w+)(?:[ \t]+(.*))?$", re.M)
AUDIO_WAV_RE = re.compile(r"pc_game: --audio-wav: (\d+) frames|pc_game: audio:")
LIFECYCLE_RE = re.compile(r"pc_game: ios lifecycle: (\w+)")


def parse_startup_report(log):
    """Extract the structured startup/title/touch fields from a pc_game iOS log."""
    out = {"video": None, "gpu": None, "gpu_fallback": None, "title": False, "newgame_ruin": False,
           "frames_reached": None, "touch": None, "touch_injects": [], "motion": None, "metal_health": None,
           "lifecycle": [], "audio": False, "errors": []}
    m = VIDEO_RE.search(log)
    if m:
        out["video"] = {
            "video": m.group(1), "presenter": m.group(2), "device": m.group(3), "family": m.group(4),
            "arch": m.group(5), "gpu": m.group(6), "metal_fx_spatial": int(m.group(7)),
            "metal_fx_temporal": int(m.group(8)), "metal_fx_temporal_reactive": int(m.group(9)),
            "max_gpu_scale": int(m.group(10)), "default_gpu_scale": int(m.group(11)),
            "scale_reason": (m.group(12) or "").strip(),
        }
    m = GPU_RE.search(log)
    if m:
        out["gpu"] = {
            "scale": int(m.group(1)), "requested": int(m.group(2)), "default": int(m.group(3)),
            "cap": (m.group(4) or "").strip(), "policy_max": int(m.group(5)),
            "policy": (m.group(6) or "").strip(), "device": m.group(7).strip(),
        }
    m = GPU_FALLBACK_RE.search(log)
    if m:
        out["gpu_fallback"] = m.group(1).strip()
    out["title"] = bool(TITLE_RE.search(log))
    out["newgame_ruin"] = bool(NEWGAME_RE.search(log))
    m = FRAMES_RE.search(log)
    if m:
        out["frames_reached"] = int(m.group(1))
    m = TOUCH_RE.search(log)
    if m:
        out["touch"] = {
            "enabled": int(m.group(1)), "layout": m.group(2), "scale": int(m.group(3)),
            "opacity": int(m.group(4)), "deadzone": int(m.group(5)), "lefty": int(m.group(6)),
            "camera_drag": int(m.group(7)), "haptic": int(m.group(8)), "window": [int(m.group(9)), int(m.group(10))],
            "safe": [float(m.group(i)) for i in range(11, 15)],
        }
        mr = TOUCH_ROTARY_RE.search(log)
        if mr:
            out["touch"]["rotary"] = {
                "camera": mr.group(1), "gain": int(mr.group(2)), "threshold": int(mr.group(3)),
                "hysteresis": int(mr.group(4)), "deadzone": int(mr.group(5)), "activation": int(mr.group(6)),
                "invert": int(mr.group(7)), "pulse_period": int(mr.group(8)), "pulse_duty": int(mr.group(9)),
            }
    for m in TOUCH_INJECT_RE.finditer(log):
        out["touch_injects"].append({"frame": int(m.group(1)), "phase": m.group(2), "id": int(m.group(3)),
                                     "x": float(m.group(4)), "y": float(m.group(5)), "mask": int(m.group(6), 16)})
    mm = MOTION_RE.search(log)
    if mm:
        out["motion"] = {
            "enabled": int(mm.group(1)), "mode": mm.group(2), "camera_source": mm.group(3),
            "tilt_sensitivity": int(mm.group(4)), "tilt_full_scale": int(mm.group(5)),
            "tilt_deadzone": int(mm.group(6)), "tilt_hysteresis": int(mm.group(7)),
            "invert_x": int(mm.group(8)), "invert_y": int(mm.group(9)), "smoothing_ms": int(mm.group(10)),
            "rotation_full_scale": int(mm.group(11)), "camera_sensitivity": int(mm.group(12)),
            "camera_threshold": int(mm.group(13)), "camera_hysteresis": int(mm.group(14)),
            "camera_pulse": int(mm.group(15)), "pulse_period": int(mm.group(16)), "pulse_duty": int(mm.group(17)),
            "recenter_on_start": int(mm.group(18)), "debug": int(mm.group(19)), "debug_interval": int(mm.group(20)),
        }
        mg = MOTION_GESTURES_RE.search(log)
        if mg:
            out["motion"]["gestures"] = {
                "hold_ms": int(mg.group(1)),
                "lift": {"button": mg.group(2), "threshold": int(mg.group(3)),
                         "confirm_frames": int(mg.group(4)), "cooldown_ms": int(mg.group(5))},
                "shake": {"button": mg.group(6), "threshold": int(mg.group(7)),
                          "window_ms": int(mg.group(8)), "cooldown_ms": int(mg.group(9))},
                "twist": {"button": mg.group(10), "threshold": int(mg.group(11)), "cooldown_ms": int(mg.group(12))},
                "flick": {"button": mg.group(13), "threshold": int(mg.group(14)), "cooldown_ms": int(mg.group(15))},
            }
        ms = MOTION_SENSOR_RE.search(log)
        if ms:
            detail = (ms.group(2) or "").strip()
            out["motion"]["sensor"] = ms.group(1)
            out["motion"]["sensor_detail"] = detail
            out["motion"]["reason"] = detail[len("reason="):].strip() if detail.startswith("reason=") else ""
    out["lifecycle"] = LIFECYCLE_RE.findall(log)
    out["audio"] = "pc_game: ios audio: AVAudioSession" in log or "pc_game: audio: " in log
    for line in log.splitlines():
        if re.search(r"pc_game: setup error:|ps1: fatal|^ps1: |Segmentation fault|EXC_BAD_ACCESS", line):
            out["errors"].append(line.strip())
    return out


def _clamp_insets(a, b, span):
    if a < 0:
        a = 0.0
    if b < 0:
        b = 0.0
    if span <= 0:
        return 0.0, 0.0
    if a + b > span * 0.9:
        k = span * 0.9 / (a + b)
        a *= k
        b *= k
    return a, b


def touch_layout(width, height, insets, scale=100, lefty=False, layout="dpad"):
    """Python mirror of pc_touch_layout_compute (src/pc/runtime/touch_pad.c) for normalized centers/radii."""
    left, top, right, bottom = insets
    left, right = _clamp_insets(left, right, width)
    top, bottom = _clamp_insets(top, bottom, height)
    x0, x1 = left, width - right
    y0, y1 = top, height - bottom
    usable_w, usable_h = x1 - x0, y1 - y0
    if usable_w <= 0 or usable_h <= 0:
        raise ValueError("empty touch safe area")
    u = min(usable_w, usable_h)
    margin = 0.02 * u
    r = 0.145 * u * (scale / 100.0)
    if r > usable_w * 0.24:
        r = usable_w * 0.24
    max_r = (usable_h - 2.0 * margin) / 4.656
    if max_r > 0 and r > max_r:
        r = max_r
    if r < 1.0:
        r = 0.1 * min(usable_w, usable_h)
    face_r = r * 0.68
    spacing = face_r * 1.6
    extent = spacing + face_r
    sh_r = r * 0.56
    sh_gap = sh_r * 0.25
    start_r = r * 0.42
    start_off = start_r * 1.4
    movement_left = not lefty
    targets = {}

    def set_region(name, cx, cy, radius):
        targets[name] = {"cx": cx / width, "cy": cy / height, "rx": radius / width, "ry": radius / height,
                         "cx_px": cx, "cy_px": cy, "radius_px": radius}

    mx = (x0 + margin + r) if movement_left else (x1 - margin - r)
    my = y1 - margin - r
    set_region("rotary" if layout == "rotary" else "analog" if layout == "analog" else "dpad", mx, my, r)
    fx = (x1 - margin - extent) if movement_left else (x0 + margin + extent)
    fy = y1 - margin - extent
    set_region("triangle", fx, fy - spacing, face_r)
    set_region("square", fx - spacing, fy, face_r)
    set_region("circle", fx + spacing, fy, face_r)
    set_region("cross", fx, fy + spacing, face_r)
    sy = y0 + margin + sh_r
    lx1 = x0 + margin + sh_r
    lx2 = lx1 + 2.0 * sh_r + sh_gap
    rx1 = x1 - margin - sh_r
    rx2 = rx1 - 2.0 * sh_r - sh_gap
    set_region("l1", lx1, sy, sh_r)
    set_region("l2", lx2, sy, sh_r)
    set_region("r1", rx1, sy, sh_r)
    set_region("r2", rx2, sy, sh_r)
    cx = (x0 + x1) * 0.5
    sy = y0 + margin + start_r
    set_region("select", cx - start_off, sy, start_r)
    set_region("start", cx + start_off, sy, start_r)
    return {"width": width, "height": height, "safe": [x0, y0, x1, y1], "r": r,
            "drag_threshold": 0.05 * u, "deadzone": 20, "targets": targets}


def layout_from_touch_log(touch):
    """Touch layout from the parsed `pc_game: ios touch: ... window=WxH safe=x0,y0,x1,y1` line."""
    w, h = touch["window"]
    x0, y0, x1, y1 = touch["safe"]
    insets = (x0, y0, w - x1, h - y1)
    return touch_layout(w, h, insets, scale=touch.get("scale", 100), lefty=bool(touch.get("lefty", 0)),
                        layout=touch.get("layout", "dpad"))


def newgame_touch_script(layout, start_frame=470, cross1=748, cross2=790):
    """MML_TOUCH_INJECT script opening New Game from the title with safe-area computed START/Cross centers."""
    s, c = layout["targets"]["start"], layout["targets"]["cross"]
    events = [
        (start_frame, "down", 1, s["cx"], s["cy"]),
        (start_frame + 12, "up", 1, None, None),
        (cross1, "down", 2, c["cx"], c["cy"]),
        (cross1 + 8, "up", 2, None, None),
        (cross2, "down", 3, c["cx"], c["cy"]),
        (cross2 + 8, "up", 3, None, None),
    ]
    parts = []
    for frame, phase, fid, x, y in events:
        if x is None:
            parts.append(f"{frame}:{phase}:{fid}")
        else:
            parts.append(f"{frame}:{phase}:{fid}:{x:.4f}:{y:.4f}")
    return ";".join(parts)


def summarize_perf(path):
    """Summarize a perf CSV with tools/pc/perf_report.py; returns a compact JSON-friendly dict."""
    try:
        return perf_report.summarize(path)
    except (OSError, ValueError, KeyError) as e:
        return {"error": str(e), "file": str(path)}


def scenario_env_args(scenario, mode, report, options):
    """(env dict, extra args, expected frame bound) for a bounded scenario."""
    env = {}
    args = ["--trace-state"]
    frames = options.get("frames") or 300
    if scenario == "title":
        env["MML_IOS_ARGS"] = " ".join(args)
    elif scenario == "simulator-regression":
        env["MML_IOS_GPU_RENDERER"] = "metal"
        env["MML_IOS_ARGS"] = " ".join(args)
    elif scenario == "newgame-ruin":
        frames = options.get("newgame_frames") or options.get("frames") or 1000
        layout = None
        touch = None
        if report:
            touch = report.get("touch") or (report.get("startup") or {}).get("touch")
        if touch:
            layout = layout_from_touch_log(touch)
        if layout is None:
            raise ValueError("newgame-ruin needs a prior title run's logged touch layout")
        env["MML_TOUCH_INJECT"] = newgame_touch_script(layout)
        env["MML_IOS_ARGS"] = " ".join(args)
    elif scenario == "metal-r1":
        env["MML_IOS_GPU_RENDERER"] = "metal"
        env["MML_IOS_UPSCALER"] = "fsr1"
        env["MML_IOS_ARGS"] = " ".join(args + ["--fix-flicker", "on"])
    elif scenario == "import-sim":
        frames = options.get("frames") or 60
        env["MML_IOS_ARGS"] = " ".join(args)
    elif scenario == "lifecycle-sim":
        frames = options.get("frames") or 300
        env["MML_IOS_ARGS"] = " ".join(args)
    elif scenario == "perf":
        frames = options.get("perf_frames") or options.get("frames") or 300
        extra = list(args)
        if options.get("perf_log", True):
            extra += ["--perf-log", "build/perf.csv"]
        if options.get("audio_wav"):
            extra += ["--audio-wav", "build/audio.wav"]
        for n in options.get("frame_dumps") or []:
            extra += ["--dump-frame", str(n), f"build/frames/vblank{n}.png"]
        env["MML_IOS_ARGS"] = " ".join(extra)
    else:
        raise ValueError(f"unknown scenario {scenario}")
    env["MML_IOS_FRAMES"] = str(frames)
    return env, args, frames


def evaluate_log(scenario, log, mode="device", perf_summary=None, audio_expected=False):
    """[(check name, ok, detail)] for one scenario's captured log (pure; used by runner and analyze-log)."""
    r = parse_startup_report(log)
    checks = []

    def add(name, ok, detail=""):
        checks.append({"name": name, "ok": bool(ok), "detail": detail})

    add("no fatal/setup errors", not r["errors"], "; ".join(r["errors"][:2]))
    if scenario in ("title", "simulator-regression"):
        v = r["video"]
        add("video=uikit presenter=metal", v is not None and v["video"] == "uikit" and v["presenter"] == "metal",
            str(v))
        add("scale policy logged", v is not None and v["max_gpu_scale"] >= 1 and v["default_gpu_scale"] >= 1
            and bool(v["scale_reason"]), "" if v is None else f"max={v['max_gpu_scale']} default={v['default_gpu_scale']} "
            f"reason={v['scale_reason']}")
        add("title state reached", r["title"], "stage=1 window=0x00000014")
        add("frame bound reached", r["frames_reached"] is not None, f"frames={r['frames_reached']}")
        if mode == "simulator":
            add("R1 Simulator fallback reason", bool(r["gpu_fallback"]), r["gpu_fallback"] or "missing")
            add("MetalFX greyed on Simulator", v is not None and v["metal_fx_spatial"] == 0
                and v["metal_fx_temporal"] == 0, "" if v is None else
                f"spatial={v['metal_fx_spatial']} temporal={v['metal_fx_temporal']}")
            if scenario == "simulator-regression":
                add("Simulator scale reason", v is not None and "Simulator" in v["scale_reason"],
                    "" if v is None else v["scale_reason"])
        else:
            add("Metal R1 active (no fallback)", r["gpu"] is not None and not r["gpu_fallback"],
                r["gpu_fallback"] or (str(r["gpu"]) if r["gpu"] else "no gpu_renderer line"))
    elif scenario == "newgame-ruin":
        masks = {e["mask"] for e in r["touch_injects"]}
        add("touch inject START/CROSS masks", 0x0008 in masks and 0x4000 in masks,
            ",".join(f"0x{m:04x}" for m in sorted(masks)))
        playable = bool(NEWGAME_PLAY_RE.search(log))
        add("New Game/first ruin reached", r["newgame_ruin"],
            ("stage=0 win=19 play=1" if playable else "stage=0 win=19; playable movement is manual") if r["newgame_ruin"]
            else "not reached in bound")
        add("frame bound reached", r["frames_reached"] is not None, f"frames={r['frames_reached']}")
    elif scenario == "metal-r1":
        v, g = r["video"], r["gpu"]
        add("video=uikit presenter=metal", v is not None and v["presenter"] == "metal", str(v))
        add("FSR1 selected", "upscaler=fsr1" in log, "pc_game: upscaler=fsr1")
        add("fix-flicker logged", "fix_flicker=" in log, next((ln for ln in log.splitlines() if "fix_flicker=" in ln), ""))
        if mode == "simulator":
            add("R1 Simulator fallback reason", bool(r["gpu_fallback"]), r["gpu_fallback"] or "missing")
        else:
            add("Metal R1 active (no fallback)", g is not None and not r["gpu_fallback"],
                r["gpu_fallback"] or (str(g) if g else "no gpu_renderer line"))
            add("R1 policy/scale logged", g is not None and g["policy_max"] >= 1, str(g))
        add("title state reached", r["title"], "stage=1 window=0x00000014")
        add("frame bound reached", r["frames_reached"] is not None, f"frames={r['frames_reached']}")
    elif scenario == "perf":
        add("title state reached", r["title"], "stage=1 window=0x00000014")
        add("frame bound reached", r["frames_reached"] is not None, f"frames={r['frames_reached']}")
        if perf_summary is not None:
            ok = "error" not in perf_summary and perf_summary.get("frames", 0) > 0
            add("perf CSV parsed", ok, str(perf_summary.get("error", "")) if not ok else
                f"frames={perf_summary.get('frames')} hz={perf_summary.get('cadence', {}).get('mean_hz', 0):.1f}")
        if audio_expected:
            add("audio capture logged", r["audio"], "ios audio/AVAudioSession or --audio-wav line")
    elif scenario == "import-sim":
        add("import or configured disc logged", ("ios import: imported" in log or "configured image valid" in log),
            "ios import/configured disc line")
        add("frame bound reached", r["frames_reached"] is not None, f"frames={r['frames_reached']}")
    elif scenario == "lifecycle-sim":
        names = r["lifecycle"]
        add("resign/background logged", "will_resign_active" in names and "did_enter_background" in names,
            ",".join(names))
        add("foreground/resume logged", "will_enter_foreground" in names or "did_become_active" in names,
            ",".join(names))
        add("frame bound reached", r["frames_reached"] is not None, f"frames={r['frames_reached']}")
    else:
        add("known scenario", False, scenario)
    return checks


# ---- report / checklist helpers ------------------------------------------------------------------------------------

def blank_report(mode, device, app=""):
    items = []
    for src in CHECKLIST:
        item = dict(src)
        item["status"] = "MANUAL" if src["kind"] == "manual" else "NOT RUN"
        item["notes"] = ""
        item["logs"] = []
        items.append(item)
    return {"mode": mode, "device": device, "app": str(app), "generated": dt.datetime.now(dt.timezone.utc).isoformat(),
            "items": items, "scenarios": {}, "metrics": {}}


def update_item(report, item_id, status, notes="", logs=None):
    for item in report["items"]:
        if item["id"] == item_id:
            item["status"] = status
            if notes:
                item["notes"] = notes
            if logs:
                item["logs"] = sorted(set(item["logs"]) | set(logs))
            return
    raise KeyError(item_id)


def render_markdown(report):
    lines = [f"# iOS validation report ({report['mode']}, {report.get('device', '')})", "",
             f"Generated: {report['generated']}  App: `{report.get('app', '')}`", "",
             "| Check | Status | Details / evidence |", "|---|---|---|"]
    for item in report["items"]:
        note = (item.get("notes") or "").replace("|", "/").replace("\n", " ")
        details = note or item["details"]
        lines.append(f"| {item['title']} (`{item['id']}`) | {item['status']} | {details} |")
    if report.get("metrics"):
        lines += ["", "## Metrics", "", "```json", json.dumps(report["metrics"], indent=2, sort_keys=True), "```"]
    lines += ["", "## Scenario logs", ""]
    for name, sc in report.get("scenarios", {}).items():
        lines.append(f"- `{name}`: status={sc.get('status')} log={sc.get('log', '')} checks={len(sc.get('checks', []))}")
        for c in sc.get("checks", []):
            lines.append(f"  - {'PASS' if c['ok'] else 'FAIL'}: {c['name']}"
                         + (f" ({c['detail']})" if c.get("detail") else ""))
    lines += ["", "Manual hardware-only steps and tuning: docs/building-ios.md ('Device signing ...') and "
              "docs/playing-iphone.md. No game data or signing secrets are stored here.", ""]
    return "\n".join(lines)


def write_report(report, out_dir):
    out = Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    (out / "report.json").write_text(json.dumps(report, indent=2, sort_keys=True) + "\n")
    (out / "report.md").write_text(render_markdown(report))
    return out / "report.json", out / "report.md"


# ---- bounded execution ---------------------------------------------------------------------------------------------

def _sample_rss(pattern):
    try:
        r = subprocess.run(["ps", "-axo", "pid=,rss=,command="], capture_output=True, text=True, timeout=10)
    except Exception:
        return None
    best = None
    for line in r.stdout.splitlines():
        if pattern in line:
            parts = line.split(None, 2)
            if len(parts) >= 2 and parts[1].isdigit():
                rss = int(parts[1])
                best = rss if best is None else max(best, rss)
    return best


def run_bounded(cmd, env, log_path, timeout, rss_pattern=None, cleanup=None):
    """Run cmd with stdout+stderr into log_path, bounded by timeout; returns (rc, wall_s, max_rss_kib, timed_out)."""
    log_path = Path(log_path)
    log_path.parent.mkdir(parents=True, exist_ok=True)
    start = time.monotonic()
    max_rss = None
    timed_out = False
    with log_path.open("wb") as stream:
        proc = subprocess.Popen(cmd, env=env, stdout=stream, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        while proc.poll() is None:
            if rss_pattern:
                sample = _sample_rss(rss_pattern)
                if sample is not None:
                    max_rss = sample if max_rss is None else max(max_rss, sample)
            if time.monotonic() - start > timeout:
                timed_out = True
                if cleanup:
                    try:
                        cleanup()
                    except Exception:
                        pass
                proc.terminate()
                try:
                    proc.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait(timeout=5)
                break
            time.sleep(0.25)
        rc = proc.returncode if proc.returncode is not None else -1
    return rc, time.monotonic() - start, max_rss, timed_out


def simctl(*args, check=True, timeout=60):
    cmd = ["xcrun", "simctl", *args]
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    if check and r.returncode != 0:
        raise RuntimeError(f"{' '.join(cmd)} failed: {r.stderr.strip() or r.stdout.strip()}")
    return r.stdout.strip()


def device_is_booted_sim(udid):
    r = subprocess.run(["xcrun", "simctl", "list", "devices", "-j"], capture_output=True, text=True, timeout=30)
    if r.returncode == 0:
        try:
            data = json.loads(r.stdout)
            for devices in data.get("devices", {}).values():
                for d in devices:
                    if d.get("udid") == udid:
                        return d.get("state") == "Booted"
        except Exception:
            pass
    return False


def copy_disc_for_sim(disc, container_documents):
    """Copy the disc (and bins named by a .cue) into the container; returns (main path, [copied paths])."""
    disc = Path(disc)
    if not disc.is_file():
        raise RuntimeError(f"disc image not found: {disc}")
    container_documents = Path(container_documents)
    container_documents.mkdir(parents=True, exist_ok=True)
    copied = []

    def copy_one(src):
        dst = container_documents / src.name
        shutil.copyfile(src, dst)
        copied.append(dst)
        return dst

    if disc.suffix.lower() == ".cue":
        text = disc.read_text(errors="replace")
        bins = []
        for line in text.splitlines():
            m = re.match(r'\s*FILE\s+"([^"]+)"', line, re.I)
            if m:
                candidate = disc.parent / m.group(1)
                if candidate.is_file() and candidate not in bins:
                    bins.append(candidate)
        if not bins:
            for p in disc.parent.glob("*.bin"):
                bins.append(p)
                break
        dest = copy_one(disc)
        for src in bins:
            copy_one(src)
        return dest, copied
    dest = copy_one(disc)
    return dest, copied


def read_bundle_id(app):
    info = plistlib.loads((Path(app) / "Info.plist").read_bytes())
    return info["CFBundleIdentifier"]


def _remove_paths(paths):
    for p in paths:
        try:
            Path(p).unlink()
        except OSError:
            pass


def run_simulator(args, report, out_dir):
    udid = args.simulator
    app = Path(args.app) if args.app else DEFAULT_SIM_APP
    if not app.is_dir():
        raise RuntimeError(f"simulator app not found: {app} (run make ios-app first)")
    ios_app.verify_bundle(app)
    bundle_id = read_bundle_id(app)
    report["app"] = str(app)
    scenarios = resolve_scenarios(args.scenarios, "simulator")
    xcrun = shutil.which("xcrun")
    if not xcrun:
        raise RuntimeError("xcrun not found")
    if not device_is_booted_sim(udid):
        simctl("boot", udid)
    simctl("bootstatus", udid, "-b", timeout=180)
    simctl("install", udid, str(app))
    container = simctl("get_app_container", udid, bundle_id, "data")
    data_dir = Path(container) / "Documents/Mega Man Legends PC"
    build_dir = data_dir / "build"
    build_dir.mkdir(parents=True, exist_ok=True)
    cleanup = []
    disc = None
    disc_paths = []
    try:
        if args.disc:
            disc, disc_paths = copy_disc_for_sim(args.disc, Path(container) / "Documents")
            cleanup.extend(disc_paths)
        for scenario in scenarios:
            if scenario == "import-sim":
                if not args.disc:
                    update_item(report, "disc-import", "NOT RUN", "pass --disc to run scripted Simulator import")
                    continue
                source = ":".join(str(p) for p in disc_paths)
                sim_env = {"MML_IOS_IMPORT_SOURCE": source, "MML_IOS_HEADLESS": "1",
                           "MML_IOS_FRAMES": str(args.frames or 60), "MML_IOS_ARGS": "--trace-state"}
                log = Path(out_dir) / "import-sim.log"
                env = os.environ.copy()
                for k, v in sim_env.items():
                    env["SIMCTL_CHILD_" + k] = v
                rc, wall, rss, timed_out = run_bounded(
                    ["xcrun", "simctl", "launch", "--console", udid, bundle_id], env, log, args.timeout)
                report["scenarios"][scenario] = {"log": str(log), "rc": rc, "wall_s": round(wall, 3),
                                                 "timed_out": timed_out}
                log_text = log.read_text(errors="replace")
                checks = evaluate_log("import-sim", log_text, "simulator")
                ok = all(c["ok"] for c in checks) and not timed_out
                checks.append({"name": "config saved relative disc", "ok":
                               (data_dir / "config.ini").is_file() and "disc=import/current/" in
                               (data_dir / "config.ini").read_text(errors="replace"), "detail": "config.ini"})
                report["scenarios"][scenario]["checks"] = checks
                status = "PASS" if all(c["ok"] for c in checks) and not timed_out else "FAIL"
                report["scenarios"][scenario]["status"] = status
                update_item(report, "disc-import", status, f"scripted Simulator import ({args.disc})", [str(log)])
                continue
            extra_env, extra_args, frames = scenario_env_args(scenario, "simulator", report, {
                "frames": args.frames, "perf_frames": args.perf_frames, "perf_log": args.perf_log,
                "audio_wav": args.audio_wav, "frame_dumps": args.frame_dumps})
            if scenario == "perf":
                (build_dir / "frames").mkdir(parents=True, exist_ok=True)
            sim_env = dict(extra_env)
            if disc is not None:
                sim_env["MML_IOS_DISC"] = str(disc)
            env = os.environ.copy()
            for k, v in sim_env.items():
                env["SIMCTL_CHILD_" + k] = v
            log = Path(out_dir) / f"{scenario}.log"
            rc, wall, rss, timed_out = run_bounded(
                ["xcrun", "simctl", "launch", "--console", udid, bundle_id], env, log, args.timeout,
                rss_pattern="Mega Man Legends.app/pc_game",
                cleanup=lambda: simctl("terminate", udid, bundle_id, check=False, timeout=20))
            log_text = log.read_text(errors="replace")
            startup = parse_startup_report(log_text)
            report["startup"] = startup
            if startup.get("touch"):
                report["touch"] = startup["touch"]
            if rss is not None:
                report["metrics"].setdefault("max_rss_kib", {})[scenario] = rss
            perf_summary = None
            artifact_checks = []
            if scenario == "perf":
                csv_src = build_dir / "perf.csv"
                if csv_src.is_file():
                    csv_dst = Path(out_dir) / "perf.csv"
                    shutil.copyfile(csv_src, csv_dst)
                    perf_summary = summarize_perf(csv_dst)
                    report["metrics"]["perf"] = perf_summary
                if args.audio_wav:
                    wav_src = build_dir / "audio.wav"
                    wav_dst = Path(out_dir) / "audio.wav"
                    if wav_src.is_file():
                        shutil.copyfile(wav_src, wav_dst)
                        report["metrics"]["audio_wav_bytes"] = wav_dst.stat().st_size
                    ok = wav_dst.is_file() and wav_dst.stat().st_size > 44
                    artifact_checks.append({"name": "audio WAV captured", "ok": ok,
                                            "detail": f"{wav_dst} ({wav_dst.stat().st_size if wav_dst.is_file() else 0} bytes)"})
                for n in args.frame_dumps or []:
                    png = build_dir / "frames" / f"vblank{n}.png"
                    dst = Path(out_dir) / png.name
                    if png.is_file():
                        shutil.copyfile(png, dst)
                        report["metrics"].setdefault("frame_dumps", []).append(str(dst))
                    artifact_checks.append({"name": f"frame dump vblank{n}",
                                            "ok": dst.is_file() and dst.stat().st_size > 0,
                                            "detail": str(dst)})
            checks = evaluate_log(scenario, log_text, "simulator", perf_summary, args.audio_wav)
            checks += artifact_checks
            if timed_out:
                checks.append({"name": "bounded timeout", "ok": False, "detail": f"exceeded {args.timeout}s"})
            status = "PASS" if all(c["ok"] for c in checks) and not timed_out else "FAIL"
            report["scenarios"][scenario] = {"log": str(log), "rc": rc, "wall_s": round(wall, 3),
                                             "timed_out": timed_out, "checks": checks, "status": status,
                                             "startup": startup}
            item_id = {"title": "title", "simulator-regression": "simulator-regression",
                       "newgame-ruin": "newgame-ruin", "metal-r1": "metal-r1",
                       "perf": "perf", "lifecycle-sim": "lifecycle"}.get(scenario, scenario)
            note = f"{status}: " + "; ".join(f"{'ok' if c['ok'] else 'FAIL'} {c['name']}"
                                             for c in checks)
            if scenario == "perf" and perf_summary and "error" not in perf_summary:
                cad = perf_summary.get("cadence", {})
                note += f"; mean_hz={cad.get('mean_hz', 0):.1f} mean_ms={cad.get('mean_ms', 0):.1f}"
                if rss is not None:
                    note += f" max_rss_kib={rss}"
            update_item(report, item_id, status, note, [str(log)])
    finally:
        if not args.keep_disc:
            _remove_paths(cleanup)
        if not args.keep_installed:
            simctl("terminate", udid, bundle_id, check=False, timeout=20)


def run_device(args, report, out_dir):
    udid = args.device
    app = Path(args.app) if args.app else DEFAULT_DEVICE_APP
    if not app.is_dir():
        raise RuntimeError(f"signed device app not found: {app} (sign it with tools/pc/ios_device.py)")
    bundle_id = read_bundle_id(app)
    report["app"] = str(app)
    if shutil.which("xcrun") is None:
        raise RuntimeError("xcrun not found: install Xcode")
    scenarios = resolve_scenarios(args.scenarios, "device")
    if "package" in scenarios:
        ios_device.check_device_bundle(app)
        update_item(report, "package", "PASS", "device bundle profile/entitlements/signature verified")
    for scenario in scenarios:
        if scenario in ("import-sim", "lifecycle-sim", "simulator-regression"):
            continue
        extra_env, extra_args, frames = scenario_env_args(scenario, "device", report, {
            "frames": args.frames, "perf_frames": args.perf_frames, "perf_log": args.perf_log,
            "audio_wav": args.audio_wav, "frame_dumps": args.frame_dumps})
        if scenario == "newgame-ruin" and not (report.get("touch") or
                                                (report.get("startup") or {}).get("touch")):
            update_item(report, "newgame-ruin", "INCONCLUSIVE",
                        "run title first so the touch layout line is logged (or use touch controls manually)")
            continue
        env_json = dict(extra_env)
        cmd = ["xcrun", "devicectl", "device", "process", "launch", "--device", udid,
               "--terminate-existing", "--console", "--environment", json.dumps(env_json, sort_keys=True), bundle_id]
        log = Path(out_dir) / f"{scenario}.log"
        rc, wall, _rss, timed_out = run_bounded(cmd, os.environ.copy(), log, args.timeout)
        if timed_out:
            subprocess.run(["xcrun", "devicectl", "device", "process", "terminate", "--device", udid, bundle_id],
                           capture_output=True, timeout=30)
        log_text = log.read_text(errors="replace")
        startup = parse_startup_report(log_text)
        report["startup"] = startup
        if startup.get("touch"):
            report["touch"] = startup["touch"]
        checks = evaluate_log(scenario, log_text, "device", None, args.audio_wav)
        if timed_out:
            checks.append({"name": "bounded timeout", "ok": False, "detail":
                           f"exceeded {args.timeout}s (for a fresh install, import a disc in the app first)"})
        status = "PASS" if all(c["ok"] for c in checks) and not timed_out else "FAIL"
        report["scenarios"][scenario] = {"log": str(log), "rc": rc, "wall_s": round(wall, 3),
                                         "timed_out": timed_out, "checks": checks, "status": status,
                                         "startup": startup}
        item_id = {"title": "title", "metal-r1": "metal-r1", "fsr1-flicker": "fsr1-flicker",
                   "newgame-ruin": "newgame-ruin", "perf": "perf"}.get(scenario, scenario)
        update_item(report, item_id, status, "; ".join(f"{'ok' if c['ok'] else 'FAIL'} {c['name']}"
                                                       for c in checks), [str(log)])
    # mark hardware-only steps clearly
    for item_id, note in {
        "disc-import": "device Files picker/import and three-finger replace are manual; no container path access",
        "touch": "device multi-touch/haptics/orientation checks are manual",
        "gamepad": "pair MFi/Xbox/DualSense in Settings -> Bluetooth and check logs",
        "motion": "tilt/gesture physical tuning on device; Simulator must log unavailable without a crash",
        "save-continue": "save in-game, force quit and relaunch to Continue; check card1.mcd persists",
        "lifecycle": "background/foreground, lock/unlock, call/Siri interruption are manual on device",
        "audio": "speaker/headphones/route change/interruption are manual on device",
        "memory-thermal": "record battery %, thermal state and sustained performance after 15+ min play",
        "upscalers": "test metalfx-spatial/temporal availability and grey reasons on the device",
    }.items():
        if item_id in {item["id"] for item in report["items"]}:
            update_item(report, item_id, "MANUAL", note)


def resolve_scenarios(value, mode):
    defaults = {
        "simulator": ["title", "simulator-regression", "newgame-ruin", "perf", "import-sim"],
        "device": ["package", "title", "metal-r1", "newgame-ruin", "perf"],
    }[mode]
    if not value or value == "all":
        return defaults
    return [s.strip() for s in value.split(",") if s.strip()]


def analyze_log_file(args):
    log = Path(args.log)
    if not log.is_file():
        raise RuntimeError(f"log not found: {log}")
    text = log.read_text(errors="replace")
    mode = args.mode or "device"
    scenarios = [args.scenario] if args.scenario else ["title", "metal-r1", "newgame-ruin", "perf"]
    report = blank_report(mode, args.device or "log", "")
    report["generated"] = dt.datetime.now(dt.timezone.utc).isoformat()
    startup = parse_startup_report(text)
    report["startup"] = startup
    if startup.get("touch"):
        report["touch"] = startup["touch"]
    for scenario in scenarios:
        checks = evaluate_log(scenario, text, mode, None, False)
        status = "PASS" if all(c["ok"] for c in checks) else "FAIL"
        report["scenarios"][scenario] = {"log": str(log), "status": status, "checks": checks, "startup": startup}
        item_id = {"title": "title", "metal-r1": "metal-r1", "newgame-ruin": "newgame-ruin",
                   "perf": "perf"}.get(scenario, scenario)
        update_item(report, item_id, status, "; ".join(f"{'ok' if c['ok'] else 'FAIL'} {c['name']}" for c in checks),
                    [str(log)])
    out = Path(args.out) if args.out else DEFAULT_OUT_ROOT / f"analyze-{dt.datetime.now().strftime('%Y%m%d-%H%M%S')}"
    j, m = write_report(report, out)
    print(f"ios_device_check: wrote {j} and {m}")
    return 0 if all(sc["status"] == "PASS" for sc in report["scenarios"].values()) else 1


def print_list():
    for item in CHECKLIST:
        auto = item["scenario"] or "-"
        print(f"{item['id']}\t{item['kind']}\tscenario={auto}\t{item['title']}")
        print(f"  {item['details']}")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="command", required=True)
    sub.add_parser("list", help="print the repeatable device checklist and scenario ids")
    run = sub.add_parser("run", help="run bounded simulator/device scenarios and write a report under build/")
    target = run.add_mutually_exclusive_group(required=True)
    target.add_argument("--simulator", metavar="UDID", help="iOS Simulator device UDID")
    target.add_argument("--device", metavar="UDID|NAME", help="physical iPhone/iPad UDID or name (devicectl)")
    run.add_argument("--app", type=Path, help="app bundle (default build/ios-sim or build/ios-device/signed)")
    run.add_argument("--disc", type=Path, help="local disc image for Simulator smoke (copied to the container, never committed)")
    run.add_argument("--out", type=Path, help="output folder (default build/ios-check/<mode>-<time>)")
    run.add_argument("--scenarios", default="all", help="comma-separated scenario ids or all")
    run.add_argument("--frames", type=int, help="frame bound for title/import/lifecycle scenarios")
    run.add_argument("--perf-frames", type=int, help="frame bound for the perf scenario")
    run.add_argument("--timeout", type=int, default=120, help="wall-clock bound per scenario (default 120 s)")
    run.add_argument("--perf-log", action="store_true", default=True, help="enable --perf-log in perf (default)")
    run.add_argument("--no-perf-log", dest="perf_log", action="store_false")
    run.add_argument("--audio-wav", action="store_true", help="capture audio.wav in perf scenario")
    run.add_argument("--frame-dumps", default="", help="comma-separated vblank numbers to dump as PNG in perf")
    run.add_argument("--keep-disc", action="store_true", help="leave the Simulator disc copy in the container")
    run.add_argument("--keep-installed", action="store_true", help="leave the app installed/running on Simulator")
    ana = sub.add_parser("analyze-log", help="evaluate a log captured by hand from a physical device/Simulator")
    ana.add_argument("log", type=Path)
    ana.add_argument("--scenario", default=None, help="scenario id (default: evaluate title/metal-r1/newgame-ruin/perf)")
    ana.add_argument("--mode", choices=("device", "simulator"), default=None)
    ana.add_argument("--device", default="")
    ana.add_argument("--out", type=Path)
    args = ap.parse_args(argv)
    try:
        if args.command == "list":
            return print_list()
        if args.command == "analyze-log":
            return analyze_log_file(args)
        if args.timeout <= 0 or args.timeout > MAX_TIMEOUT:
            raise RuntimeError(f"--timeout must be 1..{MAX_TIMEOUT} seconds")
        args.frame_dumps = [int(x) for x in str(args.frame_dumps).split(",") if x.strip()] if args.frame_dumps else []
        if any(n < 1 or n > 100000 for n in args.frame_dumps):
            raise RuntimeError("--frame-dumps vblanks must be 1..100000")
        mode = "simulator" if args.simulator else "device"
        device = args.simulator or args.device
        out = args.out if args.out else DEFAULT_OUT_ROOT / f"{mode}-{dt.datetime.now().strftime('%Y%m%d-%H%M%S')}"
        report = blank_report(mode, device)
        if mode == "simulator":
            run_simulator(args, report, out)
        else:
            run_device(args, report, out)
        j, m = write_report(report, out)
        failed = sum(1 for i in report["items"] if i["status"] == "FAIL")
        passed = sum(1 for i in report["items"] if i["status"] == "PASS")
        manual = sum(1 for i in report["items"] if i["status"] == "MANUAL")
        print(f"ios_device_check: {passed} pass, {failed} fail, {manual} manual, "
              f"{sum(1 for i in report['items'] if i['status'] == 'NOT RUN')} not run; wrote {j} and {m}")
        return 1 if failed else 0
    except (RuntimeError, ValueError, OSError, subprocess.TimeoutExpired, ios_app.BuildError,
            ios_device.DeviceError) as e:
        print(f"ios_device_check: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
