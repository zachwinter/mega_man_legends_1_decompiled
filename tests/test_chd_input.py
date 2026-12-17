"""CHD decoding through the production sector interface, using only generated disc bytes.

chdman is optional: never install it for these tests. The real-disc check is separately gated on the user's files.
"""
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]


def run(*args, **kwargs):
    result = subprocess.run([str(a) for a in args], capture_output=True, text=True, timeout=180, **kwargs)
    assert result.returncode == 0, result.stdout + result.stderr
    return result.stdout


@pytest.fixture(scope="module")
def checker(tmp_path_factory):
    work = tmp_path_factory.mktemp("chd-reader")
    build = work / "libchdr"
    run(sys.executable, ROOT / "tools/pc/build_libchdr.py", "--build", build, "-j", "4", cwd=ROOT)
    sys.path.insert(0, str(ROOT / "tools/pc"))
    from build_libchdr import ARCHIVES
    program = work / "pc_chdcheck"
    run("gcc", "-std=gnu17", "-O2", "-Wall", "-Wextra", "-Werror", "-DVERSION_PC", "-DNON_MATCHING",
        "-Iinclude", "-Isrc/pc/cd", "-Isrc/pc/runtime", "-Itools/libchdr/include", "tools/pc/chd_check.c", "src/pc/cd/cd_image.c",
        "src/pc/runtime/pc_log.c", "src/pc/cd/sha1.c", *[build / name for name in ARCHIVES], "-lm", "-o", program, cwd=ROOT)
    return program


def frames(count, seed=0):
    # Deliberately asymmetric bytes expose both frame stride errors and CDDA byte swapping.
    return b"".join(bytes((seed + i * 17 + j * 13 + j // 97) & 255 for j in range(2352)) for i in range(count))


def create(tmp_path, payload, tracks, codec):
    chdman = shutil.which("chdman")
    if not chdman:
        pytest.skip("chdman is not installed (no package installation)")
    (tmp_path / "disc.bin").write_bytes(payload)
    cue = tmp_path / "disc.cue"
    cue.write_text('FILE "disc.bin" BINARY\n' + tracks)
    chd = tmp_path / "disc.chd"
    run(chdman, "createcd", "-i", cue, "-o", chd, "-c", codec, "-np", "1")
    run(chdman, "verify", "-i", chd)
    return chd, cue


@pytest.mark.parametrize("codec", ["cdlz", "cdzl", "cdfl", "none"])
def test_raw_frames_and_hunk_boundaries(checker, tmp_path, codec):
    chd, cue = create(tmp_path, frames(19), "TRACK 01 MODE2/2352\nINDEX 01 00:00:00\n", codec)
    output = run(checker, chd, cue)
    assert "track 1: 19 sectors, byte equality and SHA-1 equality" in output
    assert "PASS: 19 sectors" in output
    # CHD magic detection also works with an arbitrary extension.
    renamed = chd.with_suffix(".image")
    chd.rename(renamed)
    assert "PASS: 19 sectors" in run(checker, renamed, cue)


def test_track_padding_and_audio_endianness(checker, tmp_path):
    payload = frames(101) + frames(87, seed=89)
    chd, _ = create(tmp_path, payload, "TRACK 01 MODE2/2352\nINDEX 01 00:00:00\n"
                     "TRACK 02 AUDIO\nINDEX 01 00:01:26\n", "cdlz,cdzl,cdfl")
    output = run(checker, chd, "--raw", tmp_path / "disc.bin")
    assert "track 1: 101 sectors" in output
    assert "track 2: 87 sectors" in output
    assert "PASS: 188 sectors" in output


def test_stored_pregap(checker, tmp_path):
    chd, _ = create(tmp_path, frames(188), "TRACK 01 MODE2/2352\nINDEX 01 00:00:00\n"
                     "TRACK 02 AUDIO\nINDEX 00 00:01:26\nINDEX 01 00:01:31\n", "cdlz")
    assert "PASS: 188 sectors" in run(checker, chd, "--raw", tmp_path / "disc.bin")


def test_generated_gaps(checker, tmp_path):
    payload = frames(101) + frames(87, seed=89)
    chd, _ = create(tmp_path, payload, "TRACK 01 MODE2/2352\nINDEX 01 00:00:00\n"
                     "TRACK 02 AUDIO\nPREGAP 00:00:05\nINDEX 01 00:01:26\nPOSTGAP 00:00:03\n", "cdlz")
    reference = tmp_path / "with-gaps.bin"
    reference.write_bytes(payload[:101 * 2352] + bytes(5 * 2352) + payload[101 * 2352:] + bytes(3 * 2352))
    assert "PASS: 196 sectors" in run(checker, chd, "--raw", reference)


def test_missing_and_malformed_chd_fail(checker, tmp_path):
    for name, content in (("bad.chd", b"MComprHD" + b"\0" * 128), ("missing.chd", None)):
        path = tmp_path / name
        if content is not None:
            path.write_bytes(content)
        result = subprocess.run([checker, path, "--raw", tmp_path / "unused.bin"], capture_output=True, text=True)
        assert result.returncode != 0
        assert "CHD:" in result.stderr


@pytest.mark.parametrize("count", ["4294967296", "9999999999999999999999999999999", "-1"])
def test_invalid_metadata_numbers(checker, tmp_path, count):
    chd, _ = create(tmp_path, frames(19), "TRACK 01 MODE2/2352\nINDEX 01 00:00:00\n", "none")
    metadata = f"TRACK:1 TYPE:MODE2_RAW SUBTYPE:NONE FRAMES:{count} PREGAP:0 PGTYPE:MODE2_RAW PGSUB:NONE POSTGAP:0"
    run(shutil.which("chdman"), "addmeta", "-i", chd, "-t", "CHT2", "-ix", "0", "-vt", metadata)
    result = subprocess.run([checker, chd, "--raw", tmp_path / "disc.bin"], capture_output=True, text=True)
    assert result.returncode != 0
    assert "CHD: track 1:" in result.stderr


def test_real_disc_when_present(checker):
    chd, cue = ROOT / "disks/us/MEGAMAN_LEGENDS.chd", ROOT / "disks/us/MML.cue"
    if not chd.is_file() or not cue.is_file():
        pytest.skip("user's CHD and extracted CUE are not both present")
    assert "pc-chdcheck: PASS:" in run(checker, chd, cue)


def test_runner_disc_selection(tmp_path):
    sys.path.insert(0, str(ROOT / "tools/pc"))
    import game_run
    config = tmp_path / "config"
    config.mkdir()
    shutil.copy(ROOT / "config/disc.us.yaml", config / "disc.us.yaml")
    disc = tmp_path / "disks/us"
    disc.mkdir(parents=True)
    chd = disc / "MEGAMAN_LEGENDS.chd"
    chd.touch()
    assert game_run.disc_args(None, [], tmp_path)[:2] == ["--chd", str(chd)]
    cue = disc / "MML.cue"
    cue.touch()
    assert game_run.disc_args(None, [], tmp_path)[:2] == ["--cue", str(cue)]
    explicit = tmp_path / "explicit.chd"
    explicit.touch()
    assert game_run.disc_args(None, [], tmp_path, chd="explicit.chd")[:2] == ["--chd", str(explicit)]
    assert "--cue" not in game_run.disc_args(None, ["--chd", "chosen.chd"], tmp_path)
    cue.unlink()
    with pytest.raises(game_run.SetupError):
        game_run.disc_args(game_run.DEFAULT_CUE, [], tmp_path)


def test_runner_rung_view_hint_needs_fncov(tmp_path):
    """A fresh clone has no Redux function-coverage JSON: the runner's last line must not send it to closure.py --report."""
    sys.path.insert(0, str(ROOT / "tools/pc"))
    import game_run
    log = tmp_path / "build/pc/pc_game.log"
    assert game_run.output_line(log, tmp_path) == "pc-game: output in build/pc/pc_game.log"
    fncov = tmp_path / game_run.FNCOV_DEFAULT
    fncov.parent.mkdir(parents=True)
    fncov.write_text("{}")
    line = game_run.output_line(log, tmp_path)
    assert "`.venv/bin/python tools/pc/closure.py --report --log build/pc/pc_game.log`" in line
    # The printed command names the real script and the venv interpreter the guide's setup creates.
    interp, script = game_run.CLOSURE_CMD.split()
    assert interp == ".venv/bin/python" and (ROOT / script).is_file()
    # A log path with a space is quoted, so the command still runs as printed.
    spaced = tmp_path / "build/pc/my run.log"
    assert "--log 'build/pc/my run.log'`" in game_run.output_line(spaced, tmp_path)
