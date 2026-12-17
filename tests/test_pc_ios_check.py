"""iOS validation checklist / device-log / perf harness (issue #30): tools/pc/ios_device_check.py's pure log parsing,
touch-layout mirror, New Game injection script, perf summary, checklist/report generation and analyze-log CLI."""
import csv
import json
import plistlib
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools" / "pc"))
import ios_device_check as check  # noqa: E402

SIM_LOG = """\
pc_game: ios sandbox: config=/x/Documents/Mega Man Legends PC/config.ini data=/x/Documents/Mega Man Legends PC card1=/x/Documents/Mega Man Legends PC/card1.mcd documents=/x/Documents app_support=/x/Library/Application Support/Mega Man Legends PC
pc_game: ios disc: configured image valid: /x/Documents/Mega Man Legends PC/import/current/MML.cue
pc_game: ios args: pc_game --play --presenter metal --gpu-renderer metal --frames 300 --trace-state
pc_game: ios audio: AVAudioSession category=AVAudioSessionCategoryPlayback mode=AVAudioSessionModeDefault (playback; interruption/route observers installed)
pc_game: ios touch: enabled=1 layout=dpad scale=100 opacity=55 deadzone=20 lefty=0 camera_drag=0 haptic=1 window=874x402 safe=62,0,812,382
pc_game: ios touch: rotary camera=hold gain=100 threshold=30 hysteresis=8 deadzone=1 activation=35 invert=0 pulse_period=8 pulse_duty=50
pc_game: ios touch: overlay installed
pc_game: ios input: 1 gamepad(s) at startup
pc_game: video=uikit presenter=metal device=Apple iOS simulator GPU family=common arch=arm64 gpu=apple metal_fx_spatial=0 metal_fx_temporal=0 metal_fx_temporal_reactive=0 max_gpu_scale=3 default_gpu_scale=2 scale_reason=iOS Simulator conservative cap
pc_game: gpu_renderer=metal unavailable: the iOS Simulator does not support Metal framebuffer fetch ([[color(0)]]); R1 needs a physical iPhone/iPad; using the software GPU
pc_game: stage visit pass=142 stage=1 win=20 area=0 play=0 input=0
pc_game: state pass=142 cd=0 stage=1 window=0x00000014
pc_game: frames 300 reached
"""

DEVICE_LOG = """\
pc_game: ios touch: enabled=1 layout=dpad scale=100 opacity=55 deadzone=20 lefty=0 camera_drag=0 haptic=1 window=2556x1179 safe=177,0,2379,1113
pc_game: video=uikit presenter=metal device=Apple A17 Pro family=apple7 arch=arm64 gpu=apple metal_fx_spatial=1 metal_fx_temporal=1 metal_fx_temporal_reactive=1 max_gpu_scale=4 default_gpu_scale=2 scale_reason=iOS iPhone conservative cap
pc_game: gpu_renderer=metal scale=2 requested=0 default=2 cap= policy_max=4 policy=iOS iPhone conservative cap device=Apple A17 Pro
pc_game: stage visit pass=150 stage=1 win=20 area=0 play=0 input=0
pc_game: state pass=150 cd=0 stage=1 window=0x00000014
pc_game: frames 600 reached
"""

NEWGAME_LOG = SIM_LOG.replace("pc_game: frames 300 reached\n", "") + """\
pc_game: touch inject: frame=470 down id=1 x=0.5373 y=0.0769 mask=0x0008
pc_game: touch inject: frame=482 up id=1 x=0.0000 y=0.0000 mask=0x0000
pc_game: touch inject: frame=748 down id=2 x=0.8083 y=0.8375 mask=0x4000
pc_game: touch inject: frame=756 up id=2 x=0.0000 y=0.0000 mask=0x0000
pc_game: touch inject: frame=790 down id=3 x=0.8083 y=0.8375 mask=0x4000
pc_game: touch inject: frame=798 up id=3 x=0.0000 y=0.0000 mask=0x0000
pc_game: stage visit pass=638 stage=0 win=19 area=0 play=1 input=0
pc_game: frames 1000 reached
"""

METAL_LOG = DEVICE_LOG.replace("pc_game: state pass=150", "pc_game: fix_flicker=on f1=1 f2=1 (depth-tested opaque 3D, near-plane clipping)\npc_game: upscaler=fsr1 quality=quality scale=1.00\npc_game: state pass=150")


def test_checklist_covers_all_issue_30_validation_items():
    ids = {item["id"] for item in check.CHECKLIST}
    required = {"package", "title", "newgame-ruin", "metal-r1", "fsr1-flicker", "upscalers", "disc-import",
                "touch", "gamepad", "save-continue", "lifecycle", "audio", "perf", "memory-thermal",
                "simulator-regression"}
    assert required <= ids
    by_id = check.checklist_by_id()
    merged = " ".join((source["title"] + " " + source["details"]).lower() for source in check.CHECKLIST)
    for phrase in ("new game", "ruin", "metal r1", "fsr1", "fix-flicker", "disc", "controller", "save",
                   "suspend", "audio", "perf-log", "audio-wav", "battery", "thermal", "files"):
        assert phrase in merged, phrase


def test_parse_startup_and_scenario_evaluation_for_simulator_and_device():
    sim = check.parse_startup_report(SIM_LOG)
    assert sim["video"]["video"] == "uikit" and sim["video"]["presenter"] == "metal"
    assert sim["video"]["metal_fx_spatial"] == 0 and sim["video"]["max_gpu_scale"] == 3
    assert sim["video"]["default_gpu_scale"] == 2
    assert sim["video"]["scale_reason"] == "iOS Simulator conservative cap"
    assert "framebuffer fetch" in sim["gpu_fallback"]
    assert sim["title"] and sim["frames_reached"] == 300 and sim["audio"]
    assert sim["touch"]["window"] == [874, 402] and sim["touch"]["safe"] == [62.0, 0.0, 812.0, 382.0]
    assert sim["touch"]["rotary"]["camera"] == "hold" and sim["touch"]["rotary"]["threshold"] == 30
    checks = check.evaluate_log("title", SIM_LOG, "simulator")
    assert all(c["ok"] for c in checks), checks
    assert any(c["name"] == "R1 Simulator fallback reason" for c in checks)
    checks = check.evaluate_log("simulator-regression", SIM_LOG, "simulator")
    assert all(c["ok"] for c in checks), checks
    dev = check.parse_startup_report(DEVICE_LOG)
    assert dev["gpu"]["scale"] == 2 and dev["gpu"]["policy_max"] == 4
    assert dev["gpu"]["policy"] == "iOS iPhone conservative cap"
    assert dev["video"]["metal_fx_temporal_reactive"] == 1
    assert all(c["ok"] for c in check.evaluate_log("title", DEVICE_LOG, "device"))
    assert all(c["ok"] for c in check.evaluate_log("metal-r1", METAL_LOG, "device"))
    # Simulator R1 fallback fails a device expectation.
    assert not all(c["ok"] for c in check.evaluate_log("title", SIM_LOG, "device"))
    ng = check.parse_startup_report(NEWGAME_LOG)
    assert ng["newgame_ruin"] and ng["frames_reached"] == 1000
    checks = check.evaluate_log("newgame-ruin", NEWGAME_LOG, "simulator")
    assert all(c["ok"] for c in checks), checks
    # Injected START/Cross alone do not pass: the New Game/first-ruin stage state must be reached.
    injected_only = NEWGAME_LOG.replace("pc_game: stage visit pass=638 stage=0 win=19 area=0 play=1 input=0\n", "")
    assert not all(c["ok"] for c in check.evaluate_log("newgame-ruin", injected_only, "simulator"))
    # Reaching the first-ruin window (stage=0 win=19) passes even before play=1 (playable movement is manual).
    pending = NEWGAME_LOG.replace("stage=0 win=19 area=0 play=1", "stage=0 win=19 area=0 play=0")
    assert all(c["ok"] for c in check.evaluate_log("newgame-ruin", pending, "simulator"))


def test_touch_layout_mirror_matches_documented_simulator_coordinates():
    touch = check.parse_startup_report(SIM_LOG)["touch"]
    layout = check.layout_from_touch_log(touch)
    start, cross, dpad = layout["targets"]["start"], layout["targets"]["cross"], layout["targets"]["dpad"]
    assert round(start["cx"], 4) == 0.5373 and round(start["cy"], 4) == 0.0769
    assert round(cross["cx"], 4) == 0.8083 and round(cross["cy"], 4) == 0.8375
    assert round(dpad["cx"], 4) == 0.1431 and round(dpad["cy"], 4) == 0.7935
    # the documented d-pad up injection point (centre - 0.6r) is in the up sector, outside the 20% deadzone
    assert abs((dpad["cy"] - 0.6 * dpad["ry"]) - 0.711) < 0.001
    script = check.newgame_touch_script(layout)
    events = script.split(";")
    assert events[0].startswith("470:down:1:0.5373:0.0769")
    assert "748:down:2:0.8083:0.8375" in events
    assert "790:down:3:0.8083:0.8375" in events
    # a different device geometry (logged safe area) yields valid normalized centers
    dev_layout = check.layout_from_touch_log(check.parse_startup_report(DEVICE_LOG)["touch"])
    assert 0 < dev_layout["targets"]["start"]["cx"] < 1
    assert dev_layout["targets"]["cross"]["cy"] > dev_layout["targets"]["start"]["cy"]
    rotary_touch = dict(touch, layout="rotary")
    rotary_layout = check.layout_from_touch_log(rotary_touch)
    assert "rotary" in rotary_layout["targets"] and "dpad" not in rotary_layout["targets"]


def test_copy_disc_for_sim_copies_cue_named_bins_for_import(tmp_path):
    media = tmp_path / "media"
    media.mkdir()
    (media / "track01.bin").write_bytes(b"synthetic-bin")
    cue = media / "MML.cue"
    cue.write_text('FILE "track01.bin" BINARY\n  TRACK 01 MODE2/2352\n')
    dest, copied = check.copy_disc_for_sim(cue, tmp_path / "container" / "Documents")
    assert dest == tmp_path / "container" / "Documents" / "MML.cue"
    assert [p.name for p in copied] == ["MML.cue", "track01.bin"]
    assert all(p.is_file() for p in copied)
    assert check.copy_disc_for_sim.__doc__ and "cue" in check.copy_disc_for_sim.__doc__


def test_parse_startup_reports_errors_and_missing_fields():
    log = "pc_game: setup error: the disc image: missing\nps1: fatal oops\n"
    r = check.parse_startup_report(log)
    assert len(r["errors"]) == 2 and r["video"] is None and not r["title"]
    checks = check.evaluate_log("title", log, "simulator")
    assert not all(c["ok"] for c in checks)


def test_perf_summary_and_scenario_env_paths_are_confined_to_build():
    summary = {"frames": 2, "cadence": {"mean_hz": 59.9, "mean_ms": 16.7}}
    checks = check.evaluate_log("perf", SIM_LOG, "simulator", summary, audio_expected=True)
    assert all(c["ok"] for c in checks), checks
    env, args, frames = check.scenario_env_args("perf", "simulator", {}, {
        "frames": 300, "perf_log": True, "audio_wav": True, "frame_dumps": [60, 120]})
    assert env["MML_IOS_FRAMES"] == "300"
    assert "--perf-log build/perf.csv" in env["MML_IOS_ARGS"]
    assert "--audio-wav build/audio.wav" in env["MML_IOS_ARGS"]
    assert "--dump-frame 60 build/frames/vblank60.png" in env["MML_IOS_ARGS"]
    assert env["MML_IOS_ARGS"].startswith("--trace-state")
    env, _, frames = check.scenario_env_args("newgame-ruin", "simulator",
                                             {"startup": {"touch": check.parse_startup_report(SIM_LOG)["touch"]}},
                                             {"frames": 1000})
    assert frames == 1000 and env["MML_TOUCH_INJECT"].startswith("470:down:1:0.5373:0.0769")
    env, _, frames = check.scenario_env_args("newgame-ruin", "simulator",
                                             {"touch": check.parse_startup_report(SIM_LOG)["touch"]},
                                             {"frames": 1200})
    assert frames == 1200 and env["MML_TOUCH_INJECT"].startswith("470:down:1:0.5373:0.0769")
    env, _, _ = check.scenario_env_args("metal-r1", "device", {}, {"frames": 300})
    assert env["MML_IOS_GPU_RENDERER"] == "metal" and env["MML_IOS_UPSCALER"] == "fsr1"
    assert "--fix-flicker on" in env["MML_IOS_ARGS"]


def test_summarize_perf_csv_with_perf_report(tmp_path):
    path = tmp_path / "perf.csv"
    header = ["vblank", "pass", "stage", "window", "interval_ns", "game_cpu_ns", "thread_cpu_ns",
              "render_present_ns", "wait_ns", "queued_frames", "device", "underruns", "stalls", "dropped",
              "reanchors"]
    rows = [
        [1, 1, 1, 20, 0, 0, 0, 0, 0, 100, 1, 0, 0, 0, 0],
        [2, 2, 1, 20, 16666667, 5000000, 6000000, 3000000, 1000000, 100, 1, 0, 0, 0, 0],
        [3, 3, 1, 20, 16666667, 5100000, 6100000, 3100000, 1000000, 100, 1, 0, 0, 1, 0],
    ]
    with path.open("w", newline="") as f:
        w = csv.writer(f)
        w.writerow(header)
        w.writerows(rows)
    summary = check.summarize_perf(path)
    assert summary["frames"] == 2 and abs(summary["cadence"]["mean_hz"] - 60.0) < 1e-4
    assert summary["events"]["dropped"] == 1
    assert summary["events"]["reanchors"] == 0
    bad = tmp_path / "bad.csv"
    bad.write_text("nope\n")
    assert "error" in check.summarize_perf(bad)


def test_report_generation_and_analyze_log_cli(tmp_path, capsys):
    report = check.blank_report("device", "UDID")
    check.update_item(report, "title", "PASS", "ok", ["build/a.log"])
    j, m = check.write_report(report, tmp_path / "out")
    data = json.loads(j.read_text())
    assert data["mode"] == "device" and len(data["items"]) == len(check.CHECKLIST)
    assert "iOS validation report" in m.read_text() and "title" in m.read_text()
    log = tmp_path / "device.log"
    log.write_text(DEVICE_LOG)
    rc = check.main(["analyze-log", str(log), "--scenario", "title", "--mode", "device",
                     "--out", str(tmp_path / "analyze")])
    assert rc == 0
    out = capsys.readouterr().out
    assert "wrote" in out and (tmp_path / "analyze" / "report.md").is_file()
    assert "title" in json.loads((tmp_path / "analyze" / "report.json").read_text())["scenarios"]
    assert check.main(["list"]) == 0
    assert "newgame-ruin" in capsys.readouterr().out


def test_parse_motion_startup_config_gestures_and_sensor_fallback():
    log = """\
pc_game: ios motion: enabled=1 mode=both camera_source=twist tilt_sens=150 tilt_full=40 tilt_deadzone=12 tilt_hysteresis=5 invert_x=1 invert_y=1 smoothing_ms=120 rotation_full=200 camera_sens=130 camera_threshold=45 camera_hysteresis=15 camera_pulse=1 pulse_period=12 pulse_duty=40 recenter_on_start=0 debug=1 debug_interval=15
pc_game: ios motion: gestures hold_ms=120 lift=triangle/50/3/500 shake=circle/80/240/600 twist=square/120/700 flick=l1/240/450
pc_game: ios motion: sensor=available interval_ms=16 queue=pc_motion
"""
    motion = check.parse_startup_report(log)["motion"]
    assert motion["enabled"] == 1 and motion["mode"] == "both" and motion["camera_source"] == "twist"
    assert motion["tilt_sensitivity"] == 150 and motion["tilt_deadzone"] == 12 and motion["smoothing_ms"] == 120
    assert motion["camera_threshold"] == 45 and motion["camera_pulse"] == 1 and motion["pulse_period"] == 12
    assert motion["sensor"] == "available" and motion["reason"] == ""
    assert motion["gestures"]["hold_ms"] == 120
    assert motion["gestures"]["lift"] == {"button": "triangle", "threshold": 50, "confirm_frames": 3, "cooldown_ms": 500}
    assert motion["gestures"]["shake"]["button"] == "circle"
    assert motion["gestures"]["twist"]["button"] == "square"
    assert motion["gestures"]["flick"]["button"] == "l1"
    sim = log.replace("sensor=available interval_ms=16 queue=pc_motion",
                      "sensor=unavailable reason=iOS Simulator has no motion sensors")
    m2 = check.parse_startup_report(sim)["motion"]
    assert m2["sensor"] == "unavailable" and "Simulator" in m2["reason"]
    assert "motion" in check.checklist_by_id()
