"""tools/pc/configure_pc.py (the PC build's ninja file) and tools/pc/build_sdl3.py (the SDL3 command lines), on scratch
trees: no SDL3 build, no network, no matching build."""
import io
import shlex
import re
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools" / "pc"))
import build_sdl3  # noqa: E402
import configure_pc  # noqa: E402
import jobs  # noqa: E402


def test_data_elfs_share_gensyms_inputs_and_exclude_logo(tmp_path):
    game = ["src/main/game.c", "src/ovl/st02/text.c", "src/ovl/st01/text.c", "src/ovl/st02/other.c"]
    assert configure_pc.data_elfs(tmp_path, "build/test/main.elf", game) == [
        "build/test/main.elf", "build/test/ovl/st01.elf", "build/test/ovl/st02.elf"]
    for rel in [*game, "src/logo/game.c", "src/pc/runtime/core.c"]:
        path = tmp_path / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.touch()
    assert configure_pc.data_elfs(tmp_path) == [
        "build/us/main.elf", "build/us/ovl/st01.elf", "build/us/ovl/st02.elf"]


def unwrap(text):
    """Ninja text with every `$`+newline continuation joined: ninja_syntax wraps a long line at a space as ` $` and goes on
    with an indent (4 spaces on a build line, 6 in a rule's or an edge's variable), so a command or an edge matched as one
    string must be read through this (m7-harden5 r1; one helper for every such assertion). An escaped `$$` that ends a line
    is no continuation."""
    return re.sub(r"(?<!\$)((?:\$\$)*)\$\n *", r"\1", text)


def test_the_job_cap_is_16_and_the_makefile_agrees():
    """One cap for the PC builds and the permuter (16 cores since 2026-10-22; 12 from 2026-10-09, 62 GiB of RAM); the Makefile's literal must equal jobs.py."""
    assert jobs.PC_JOBS == 16
    assert configure_pc.JOBS == build_sdl3.MAX_JOBS == jobs.PC_JOBS
    text = (ROOT / "Makefile").read_text()
    assert re.search(r"^override PC_JOBS_MAX := (\d+)$", text, re.M).group(1) == str(jobs.PC_JOBS)
    assert re.search(r"^override _pc_jobs_valid := (.*)$", text, re.M).group(1).split() == [str(i) for i in range(1, jobs.PC_JOBS + 1)]


def test_the_sdl3_rule_takes_the_make_override_and_the_makefile_exports_it():
    """`make PC_JOBS=4 pc-test` must build SDL3 with 4: the rule reads PC_JOBS from the environment (default the cap), and the
    Makefile exports it; build_sdl3 clamps whatever it gets to the cap."""
    assert re.search(r"^export PC_JOBS$", (ROOT / "Makefile").read_text(), re.M)
    assert build_sdl3.build_command("b", 4)[-1] == "4" and build_sdl3.build_command("b", 99)[-1] == str(jobs.PC_JOBS)


def _make(tmp_path, *args, env_jobs=None):
    """Runs the real Makefile through a one-target wrapper makefile (no recipe of the Makefile runs): what the exported PC_JOBS is."""
    import os
    wrapper = tmp_path / "wrapper.mk"
    wrapper.write_text(f"show_pc_jobs:\n\t@echo $$PC_JOBS\n\ninclude {ROOT / 'Makefile'}\n")
    env = {k: v for k, v in os.environ.items() if k != "PC_JOBS"}
    if env_jobs is not None:
        env["PC_JOBS"] = env_jobs
    r = subprocess.run(["make", "-s", "-f", str(wrapper), *args, "show_pc_jobs"], cwd=ROOT, capture_output=True, text=True, env=env, timeout=60)
    assert r.returncode == 0, r.stderr
    return r.stdout.strip()


CLAMPS = [(None, "16"), ("4", "4"), ("12", "12"), ("13", "13"), ("16", "16"), ("17", "16"), ("99", "16"), ("0", "1"), ("abc", "1"), ("", "1"), ("-3", "1"), ("1 2", "1"),
          ("007", "7"), ("%", "1")]


@pytest.mark.parametrize("value,expected", CLAMPS)
def test_make_pc_jobs_is_clamped_for_every_ninja_line_and_the_export(tmp_path, value, expected):
    """`make PC_JOBS=N` never exceeds 16 and is never unlimited: the dry run of every PC ninja recipe carries the clamped -j, and the
    exported value (what the SDL3 rule reads) is the same."""
    args = [] if value is None else [f"PC_JOBS={value}"]
    assert _make(tmp_path, *args) == expected
    for target in ("pc", "pc-game", "pc-ramhash", "pc-frame", "pc-test", "pc-san", "pc-vram"):
        r = subprocess.run(["make", "-n", *args, target], cwd=ROOT, capture_output=True, text=True, timeout=60)
        js = re.findall(r"ninja -f \S+ -j(\S+)", r.stdout)
        assert js, (target, r.stdout, r.stderr)
        assert set(js) == {expected}, (target, js)


@pytest.mark.parametrize("value,expected", CLAMPS)
def test_make_pc_san_test_passes_the_clamped_job_count_to_the_sanitized_functest(value, expected):
    """`make PC_JOBS=4 pc-san-test` starts at most 4 sanitized functest children: the recipe hands the clamped value to san_test.py."""
    args = [] if value is None else [f"PC_JOBS={value}"]
    r = subprocess.run(["make", "-n", *args, "pc-san-test"], cwd=ROOT, capture_output=True, text=True, timeout=60)
    js = re.findall(r"tools/pc/san_test\.py --functest-jobs (\S+)", r.stdout)
    assert js == [expected], (js, r.stdout, r.stderr)


# the cap and every helper of the clamp are `override`: no command-line or environment definition of them can raise or disable the cap
HELPERS = ["PC_JOBS_MAX", "_pc_jobs_valid", "_pc_strip0", "_pc_nodigits", "_pc_jobs_in"]


def test_the_cap_and_every_clamp_helper_are_defined_with_override():
    text = (ROOT / "Makefile").read_text()
    for name in HELPERS:
        assert re.search(rf"^override {name} :?=", text, re.M), name
        assert not re.search(rf"^{name} :?=", text, re.M), name


@pytest.mark.parametrize("bypass", ["PC_JOBS_MAX=99", "PC_JOBS_MAX=0", "PC_JOBS_MAX=", "PC_JOBS_MAX=abc",
                                    "_pc_jobs_valid=99", "_pc_jobs_valid=0 99", "_pc_jobs_valid=",
                                    "_pc_jobs_in=99", "_pc_jobs_in=0", "_pc_strip0=99", "_pc_strip0=", "_pc_nodigits=", "_pc_nodigits=x"])
@pytest.mark.parametrize("jobs_value,expected", [("99", "16"), ("0", "1"), ("abc", "1"), ("5", "5"), (None, "16")])
def test_the_cap_and_helpers_cannot_be_overridden_from_the_command_line(tmp_path, bypass, jobs_value, expected):
    """`make PC_JOBS_MAX=99`, `make _pc_jobs_valid=99 PC_JOBS=99` and the like still give at most 16 (and at least 1) on every ninja
    line and in the exported value."""
    args = [bypass] + ([] if jobs_value is None else [f"PC_JOBS={jobs_value}"])
    assert _make(tmp_path, *args) == expected
    for target in ("pc", "pc-san"):
        r = subprocess.run(["make", "-n", *args, target], cwd=ROOT, capture_output=True, text=True, timeout=60)
        js = re.findall(r"ninja -f \S+ -j(\S+)", r.stdout)
        assert js and set(js) == {expected}, (target, js, r.stderr)


@pytest.mark.parametrize("name,value", [("PC_JOBS_MAX", "99"), ("PC_JOBS_MAX", "0"), ("_pc_jobs_valid", "99"), ("_pc_jobs_in", "99"),
                                        ("_pc_strip0", "99"), ("_pc_nodigits", "")])
@pytest.mark.parametrize("pc_jobs,expected", [("99", "16"), ("0", "1"), (None, "16")])
def test_the_cap_and_helpers_cannot_be_overridden_through_the_environment_even_with_make_e(tmp_path, name, value, pc_jobs, expected):
    """`PC_JOBS_MAX=99 make -e pc` (-e lets the environment beat makefile assignments): still clamped."""
    import os
    env = {k: v for k, v in os.environ.items() if k not in ("PC_JOBS", *HELPERS)} | {name: value}
    if pc_jobs is not None:
        env["PC_JOBS"] = pc_jobs
    for flags in ([], ["-e"]):
        r = subprocess.run(["make", "-n", *flags, "pc"], cwd=ROOT, capture_output=True, text=True, timeout=60, env=env)
        js = re.findall(r"ninja -f \S+ -j(\S+)", r.stdout)
        assert js and set(js) == {expected}, (flags, js, r.stderr)
    wrapper = tmp_path / "wrapper.mk"
    wrapper.write_text(f"show_pc_jobs:\n\t@echo $$PC_JOBS\n\ninclude {ROOT / 'Makefile'}\n")
    r = subprocess.run(["make", "-s", "-e", "-f", str(wrapper), "show_pc_jobs"], cwd=ROOT, capture_output=True, text=True, timeout=60, env=env)
    assert r.stdout.strip() == expected, r.stderr


@pytest.mark.parametrize("value,expected", [("99", "16"), ("0", "1"), ("5", "5")])
def test_make_pc_jobs_from_the_environment_is_clamped_too(tmp_path, value, expected):
    assert _make(tmp_path, env_jobs=value) == expected


TREE = ["src/main/game.c", "src/main/game_80014AC0.c", "src/ovl/st05/text.c", "src/logo/main.c",
        "src/pc/runtime/ps1ram.c", "src/pc/gpu/cap_policy.c", "src/pc/gpu/gpu_classic.c", "src/pc/gpu/gpu_soft.c", "src/pc/psyq/libgpu.c",
        "src/pc/selftest/selftest.c", "src/pc/gputest/gputest.c", "src/pc/gpusoft/gpusoft.c",
        "src/pc/gte/gte.c", "src/pc/gtetest/gtetest.c", "src/pc/gtetest/replay.c",
        "src/pc/cd/cd_image.c", "src/pc/cd/cd_drive.c", "src/pc/psyq/libcd.c", "src/pc/cdtest/cdtest.c",
        "src/pc/cdcheck/cdcheck.c", "src/pc/cd/xa.c", "src/pc/xatest/xatest.c", "src/pc/xacheck/xacheck.c",
        "src/pc/xaplay/xaplay.c", "src/pc/runtime/clock.c", "src/pc/runtime/motion_pad.c", "src/pc/runtime/pad.c", "src/pc/runtime/touch_pad.c", "src/pc/psyq/libetc.c",
        "src/pc/psyq/libapi.c", "src/pc/sdl/pad_sdl.c", "src/pc/padtest/padtest.c", "src/pc/padinput/padinput.c",
        "src/pc/data/chunk.c", "src/pc/data/datawalk.c", "src/pc/datatest/datatest.c", "src/pc/datacheck/datacheck.c",
        "src/pc/santest/santest.c", "src/pc/runtime/coro.c", "src/pc/psyq/libkernel.c", "src/pc/threadtest/threadtest.c",
        "src/pc/runtime/r4.c", "src/pc/runtime/missing.c", "src/pc/game/pc_main.c", "src/pc/psyq/libgte.c", "src/pc/psyq/libsys.c",
        "src/pc/libgtetest/libgtetest.c", "src/pc/psyq/libsnd.c", "src/pc/psyq/libspu.c", "src/pc/sndtest/sndtest.c",
        "src/pc/sdl/video.c", "src/pc/game/frontend.c", "src/pc/videotest/videotest.c", "src/pc/gpu/display.c", "src/pc/gpu/png.c",
        "src/pc/gpu/framedump.c", "src/pc/functest/main.c", "src/pc/functest/Model_table_entry.c",
        "src/pc/card/mcd.c", "src/pc/card/card_model.c", "src/pc/psyq/libcard.c", "src/pc/cardtest/cardtest.c",
        "src/pc/spu/spu_ram.c", "src/pc/spu/adpcm.c", "src/pc/spu/adsr.c", "src/pc/spu/voice.c", "src/pc/spu/mix.c",
        "src/pc/spu/reverb.c", "src/pc/sputest/sputest.c"]


def make_tree(tmp_path, files=TREE):
    for rel in files:
        p = tmp_path / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text("int x;\n")
    return tmp_path


def fake_flags(rel):
    return ["-Iinclude", "-DVERSION_PC", f"-DUNIT_{Path(rel).stem}"]


def generate(tmp_path, files=TREE, build="build/pc", sanitize=False, callmap=False, platform="linux", arch=None):
    out = io.StringIO()
    outputs = configure_pc.generate(make_tree(tmp_path, files), build, fake_flags, "build/us/main.elf", out, sanitize=sanitize,
                                    callmap=callmap, platform=platform, arch=arch)
    return out.getvalue(), outputs


def edges(text):
    """{first output: (rule, inputs, {variable: value})} of the ninja file (continuation lines joined)."""
    text = unwrap(text)
    result, cur = {}, None
    for line in text.splitlines():
        m = re.match(r"build (\S+)(?: [^:]*)?: (\w+) ?(.*)$", line)
        if m:
            cur = m[1]
            result[cur] = (m[2], m[3], {})
        elif line.startswith("  ") and cur and " = " in line:
            k, v = line.strip().split(" = ", 1)
            result[cur][2][k] = v
    return result


def test_sources_are_split_into_game_runtime_and_selftest(tmp_path):
    (game, runtime, sdl, selftest, gputest, gpusoft, gtetest, cdtest, cdcheck, xatest, xacheck, xaplay, padtest,
     padinput, datatest, datacheck, santest, threadtest, pcgame, libgtetest, sndtest, sputest, videotest, functest, cardtest) = configure_pc.pc_sources(make_tree(tmp_path))
    assert game == ["src/main/game.c", "src/main/game_80014AC0.c", "src/ovl/st05/text.c"]     # LOGO's is out
    assert runtime == ["src/pc/card/card_model.c", "src/pc/card/mcd.c", "src/pc/cd/cd_drive.c", "src/pc/cd/cd_image.c", "src/pc/cd/xa.c", "src/pc/data/chunk.c",
                       "src/pc/data/datawalk.c", "src/pc/gpu/cap_policy.c", "src/pc/gpu/display.c", "src/pc/gpu/framedump.c", "src/pc/gpu/gpu_classic.c", "src/pc/gpu/gpu_soft.c", "src/pc/gpu/png.c", "src/pc/gte/gte.c", "src/pc/psyq/libapi.c", "src/pc/psyq/libcard.c", "src/pc/psyq/libcd.c",
                       "src/pc/psyq/libetc.c", "src/pc/psyq/libgpu.c", "src/pc/psyq/libgte.c", "src/pc/psyq/libkernel.c", "src/pc/psyq/libsnd.c", "src/pc/psyq/libspu.c", "src/pc/psyq/libsys.c",
                       "src/pc/runtime/clock.c",
                       "src/pc/runtime/coro.c", "src/pc/runtime/missing.c", "src/pc/runtime/motion_pad.c", "src/pc/runtime/pad.c", "src/pc/runtime/ps1ram.c",
                       "src/pc/runtime/r4.c", "src/pc/runtime/touch_pad.c", "src/pc/spu/adpcm.c", "src/pc/spu/adsr.c", "src/pc/spu/mix.c", "src/pc/spu/reverb.c", "src/pc/spu/spu_ram.c",
                       "src/pc/spu/voice.c"]
    assert libgtetest == ["src/pc/libgtetest/libgtetest.c"] and "src/pc/libgtetest/libgtetest.c" not in runtime
    assert sndtest == ["src/pc/sndtest/sndtest.c"] and "src/pc/sndtest/sndtest.c" not in runtime
    assert sputest == ["src/pc/sputest/sputest.c"] and "src/pc/sputest/sputest.c" not in runtime
    assert pcgame == ["src/pc/game/frontend.c", "src/pc/game/pc_main.c"] and "src/pc/game/pc_main.c" not in runtime
    assert functest == ["src/pc/functest/Model_table_entry.c", "src/pc/functest/main.c"] and "src/pc/functest/main.c" not in runtime
    assert cardtest == ["src/pc/cardtest/cardtest.c"] and "src/pc/cardtest/cardtest.c" not in runtime
    assert videotest == ["src/pc/videotest/videotest.c"] and "src/pc/videotest/videotest.c" not in runtime
    assert sdl == ["src/pc/sdl/pad_sdl.c", "src/pc/sdl/video.c"]      # the SDL3 input and window are not runtime: they need the SDL3 headers
    assert padtest == ["src/pc/padtest/padtest.c"] and padinput == ["src/pc/padinput/padinput.c"]
    assert selftest == ["src/pc/selftest/selftest.c"]
    assert gputest == ["src/pc/gputest/gputest.c"]
    assert gpusoft == ["src/pc/gpusoft/gpusoft.c"]
    assert gtetest == ["src/pc/gtetest/gtetest.c", "src/pc/gtetest/replay.c"]
    assert cdtest == ["src/pc/cdtest/cdtest.c"]
    assert cdcheck == ["src/pc/cdcheck/cdcheck.c"]
    assert datatest == ["src/pc/datatest/datatest.c"] and datacheck == ["src/pc/datacheck/datacheck.c"]
    assert santest == ["src/pc/santest/santest.c"] and "src/pc/santest/santest.c" not in runtime
    assert threadtest == ["src/pc/threadtest/threadtest.c"] and "src/pc/threadtest/threadtest.c" not in runtime
    assert xatest == ["src/pc/xatest/xatest.c"] and xacheck == ["src/pc/xacheck/xacheck.c"] and xaplay == ["src/pc/xaplay/xaplay.c"]
    assert "src/pc/cd/xa.c" in runtime


def test_game_objects_use_the_pc_flags_and_the_units_cpp_flags(tmp_path):
    text, _ = generate(tmp_path)
    e = edges(text)
    fl = e["build/pc/obj/src/main/game.o"][2]["cflags"].split()
    for want in ("-m64", "-DVERSION_PC", "-DNON_MATCHING", "-funsigned-char", "-fno-strict-aliasing", "-fwrapv",
                 "-fno-pie", "-fdata-sections", "-ffunction-sections", "-g", "-Iinclude", "-DUNIT_game"):
        assert want in fl
    assert fl.count("-DVERSION_PC") == 1                      # the unit's flag and ours are one
    assert "-DVERSION_US" not in fl and "-Werror" not in fl   # decompiled code: warnings are not errors
    assert "-Werror=int-to-pointer-cast" in fl and "-Werror=pointer-to-int-cast" in fl
    assert "build/pc/obj/src/logo/main.o" not in e
    assert "-DUNIT_game_80014AC0" in e["build/pc/obj/src/main/game_80014AC0.o"][2]["cflags"]


def test_runtime_is_built_with_its_own_warnings_as_errors(tmp_path):
    e = edges(generate(tmp_path)[0])
    fl = e["build/pc/obj/src/pc/runtime/ps1ram.o"][2]["cflags"].split()
    assert "-Wall" in fl and "-Wextra" in fl and "-Werror" in fl and "-Isrc/pc/runtime" in fl and "-Isrc/pc/gpu" in fl
    gl = e["build/pc/obj/src/pc/psyq/libgpu.o"][2]["cflags"].split()
    assert "-Werror" in gl and "-Isrc/pc/gpu" in gl and "-Iinclude" in gl
    assert not any(f.startswith("-DUNIT_") for f in fl)       # no unit settings: it is not a game unit
    st = e["build/pc/obj/src/pc/selftest/selftest.o"]
    assert "-Ibuild/pc/sdl3/install/include" in st[2]["cflags"].split()
    assert "-Ibuild/pc/sdl3/install/include" not in e["build/pc/obj/src/pc/runtime/ps1ram.o"][2]["cflags"]


def test_archives_hold_the_right_objects(tmp_path):
    e = edges(generate(tmp_path)[0])
    game = e["build/pc/libgame.a"][1].split(" |")[0].split()
    assert game == ["build/pc/obj/src/main/game.o", "build/pc/obj/src/main/game_80014AC0.o"]       # main only: the overlays are linked apart
    ovl = e["build/pc/libpcovl.a"]
    assert ovl[0] == "ar" and ovl[1].split() == ["build/pc/ovl/st05.o"]
    ol = e["build/pc/ovl/st05.o"]
    assert ol[0] == "ovlink" and ol[1].split(" |")[0] == "build/pc/obj/src/ovl/st05/text.o"
    assert ol[2] == {"id": "st05", "elf": "build/us/ovl/st05.elf"}
    assert "build/us/ovl/st05.elf" in ol[1] and "tools/pc/ovl_link.py" in ol[1]
    assert e["build/pc/libpcrt.a"][1].split() == [
        "build/pc/obj/src/pc/card/card_model.o",
        "build/pc/obj/src/pc/card/mcd.o",
        "build/pc/obj/src/pc/cd/cd_drive.o",
        "build/pc/obj/src/pc/cd/cd_image.o",
        "build/pc/obj/src/pc/cd/xa.o",
        "build/pc/obj/src/pc/data/chunk.o",
        "build/pc/obj/src/pc/data/datawalk.o",
        "build/pc/obj/src/pc/gpu/cap_policy.o",
        "build/pc/obj/src/pc/gpu/display.o",
        "build/pc/obj/src/pc/gpu/framedump.o",
        "build/pc/obj/src/pc/gpu/gpu_classic.o",
        "build/pc/obj/src/pc/gpu/gpu_soft.o",
        "build/pc/obj/src/pc/gpu/png.o",
        "build/pc/obj/src/pc/gte/gte.o",
        "build/pc/obj/src/pc/psyq/libapi.o",
        "build/pc/obj/src/pc/psyq/libcard.o",
        "build/pc/obj/src/pc/psyq/libcd.o",
        "build/pc/obj/src/pc/psyq/libetc.o",
        "build/pc/obj/src/pc/psyq/libgpu.o",
            "build/pc/obj/src/pc/psyq/libgte.o",
        "build/pc/obj/src/pc/psyq/libkernel.o",
        "build/pc/obj/src/pc/psyq/libsnd.o",
        "build/pc/obj/src/pc/psyq/libspu.o",
            "build/pc/obj/src/pc/psyq/libsys.o",
        "build/pc/obj/src/pc/runtime/clock.o",
        "build/pc/obj/src/pc/runtime/coro.o",
        "build/pc/obj/src/pc/runtime/missing.o",
        "build/pc/obj/src/pc/runtime/motion_pad.o",
        "build/pc/obj/src/pc/runtime/pad.o",
        "build/pc/obj/src/pc/runtime/ps1ram.o",
        "build/pc/obj/src/pc/runtime/r4.o",
        "build/pc/obj/src/pc/runtime/touch_pad.o",
        "build/pc/obj/src/pc/spu/adpcm.o",
        "build/pc/obj/src/pc/spu/adsr.o",
        "build/pc/obj/src/pc/spu/mix.o",
        "build/pc/obj/src/pc/spu/reverb.o",
        "build/pc/obj/src/pc/spu/spu_ram.o",
        "build/pc/obj/src/pc/spu/voice.o"]
    assert e["build/pc/libgame.a"][0] == "ar"


def test_syms_come_from_the_matching_elf_and_the_objects_without_sdl(tmp_path):
    text, _ = generate(tmp_path)
    syms = [ln for ln in unwrap(text).splitlines() if ln.startswith("build build/pc/syms.ld")][0]
    assert "build/us/main.elf" in syms and "tools/pc/gen_syms.py" in syms
    assert "obj/src/main/game.o" in syms and "obj/src/pc/runtime/ps1ram.o" in syms
    assert "selftest" not in syms and "gputest" not in syms     # `libs` must not need the SDL3 headers
    assert "--elf build/us/main.elf --aliases config/link_aliases.us.txt --out $out $ovl_elfs $in" in unwrap(text)
    assert "config/link_aliases.us.txt" in syms and "tools/ovl_symbols.py" in syms   # m7-sceneal1: the alias list and its reader
    assert edges(text)["build/pc/syms.ld"][2]["ovl_elfs"] == "--overlay-elf build/us/ovl/st05.elf" and "build/us/ovl/st05.elf" in syms
    assert "obj/src/ovl/st05/text.o" not in syms                 # the overlays' C definitions are prefixed: main's objects only


def test_libs_target_is_free_of_sdl3_and_selftest_depends_on_it(tmp_path):
    text, _ = generate(tmp_path)
    flat = unwrap(text)
    libs = [ln for ln in flat.splitlines() if ln.startswith("build libs:")][0]
    assert "libgame.a" in libs and "libpcrt.a" in libs and "syms.ld" in libs and "sdl" not in libs.lower()
    st_obj = [ln for ln in flat.splitlines() if ln.startswith("build build/pc/obj/src/pc/selftest/selftest.o")][0]
    assert "|| build/pc/sdl3/install/include/SDL3/SDL.h" in st_obj            # order-only: the header first
    link = [ln for ln in flat.splitlines() if ln.startswith("build build/pc/pc_selftest:")][0]
    for dep in ("libpcrt.a", "libgame.a", "syms.ld", "src/pc/runtime/arena.ld", "libSDL3.a"):
        assert dep in link
    assert "default pc" in text


def test_link_command_order_and_flags(tmp_path):
    text, _ = generate(tmp_path)
    rule = unwrap(text[text.index("rule link"):].split("\n\n")[0])
    cmd = [ln for ln in rule.splitlines() if "command" in ln][0]
    assert "-m64 -no-pie -o $out $objs $libs $chdr $syms -T src/pc/runtime/arena.ld" in cmd
    assert "pkg-config --static --libs sdl3" in cmd and "PKG_CONFIG_PATH=build/pc/sdl3/install/lib/pkgconfig" in cmd
    e = edges(text)["build/pc/pc_selftest"][2]
    assert e["libs"] == "build/pc/libpcsdl.a build/pc/libpcrt.a build/pc/libgame.a" and e["syms"] == "build/pc/syms.ld"
    assert e["objs"] == "build/pc/obj/src/pc/selftest/selftest.o"


def test_gputest_links_the_runtime_only(tmp_path):
    text, _ = generate(tmp_path)
    e = edges(text)
    prog = e["build/pc/pc_gputest"]
    assert prog[0] == "linkrt"
    assert prog[2]["libs"] == "build/pc/libpcrt.a" and prog[2]["objs"] == "build/pc/obj/src/pc/gputest/gputest.o"
    flat = unwrap(text)
    link = [ln for ln in flat.splitlines() if ln.startswith("build build/pc/pc_gputest:")][0]
    assert "libSDL3" not in link and "syms.ld" not in link and "libgame.a" not in link and "arena.ld" in link
    obj = [ln for ln in flat.splitlines() if ln.startswith("build build/pc/obj/src/pc/gputest/gputest.o")][0]
    assert "||" not in obj                                      # no SDL3 header first
    assert "-Isrc/pc/gpu" in e["build/pc/obj/src/pc/gputest/gputest.o"][2]["cflags"].split()
    rule = unwrap(text[text.index("rule linkrt"):].split("\nrule ")[0])
    assert "-m64 -no-pie -o $out $objs $libs $chdr -T src/pc/runtime/arena.ld -lm" in rule and "pkg-config" not in rule
    assert "build pc: phony build/pc/pc_selftest build/pc/pc_gputest build/pc/pc_gpusoft build/pc/pc_gtetest build/pc/pc_cdtest build/pc/pc_xatest build/pc/pc_xaplay build/pc/pc_padtest build/pc/pc_padinput" in flat
    phony = flat.split("build pc: phony")[1].split("\n")[0]
    assert "build/pc/pc_cdcheck" not in phony and "build/pc/pc_xacheck" not in phony


def test_gpusoft_links_the_runtime_only(tmp_path):
    text, _ = generate(tmp_path)
    e = edges(text)
    prog = e["build/pc/pc_gpusoft"]
    assert prog[0] == "linkrt"
    assert prog[2]["libs"] == "build/pc/libpcrt.a" and prog[2]["objs"] == "build/pc/obj/src/pc/gpusoft/gpusoft.o"
    flat = unwrap(text)
    link = [ln for ln in flat.splitlines() if ln.startswith("build build/pc/pc_gpusoft:")][0]
    assert "libSDL3" not in link and "syms.ld" not in link and "libgame.a" not in link and "arena.ld" in link
    assert "-Isrc/pc/gpu" in e["build/pc/obj/src/pc/gpusoft/gpusoft.o"][2]["cflags"].split()
    # the software GPU is runtime code: in the archive, not in a test program
    assert "build/pc/obj/src/pc/gpu/gpu_soft.o" in e["build/pc/libpcrt.a"][1]
    assert "gpusoft" not in e["build/pc/libpcrt.a"][1]


def test_gtetest_links_the_runtime_only(tmp_path):
    text, _ = generate(tmp_path)
    e = edges(text)
    prog = e["build/pc/pc_gtetest"]
    assert prog[0] == "linkrt"
    assert prog[2]["libs"] == "build/pc/libpcrt.a" and prog[2]["objs"] == "build/pc/obj/src/pc/gtetest/gtetest.o build/pc/obj/src/pc/gtetest/replay.o"
    flat = unwrap(text)
    link = [ln for ln in flat.splitlines() if ln.startswith("build build/pc/pc_gtetest:")][0]
    assert "libSDL3" not in link and "syms.ld" not in link and "libgame.a" not in link and "arena.ld" in link
    fl = e["build/pc/obj/src/pc/gtetest/gtetest.o"][2]["cflags"].split()
    assert "-Isrc/pc/gte" in fl and "-Iinclude" in fl and "-Werror" in fl
    # the GTE is runtime code: in the archive, not in the test program
    assert "build/pc/obj/src/pc/gte/gte.o" in e["build/pc/libpcrt.a"][1]
    assert "gtetest" not in e["build/pc/libpcrt.a"][1]


def test_cdtest_links_the_runtime_only_and_cdcheck_also_the_symbols(tmp_path):
    text, _ = generate(tmp_path)
    e = edges(text)
    flat = unwrap(text)
    prog = e["build/pc/pc_cdtest"]
    assert prog[0] == "linkrt" and prog[2]["libs"] == "build/pc/libpcrt.a"
    link = [ln for ln in flat.splitlines() if ln.startswith("build build/pc/pc_cdtest:")][0]
    assert "libSDL3" not in link and "syms.ld" not in link and "libgame.a" not in link
    assert "-Isrc/pc/cd" in e["build/pc/obj/src/pc/cdtest/cdtest.o"][2]["cflags"].split()
    chk = e["build/pc/pc_cdcheck"]
    assert chk[0] == "linksyms" and chk[2]["syms"] == "build/pc/syms.ld" and chk[2]["libs"] == "build/pc/libpcrt.a"
    link = [ln for ln in flat.splitlines() if ln.startswith("build build/pc/pc_cdcheck:")][0]
    assert "libSDL3" not in link and "syms.ld" in link and "arena.ld" in link
    # the CD layer and its libcd are runtime code: in the archive, not in a test program
    assert "build/pc/obj/src/pc/cd/cd_drive.o" in e["build/pc/libpcrt.a"][1]
    assert "build/pc/obj/src/pc/psyq/libcd.o" in e["build/pc/libpcrt.a"][1]
    assert "cdtest" not in e["build/pc/libpcrt.a"][1] and "cdcheck" not in e["build/pc/libpcrt.a"][1]


def test_repo_root_define_survives_the_shell_ninja_and_c(tmp_path):
    for name in ("plain", "with space", 'q"uote', "dollar$x", "back\\slash"):
        root = tmp_path / name
        root.mkdir()
        word = shlex.split(configure_pc.repo_root_define(root).replace("$$", "$"))
        assert len(word) == 1
        # what the C preprocessor sees: a string literal that unescapes to the absolute path
        lit = word[0].split("=", 1)[1]
        assert lit.startswith('"') and lit.endswith('"')
        assert lit[1:-1].replace('\\"', '"').replace("\\\\", "\\") == str(root.resolve())


def test_xa_programs_and_the_decoder(tmp_path):
    text, _ = generate(tmp_path)
    e = edges(text)
    flat = unwrap(text)
    # the decoder is runtime code: in the archive, not in a test program
    assert "build/pc/obj/src/pc/cd/xa.o" in e["build/pc/libpcrt.a"][1]
    assert not any(t in e["build/pc/libpcrt.a"][1] for t in ("xatest", "xacheck", "xaplay"))
    for name in ("pc_xatest", "pc_xacheck"):
        link = [ln for ln in flat.splitlines() if ln.startswith(f"build build/pc/{name}:")][0]
        assert e[f"build/pc/{name}"][0] == "linkrt" and "libSDL3" not in link and "syms.ld" not in link, name
    assert "-Isrc/pc/cd" in e["build/pc/obj/src/pc/xatest/xatest.o"][2]["cflags"].split()
    # the output confinement (src/pc/runtime/outpath.c) of pc_xacheck, pc_game, pc_cdtest and pc_gpusoft (--play-scenes) is bound to the
    # repository root baked in at build time (not the cwd); no other unit gets it
    cflags = e["build/pc/obj/src/pc/xacheck/xacheck.o"][2]["cflags"]
    assert f'-DPC_REPO_ROOT="{tmp_path.resolve()}"' in shlex.split(cflags)
    assert not any("PC_REPO_ROOT" in v[2].get("cflags", "") for k, v in e.items()
                   if not any(u in k for u in ("xacheck", "pc/game/", "cdtest/", "videotest/", "gpusoft/", "cardtest/", "selftest/")) and len(v) > 2)
    for unit in ("xacheck/xacheck", "game/pc_main", "cdtest/cdtest", "gpusoft/playscenes"):
        key = f"build/pc/obj/src/pc/{unit}.o"
        if key in e:
            assert f'-DPC_REPO_ROOT="{tmp_path.resolve()}"' in shlex.split(e[key][2]["cflags"]), unit
    # the player is the only one with SDL3: its objects get the SDL3 include path and wait for the header stamp
    play = e["build/pc/pc_xaplay"]
    assert play[0] == "linksdl" and play[2]["libs"] == "build/pc/libpcrt.a"
    link = [ln for ln in flat.splitlines() if ln.startswith("build build/pc/pc_xaplay:")][0]
    assert "arena.ld" in link and "syms.ld" not in link
    assert "-Ibuild/pc/sdl3/install/include" in e["build/pc/obj/src/pc/xaplay/xaplay.o"][2]["cflags"].split()
    obj = [ln for ln in flat.splitlines() if ln.startswith("build build/pc/obj/src/pc/xaplay/xaplay.o")][0]
    assert "||" in obj
    rule = unwrap(text[text.index("rule linksdl"):].split("\n\n")[0])
    assert "pkg-config" in rule and "src/pc/runtime/arena.ld" in rule


def test_thread_test_program_links_the_runtime_and_the_game_archive(tmp_path):
    text, _ = generate(tmp_path)
    e = edges(text)
    flat = unwrap(text)
    rt = e["build/pc/libpcrt.a"][1]
    assert "obj/src/pc/runtime/coro.o" in rt and "obj/src/pc/psyq/libkernel.o" in rt and "threadtest" not in rt
    pt = e["build/pc/pc_threadtest"]
    link = [ln for ln in flat.splitlines() if ln.startswith("build build/pc/pc_threadtest:")][0]
    assert pt[0] == "linkgame" and pt[2]["libs"] == "build/pc/libpcrt.a build/pc/libgame.a" and pt[2]["syms"] == "build/pc/syms.ld"
    assert "libSDL3" not in link and "-Wl,--gc-sections" in flat.split("rule linkgame")[1].split("rule ")[0]
    assert "build/pc/pc_threadtest" in e["pc"][1].split()


def test_libgte_test_program_links_the_runtime_and_the_symbols(tmp_path):
    text, _ = generate(tmp_path)
    e = edges(text)
    flat = unwrap(text)
    rt = e["build/pc/libpcrt.a"][1]
    assert "obj/src/pc/psyq/libgte.o" in rt and "obj/src/pc/psyq/libsys.o" in rt and "libgtetest" not in rt
    prog = e["build/pc/pc_libgtetest"]
    link = [ln for ln in flat.splitlines() if ln.startswith("build build/pc/pc_libgtetest:")][0]
    assert prog[0] == "linksyms" and prog[2]["libs"] == "build/pc/libpcrt.a" and prog[2]["syms"] == "build/pc/syms.ld"
    assert "libSDL3" not in link and "libgame.a" not in link and "arena.ld" in link
    assert "build/pc/pc_libgtetest" in e["pc"][1].split()


def test_closure_rule_stub_archive_and_the_game_program(tmp_path):
    text, _ = generate(tmp_path)
    e = edges(text)
    flat = unwrap(text)
    cl = e["build/pc/closure/stubs.c"]
    assert cl[0] == "closure" and cl[1].split(" |")[0].split() == ["build/pc/libgame.a", "build/pc/ovl/st05.o"]
    implicit = cl[1].split("| ")[1].split()
    for dep in ("build/pc/libpcrt.a", "build/us/main.elf", "build/us/ovl/st05.elf", "build/us/ovl/st05.bin", "objdiff.json", "tools/pc/closure.py", "tools/progress.py", "tools/pc/redux_fncov.py"):
        assert dep in implicit
    assert "restat = 1" in flat.split("rule closure")[1].split("\n\n")[0].replace("\n  ", "\n")
    outs = [ln for ln in flat.splitlines() if ln.startswith("build build/pc/closure/stubs.c")][0].split(":")[0]
    assert "build/pc/closure/r4_main.c" in outs and "build/pc/closure/r4_ovl.c" in outs
    assert "--ovl-elf-dir build/us/ovl" in " ".join(flat.split("rule closure")[1].split("\n")[1].split())
    assert e["build/pc/libpcstubs.a"][0] == "ar" and e["build/pc/libpcstubs.a"][1].split() == [
        "build/pc/closure/stubs.o", "build/pc/closure/r4_main.o", "build/pc/closure/r4_ovl.o"]
    for obj in ("stubs", "r4_main", "r4_ovl"):
        fl = e[f"build/pc/closure/{obj}.o"][2]["cflags"].split()
        assert "-fno-builtin" in fl and "-foptimize-sibling-calls" in fl and "-Isrc/pc/runtime" in fl and "-Werror" in fl
    g = e["build/pc/pc_game"]
    assert g[0] == "linkpcgame" and g[2]["objs"] == "build/pc/obj/src/pc/game/frontend.o build/pc/obj/src/pc/game/pc_main.o"
    # libpcstubs.a last: the table and the stubs resolve what the game objects leave undefined; the group lets libgame.a and libpcrt.a
    # refer back and forth (libgame needs the HLE, the HLE needs the game's data)
    assert g[2]["libs"] == "build/pc/libpcsdl.a build/pc/libpcrt.a build/pc/libgame.a build/pc/libpcovl.a build/pc/libpcstubs.a" and g[2]["syms"] == "build/pc/syms.ld"
    rule = flat.split("rule linkpcgame")[1].split("\nrule ")[0]
    cmd = " ".join([ln for ln in rule.splitlines() if "command" in ln][0].split())
    assert "-Wl,--gc-sections" in cmd and "-Wl,--start-group $libs -Wl,--end-group" in cmd and "-T src/pc/runtime/arena.ld" in cmd
    assert "pkg-config --static --libs sdl3" in cmd and cmd.index("--end-group") < cmd.index("pkg-config")    # the static SDL3 after the group
    assert "libSDL3.a" in e["build/pc/pc_game"][1]                       # the stamp is an input: SDL3 is built before the link
    assert "build/pc/pc_game" in e["pc"][1].split()
    assert "build/pc/pc_selftest" in e["pc"][1].split()


def test_the_closure_inputs_are_not_in_the_libs_target_but_the_stub_archive_is_in_the_game_link(tmp_path):
    e = edges(generate(tmp_path)[0])
    assert "libpcstubs" not in e["libs"][1] and "closure" not in e["libs"][1]       # `ninja libs` stays SDL3- and closure-free
    for prog in ("build/pc/pc_selftest", "build/pc/pc_threadtest", "build/pc/pc_datacheck"):
        assert "libpcstubs" not in e[prog][2].get("libs", "")        # the other programs never see the table or the stubs


def test_the_sanitizer_tree_has_the_closure_too(tmp_path):
    text, _ = generate(tmp_path, sanitize=True, build="build/pc-san")
    e = edges(text)
    assert "build/pc-san/pc_game" in e and e["build/pc-san/closure/stubs.c"][0] == "closure"
    assert "--build-dir build/pc-san" in unwrap(text).split("rule closure")[1].split("\n")[1]
    assert "-fsanitize=address,undefined" in e["build/pc-san/closure/stubs.o"][2]["cflags"]


def test_clock_and_pad_programs_and_the_sdl_input(tmp_path):
    text, _ = generate(tmp_path)
    e = edges(text)
    flat = unwrap(text)
    # the clock and the pad core are runtime (no SDL3): in libpcrt.a; the SDL3 input is its own archive
    rt = e["build/pc/libpcrt.a"][1]
    assert "obj/src/pc/runtime/clock.o" in rt and "obj/src/pc/runtime/pad.o" in rt and "obj/src/pc/psyq/libetc.o" in rt
    assert "pad_sdl" not in rt and "padtest" not in rt and "padinput" not in rt
    assert e["build/pc/libpcsdl.a"][0] == "ar" and e["build/pc/libpcsdl.a"][1].split() == ["build/pc/obj/src/pc/sdl/pad_sdl.o", "build/pc/obj/src/pc/sdl/video.o"]
    sdl_obj = e["build/pc/obj/src/pc/sdl/pad_sdl.o"][2]["cflags"].split()
    assert "-Ibuild/pc/sdl3/install/include" in sdl_obj and "-Werror" in sdl_obj and "-Isrc/pc/runtime" in sdl_obj
    # the runtime's include path knows the SDL input's header (the test program includes it) without the SDL3 headers
    assert "-Isrc/pc/sdl" in e["build/pc/obj/src/pc/runtime/clock.o"][2]["cflags"].split()
    assert "-Ibuild/pc/sdl3/install/include" not in e["build/pc/obj/src/pc/runtime/clock.o"][2]["cflags"].split()
    # pc_padtest: no SDL3, the runtime archive only
    pt = e["build/pc/pc_padtest"]
    link = [ln for ln in flat.splitlines() if ln.startswith("build build/pc/pc_padtest:")][0]
    assert pt[0] == "linkrt" and pt[2]["libs"] == "build/pc/libpcrt.a" and "libSDL3" not in link and "syms.ld" not in link
    assert "-Ibuild/pc/sdl3/install/include" not in e["build/pc/obj/src/pc/padtest/padtest.o"][2]["cflags"].split()
    # pc_padinput: the SDL3 input archive first (it references the pad core), then the runtime, the static SDL3
    pi = e["build/pc/pc_padinput"]
    assert pi[0] == "linksdl" and pi[2]["libs"] == "build/pc/libpcsdl.a build/pc/libpcrt.a"
    assert "-Ibuild/pc/sdl3/install/include" in e["build/pc/obj/src/pc/padinput/padinput.o"][2]["cflags"].split()
    obj = [ln for ln in flat.splitlines() if ln.startswith("build build/pc/obj/src/pc/padinput/padinput.o")][0]
    assert "||" in obj


def test_data_programs_and_the_loader(tmp_path):
    text, _ = generate(tmp_path)
    e = edges(text)
    flat = unwrap(text)
    # the loader and the walks are runtime code: in the archive, not in a program
    rt = e["build/pc/libpcrt.a"][1]
    assert "obj/src/pc/data/chunk.o" in rt and "obj/src/pc/data/datawalk.o" in rt
    assert "datatest" not in rt and "datacheck" not in rt
    for name in ("pc_datatest", "pc_datacheck"):
        link = [ln for ln in flat.splitlines() if ln.startswith(f"build build/pc/{name}:")][0]
        assert e[f"build/pc/{name}"][0] == "linkrt" and e[f"build/pc/{name}"][2]["libs"] == "build/pc/libpcrt.a", name
        assert "libSDL3" not in link and "syms.ld" not in link and "libgame.a" not in link and "arena.ld" in link, name
    assert "-Isrc/pc/data" in e["build/pc/obj/src/pc/datatest/datatest.o"][2]["cflags"].split()
    assert "-Isrc/pc/data" in e["build/pc/obj/src/pc/datacheck/datacheck.o"][2]["cflags"].split()
    # `pc` (and so `make pc-test`) builds the test, `make pc-data` the exit-test program
    pc = [ln for ln in flat.splitlines() if ln.startswith("build pc:")][0]
    assert "pc_datatest" in pc and "pc_datacheck" not in pc


PC_STEP_NAMES = ("build_sdl3", "configure_pc", "pc_selftest")


def pc_step_tokens(text):
    """The PC step names (PC_STEP_NAMES) that occur anywhere in `text` as a raw substring, comments, strings and heredocs included.

    It catches a forbidden step written literally anywhere in the script, and deliberately does not try to catch a step assembled
    at run time from pieces (out of scope: the test guards against accidental inclusion, not an adversarial script).
    """
    return [step for step in PC_STEP_NAMES if step in text]


PC_STEP_PROBES = [  # every one names a step somewhere in its raw text, so every one is flagged
    # executed calls
    "tools/configure_pc.py --build build/pc\n",
    "make tools && .venv/bin/python tools/configure_pc.py\n",
    "n=${#items[@]}; python3 tools/build_sdl3.py\n",
    "echo \"a # b\"; pc_selftest\n",
    # the m7-sdl3test1 reviews' probes: r1 (a `<<` in quotes), r2 (a heredoc line continued, and arithmetic `<<`)
    "echo \"<<'EOF'\"\npython3 tools/configure_pc.py # executed call\n",
    "cat <<'EOF' \\\n; python3 tools/configure_pc.py\nliteral\nEOF\n",
    "echo \"$((1 << 2))\"\npython3 tools/configure_pc.py\n",
    # r3: an escaped blank or operator before `#`, and a `cat` that is a shell function running its heredoc
    "echo \\ #; python3 tools/configure_pc.py\n",
    "echo \\;#; python3 tools/configure_pc.py\n",
    "echo \\(#; python3 tools/configure_pc.py\n",
    "cat() { bash; }\ncat <<'EOF'\npython3 tools/configure_pc.py\nEOF\n",
    # r4: a `#` line inside multiline data that the script then runs (ANSI-C quoting with a backslash-newline, a trimmed heredoc)
    "S=$'echo a\\x5c\n#; pc_selftest\n'\nbash -c \"$S\"\n",
    "S=$(cat <<'EOF'\n# pc_selftest\nEOF\n)\nbash -c \"${S#??}\"\n",
    # the probes of the earlier helpers' own tests
    "echo '<<\"EOF\"'\npython3 tools/configure_pc.py\n",
    "cat \\<<EOF\npython3 tools/configure_pc.py\n",
    "cat <<<'EOF'\npython3 tools/configure_pc.py\n",
    "(( x = 1 << 2 ))\npython3 tools/configure_pc.py\n",
    "echo $'it\\'s # x'; python3 tools/configure_pc.py\n",
    "echo \"$(echo \"a # b\")\"; pc_selftest\n",
    "echo \"`echo \"a # b\"`\"; pc_selftest\n",
    "cat <<EOF\nit's\nEOF\necho ' # '; pc_selftest\n",
    "cat <<'EOF' \f; python3 tools/configure_pc.py\nliteral\nEOF\n",
    "cat <<'EOF'; echo \"a\nb\"; python3 tools/configure_pc.py\nliteral\nEOF\n",
    "echo `echo a # b`; pc_selftest\n",
    "echo $(echo a # b\npc_selftest\n)\n",
    "echo $[1<<2]\npython3 tools/configure_pc.py\n",
    "echo ${x:-<<'EOF'}\npython3 tools/configure_pc.py\n",
    "bash <<'EOF'\npython3 tools/configure_pc.py\nEOF\n",
    "cat <<EOF\n$(python3 tools/configure_pc.py)\nEOF\n",
    "echo a\\\n#; python3 tools/configure_pc.py\n",
    "echo a \\\n# configure_pc.py\n",
    "x=$'a\\\\\n# configure_pc.py\n'\n",
    "x=\"\n# $(python3 tools/configure_pc.py)\"\n",
    "cat <<EOF\n# $(python3 tools/configure_pc.py)\nEOF\n",
    "x=`\n# a `; python3 tools/configure_pc.py\n",
    "x=${y:-\n# a }; python3 tools/configure_pc.py\n",
    "S='echo \"\n# \"; python3 tools/configure_pc.py\n'\nbash -c \"$S\"\n",
    "x=1  # then configure_pc.py\n",
    "cat <<'EOF'\n  (no configure_pc.py here)\nEOF\n",
    "\f# configure_pc.py\n",
    # full-line comments too: the check reads the raw text, so a comment that names a step is reworded
    "# no configure_pc.py, no Ninja here\n",
    "  # pc_selftest would run here\n",
    "\t\t# build_sdl3 (the long part) runs elsewhere\n",
    "make check \\\n  -j16\n# then configure_pc.py, not here\n",
    "echo a \\ \n# configure_pc.py\n",
    "if true; then\n  # their *_check.py --no-build (no configure_pc.py, no Ninja here)\n  :\nfi\n",
    "# configure_pc.py",  # no newline at the end
]


@pytest.mark.parametrize("script", PC_STEP_PROBES)
def test_pc_step_tokens_flags_every_probe(script):
    assert pc_step_tokens(script)


@pytest.mark.parametrize("script", [
    "",
    "# no PC configure step, no Ninja here\n",
    "make check \\\n  -j16\n# then the PC configure step, not here\n",
    "make -o pc -o pc-san pc-cd\n",
])
def test_pc_step_tokens_passes_a_script_without_a_step_name(script):
    assert pc_step_tokens(script) == []


def test_pc_step_tokens_names_each_step_found():
    assert pc_step_tokens("pc_selftest\n# build_sdl3\n") == ["build_sdl3", "pc_selftest"]


def test_ci_local_names_no_pc_step():
    assert pc_step_tokens((ROOT / "tools/ci_local.sh").read_text()) == []


def test_sdl3_edge_runs_alone_and_only_from_the_pc_graph(tmp_path):
    text, _ = generate(tmp_path)
    flat = unwrap(text)
    assert "pool = console" in text
    assert f"build_sdl3.py --src bin/sdl3-src --build build/pc/sdl3 -j $${{PC_JOBS:-{jobs.PC_JOBS}}}" in unwrap(text)
    sdl_edge = [ln for ln in flat.splitlines() if ln.startswith("build build/pc/sdl3/install/lib/libSDL3.a")][0]
    assert ": sdl3 bin/.sdl3-src.sha256" in sdl_edge
    # nothing of the matching build knows about it (the plan: no pc* step from make, make check, make tools or ci_local.sh)
    for name in ("configure.py", "tools/ci_local.sh", "tools/fetch.py"):
        assert pc_step_tokens((ROOT / name).read_text()) == [], name
    mk = (ROOT / "Makefile").read_text()
    for target in ("all", "configure", "disc", "check", "tools", "extract", "smoke"):
        m = re.search(rf"^{target}:(.*)$", mk, re.M)
        assert m and not re.search(r"\bpc", m[1]), target
        body = re.search(rf"^{target}:.*\n((?:\t.*\n)*)", mk, re.M)[1]
        if target == "check":
            # the one named exception (m7-renamelint1fix, m7-gatefix155): `make check` runs the functest name lint, which
            # reads tools/pc/configure_pc.py and src/pc/functest/ as text and builds or runs nothing of the PC side
            # m7-orchharden1 (gatefix155 review #2): the whole recipe line, tab and continuation included, exactly once (a prefix
            # such as `: ` would skip the lint inside another line), and only that line is removed before the scan
            body = without_lint_line(body)
        assert "pc/" not in body and "pc_" not in body, target


LINT_LINE = "\t$(PYTHON) tools/pc/functest_names.py || rc=1; \\\n"


def without_lint_line(body):
    """`make check`'s recipe body minus its one functest name lint line, matched whole (tab and continuation included)."""
    lines = body.splitlines(keepends=True)
    assert lines.count(LINT_LINE) == 1, "make check: the functest name lint line changed"
    return "".join(ln for ln in lines if ln != LINT_LINE)


@pytest.mark.parametrize("line", [
    "\t: $(PYTHON) tools/pc/functest_names.py || rc=1; \\\n",      # the review's probe: the shell skips the lint
    "\techo x; $(PYTHON) tools/pc/functest_names.py || rc=1; \\\n",
    "\t$(PYTHON) tools/pc/functest_names.py || rc=1; build/pc/pc_x; \\\n",
    "\t$(PYTHON) tools/pc/functest_names.py || rc=1;\n",
])
def test_the_make_check_lint_exception_is_the_whole_recipe_line(line):
    """m7-orchharden1 (gatefix155 review #2): any other line holding the lint command is no exception: refused, or `pc/` left in."""
    body = "\trc=0; \\\n" + line + "\texit $$rc\n"
    try:
        rest = without_lint_line(body)
    except AssertionError:
        return
    assert "pc/" in rest or "pc_" in rest
    assert without_lint_line("\trc=0; \\\n" + LINT_LINE + "\texit $$rc\n") == "\trc=0; \\\n\texit $$rc\n"


def test_a_different_build_dir_moves_everything(tmp_path):
    text, outputs = generate(tmp_path, build="build/pc-asan")
    assert all(o.startswith("build/pc-asan/") for o in outputs)
    assert "build/pc/" not in text


@pytest.mark.parametrize("sanitize", [False, True])
def test_chdr_rule_restates_unchanged_archives(tmp_path, sanitize):
    build = "build/pc-san" if sanitize else "build/pc"
    text, _ = generate(tmp_path, build=build, sanitize=sanitize)
    rule = text.split("\nrule chdr\n", 1)[1].split("\nrule ", 1)[0]
    assert "  restat = 1" in rule.splitlines()


# --- the sanitizer tree (`--sanitize`, `make pc-san`) ------------------------------------------------------------------------

def sanitize_text(tmp_path):
    text, outputs = generate(tmp_path, build="build/pc-san", sanitize=True)
    return unwrap(text), outputs


def test_sanitizer_tree_instruments_every_object_and_link(tmp_path):
    text, _ = sanitize_text(tmp_path)
    flat = text
    for obj in ("src/main/game.o", "src/ovl/st05/text.o", "src/pc/runtime/ps1ram.o", "src/pc/gtetest/gtetest.o",
                "src/pc/padinput/padinput.o", "src/pc/santest/santest.o"):
        i = flat.index(f"build build/pc-san/obj/{obj}:")
        cflags = flat[i:].split("cflags = ", 1)[1].split("\n", 1)[0]
        for f in ("-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-fno-omit-frame-pointer", "-U_FORTIFY_SOURCE"):
            assert f in cflags.split(), (obj, f)
        assert "-fsanitize=alignment" not in cflags and "-fno-sanitize=alignment" not in cflags    # alignment stays checked
    for rule in ("link", "linkrt", "linksyms", "linksdl"):
        cmd = re.search(rf"^rule {rule}\n  command = (.*)$", text, re.M)[1]
        assert "-fsanitize=address,undefined -fno-sanitize-recover=undefined" in cmd, rule
        assert "-U_FORTIFY_SOURCE" not in cmd, rule


def test_sanitizer_tree_common_symbols_only_for_the_game(tmp_path):
    # ASan skips a common symbol: the runtime's and the programs' globals must not be common, the game's keep the PS1 model
    text, _ = sanitize_text(tmp_path)
    def cflags(obj):
        i = text.index(f"build build/pc-san/obj/{obj}:")
        return text[i:].split("cflags = ", 1)[1].split("\n", 1)[0].split()
    assert "-fcommon" in cflags("src/main/game.o") and "-fno-common" not in cflags("src/main/game.o")
    for obj in ("src/pc/runtime/ps1ram.o", "src/pc/cdtest/cdtest.o", "src/pc/santest/santest.o"):
        assert "-fno-common" in cflags(obj) and "-fcommon" not in cflags(obj)[cflags(obj).index("-fno-common"):], obj
    normal, _ = generate(tmp_path / "n")
    assert "-fno-common" not in normal and "-fsanitize" not in normal and "-U_FORTIFY_SOURCE" not in normal


def test_sanitizer_tree_shares_the_sdl3_install_and_moves_the_rest(tmp_path):
    text, outputs = sanitize_text(tmp_path)
    own = [o for o in outputs if not o.startswith("build/pc/sdl3/")]
    assert own and all(o.startswith("build/pc-san/") for o in own)
    assert f"build_sdl3.py --src bin/sdl3-src --build build/pc/sdl3 -j $${{PC_JOBS:-{jobs.PC_JOBS}}}" in unwrap(text)
    assert "-Ibuild/pc/sdl3/install/include" in unwrap(text) and "build/pc-san/sdl3" not in text
    assert "PKG_CONFIG_PATH=build/pc/sdl3/install/lib/pkgconfig" in unwrap(text)
    assert "build/pc/obj" not in text and "build/pc/lib" not in text


def test_sanitizer_tree_builds_the_check_programs_and_the_controls_in_pc(tmp_path):
    text, _ = sanitize_text(tmp_path)
    pc = [ln for ln in text.splitlines() if ln.startswith("build pc:")][0]
    for prog in ("pc_selftest", "pc_padinput", "pc_xaplay", "pc_cdcheck", "pc_xacheck", "pc_datacheck", "pc_santest"):
        assert f"build/pc-san/{prog}" in pc, prog
    e = edges(text)
    assert e["build/pc-san/pc_santest"][0] == "linkrt" and e["build/pc-san/pc_santest"][2]["libs"] == "build/pc-san/libpcrt.a"
    # in the normal tree: no controls program at all, and the check programs stay out of `pc`
    normal, outputs = generate(tmp_path / "n")
    assert "pc_santest" not in normal and not any("santest" in o for o in outputs)
    npc = [ln for ln in normal.splitlines() if ln.startswith("build pc:")][0]
    assert "pc_cdcheck" not in npc and "pc_xacheck" not in npc and "pc_datacheck" not in npc


def test_sanitize_cli_defaults_to_its_own_tree(tmp_path, monkeypatch, capsys):
    root = make_tree(tmp_path)
    (root / "build" / "us").mkdir(parents=True)
    (root / "build" / "us" / "main.elf").write_text("")
    monkeypatch.setattr(configure_pc, "ROOT", root)
    monkeypatch.setattr(configure_pc.pc_check, "gcc_flags", lambda r, rel: fake_flags(rel))
    assert configure_pc.main(["--sanitize"]) == 0
    assert (root / "build" / "pc-san" / "build.ninja").is_file() and not (root / "build" / "pc" / "build.ninja").exists()
    assert configure_pc.main([]) == 0
    assert (root / "build" / "pc" / "build.ninja").is_file()
    assert "-fsanitize" not in (root / "build" / "pc" / "build.ninja").read_text()

def test_sound_stub_test_program_links_the_runtime_only(tmp_path):
    text, _ = generate(tmp_path)
    e = edges(text)
    flat = unwrap(text)
    rt = e["build/pc/libpcrt.a"][1]
    assert "obj/src/pc/psyq/libsnd.o" in rt and "obj/src/pc/psyq/libspu.o" in rt and "sndtest" not in rt
    prog = e["build/pc/pc_sndtest"]
    link = [ln for ln in flat.splitlines() if ln.startswith("build build/pc/pc_sndtest:")][0]
    assert prog[0] == "linkrt" and prog[2]["libs"] == "build/pc/libpcrt.a"
    assert "libSDL3" not in link and "libgame.a" not in link and "arena.ld" in link
    assert "build/pc/pc_sndtest" in e["pc"][1].split()


def test_software_spu_test_program_links_the_runtime_only(tmp_path):
    text, _ = generate(tmp_path)
    e = edges(text)
    flat = unwrap(text)
    rt = e["build/pc/libpcrt.a"][1]
    assert "obj/src/pc/spu/adpcm.o" in rt and "obj/src/pc/spu/adsr.o" in rt and "obj/src/pc/spu/voice.o" in rt and "sputest" not in rt
    prog = e["build/pc/pc_sputest"]
    link = [ln for ln in flat.splitlines() if ln.startswith("build build/pc/pc_sputest:")][0]
    assert prog[0] == "linkrt" and prog[2]["libs"] == "build/pc/libpcrt.a"
    assert "libSDL3" not in link and "libgame.a" not in link and "arena.ld" in link
    assert "obj/src/pc/sputest/sputest.o" in link
    assert "build/pc/pc_sputest" in e["pc"][1].split()


def test_without_a_selftest_the_default_is_the_libraries(tmp_path):
    text, _ = generate(tmp_path, [f for f in TREE if "selftest" not in f and "gputest" not in f
                                                  and "gpusoft/" not in f and "gtetest" not in f
                                                  and "cdtest" not in f and "cdcheck" not in f
                                                  and "xatest" not in f and "xacheck" not in f and "xaplay" not in f
                                                  and "padtest" not in f and "padinput" not in f and "datatest" not in f
                                                      and "datacheck" not in f and "santest" not in f and "threadtest" not in f and "sndtest" not in f and "sputest" not in f and "/sdl/" not in f
                                                      and "pc_main" not in f and "frontend" not in f and "videotest" not in f and "functest" not in f and "cardtest" not in f])
    assert "default libs" in text and "pc_selftest" not in text and "pc_gputest" not in text
    assert "pc_gpusoft" not in text and "pc_gtetest" not in text


def test_no_sources_is_a_setup_error(tmp_path):
    (tmp_path / "src" / "logo").mkdir(parents=True)
    (tmp_path / "src" / "logo" / "main.c").write_text("")
    with pytest.raises(configure_pc.SetupError):
        configure_pc.generate(tmp_path, "build/pc", fake_flags, "x.elf", io.StringIO())


def test_unique_keeps_the_first_occurrence():
    assert configure_pc.unique(["-a", "-b", "-a", "-c", "-b"]) == ["-a", "-b", "-c"]


@pytest.mark.skipif(shutil.which("ninja") is None, reason="needs ninja")
def test_ninja_accepts_the_file_and_plans_every_object(tmp_path):
    text, _ = generate(tmp_path)
    marker = tmp_path / "bin" / ".sdl3-src.sha256"
    marker.parent.mkdir(parents=True)
    marker.write_text("x\n")
    (tmp_path / "build" / "us").mkdir(parents=True)
    (tmp_path / "build" / "us" / "main.elf").write_text("")
    (tmp_path / "src" / "pc" / "runtime" / "arena.ld").write_text("")
    (tmp_path / "tools" / "pc").mkdir(parents=True)
    (tmp_path / "tools" / "pc" / "arena_macho.S").write_text("")
    (tmp_path / "build" / "us" / "ovl").mkdir()
    for f in ("st05.elf", "st05.bin"):
        (tmp_path / "build" / "us" / "ovl" / f).write_text("")
    for f in ("gen_syms.py", "build_sdl3.py", "build_libchdr.py", "closure.py", "redux_fncov.py", "ovl_link.py",
              "build_rev.py", "macho_arena.py"):
        (tmp_path / "tools" / "pc" / f).write_text("")
    (tmp_path / "tools" / "progress.py").write_text("")
    (tmp_path / "tools" / "ovl_symbols.py").write_text("")
    (tmp_path / "config").mkdir(exist_ok=True)
    (tmp_path / "config" / "link_aliases.us.txt").write_text("")
    (tmp_path / "objdiff.json").write_text("{}")
    bd = tmp_path / "build" / "pc"
    bd.mkdir(parents=True)
    # Ninja drops the status lines of edges that finish while a console-pool edge (SDL3) runs (1 line in 1.11,
    # 31 in 1.13), so the dry run plans without the pool; the pool itself is checked above.
    (bd / "build.ninja").write_text(text.replace("  pool = console\n", ""))
    r = subprocess.run(["ninja", "-n", "-f", "build/pc/build.ninja"], cwd=tmp_path, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr + r.stdout
    # 71 = 67 + the release pc_game's own 2 objects (m7-relpath1: obj-release/, -DPC_RELEASE), cap_policy.c,
    # motion_pad.c and touch_pad.c
    assert r.stdout.count("CC ") == 71 and "OVL st05" in r.stdout and "CLOSURE" in r.stdout and "LINK build/pc/pc_game" in r.stdout and "LINK build/pc/release/pc_game" in r.stdout and "LINK build/pc/pc_selftest" in r.stdout and "SDL3" in r.stdout
    assert "LINK build/pc/pc_gputest" in r.stdout and "LINK build/pc/pc_gpusoft" in r.stdout
    assert "LINK build/pc/pc_gtetest" in r.stdout


def test_main_needs_a_built_matching_tree(tmp_path, capsys, monkeypatch):
    monkeypatch.setattr(configure_pc, "ROOT", tmp_path)
    assert configure_pc.main(["--elf", "build/us/main.elf"]) == 2
    assert "run `make` first" in capsys.readouterr().err


# --- build_sdl3.py ---------------------------------------------------------------------------------------------------

def test_sdl3_is_configured_static_release_without_tests():
    cmd = build_sdl3.configure_command(Path("bin/sdl3-src"), Path("build/pc/sdl3"), Path("build/pc/sdl3/install"),
                                       platform="linux")
    assert cmd[:6] == ["cmake", "-S", "bin/sdl3-src", "-B", "build/pc/sdl3", "-G"] and cmd[6] == "Ninja"
    assert "--fresh" in cmd  # a stale cache must not outlive an OS upgrade
    for opt in ("-DCMAKE_BUILD_TYPE=Release", "-DSDL_SHARED=OFF", "-DSDL_STATIC=ON", "-DSDL_TESTS=OFF",
                "-DSDL_EXAMPLES=OFF", "-DCMAKE_INSTALL_PREFIX=build/pc/sdl3/install"):
        assert opt in cmd
    assert any(o.startswith("-DCMAKE_IGNORE_PREFIX_PATH=") for o in cmd)


def test_sdl3_headless_is_a_console_build_and_only_on_request(tmp_path, monkeypatch):
    """MML_SDL3_HEADLESS=1 (the farm image has no X11/Wayland headers) adds SDL_UNIX_CONSOLE_BUILD; the default does not."""
    args = (Path("s"), Path("b"), Path("b/install"))
    assert "-DSDL_UNIX_CONSOLE_BUILD=ON" in build_sdl3.configure_command(*args, headless=True, platform="linux")
    assert not any("CONSOLE" in o for o in build_sdl3.configure_command(*args, platform="linux"))
    (tmp_path / "src").mkdir()
    (tmp_path / "src" / "CMakeLists.txt").write_text("")
    monkeypatch.setattr(build_sdl3.shutil, "which", lambda name: f"/usr/bin/{name}")
    monkeypatch.setattr(build_sdl3, "host_platform", lambda: "linux")
    for env, want in (("1", True), ("0", False), (None, False)):
        seen = []
        monkeypatch.setattr(build_sdl3, "run", lambda cmd, log=None: seen.append(cmd) or 1)
        if env is None:
            monkeypatch.delenv(build_sdl3.HEADLESS_ENV, raising=False)
        else:
            monkeypatch.setenv(build_sdl3.HEADLESS_ENV, env)
        build_sdl3.main(["--src", str(tmp_path / "src"), "--build", str(tmp_path / "b")])
        assert seen and ("-DSDL_UNIX_CONSOLE_BUILD=ON" in seen[0]) == want, env


def test_repo_root_option_overrides_the_baked_root(tmp_path):
    """--repo-root (the farm build: the tree the fetched programs run in) replaces the generating tree's root."""
    out = io.StringIO()
    configure_pc.generate(make_tree(tmp_path, TREE), "build/pc", fake_flags, "build/us/main.elf", out, repo_root="/home/x/tree")
    cflags = edges(out.getvalue())["build/pc/obj/src/pc/xacheck/xacheck.o"][2]["cflags"]
    assert '-DPC_REPO_ROOT="/home/x/tree"' in shlex.split(cflags) and str(tmp_path.resolve()) not in cflags


def test_sdl3_build_is_niced_and_capped_at_sixteen_jobs():
    for asked, got in ((1, "1"), (3, "3"), (12, "12"), (16, "16"), (24, "16"), (0, "1")):
        cmd = build_sdl3.build_command(Path("b"), asked)
        assert cmd[:4] == ["nice", "-n", "19", "cmake"] and cmd[-2:] == ["--parallel", got]


def test_sdl3_without_its_source_is_a_setup_error(tmp_path, capsys):
    assert build_sdl3.main(["--src", "no/such/dir", "--build", str(tmp_path / "b")]) == 2
    assert "make tools" in capsys.readouterr().err


def test_the_video_test_and_the_window_layer(tmp_path):
    text, _ = generate(tmp_path)
    e = edges(text)
    # the window is in the SDL3 archive (it needs the headers), the picture code in the runtime archive (it does not)
    assert "obj/src/pc/sdl/video.o" in e["build/pc/libpcsdl.a"][1]
    rt = e["build/pc/libpcrt.a"][1]
    assert all(f"obj/src/pc/gpu/{n}.o" in rt for n in ("display", "png", "framedump")) and "video" not in rt
    assert "-Ibuild/pc/sdl3/install/include" in e["build/pc/obj/src/pc/sdl/video.o"][2]["cflags"].split()
    for n in ("display", "png", "framedump"):
        assert "-Ibuild/pc/sdl3/install/include" not in e[f"build/pc/obj/src/pc/gpu/{n}.o"][2]["cflags"]
    # pc_game's own objects see no SDL3 header: only the window layer does
    assert "-Ibuild/pc/sdl3/install/include" not in e["build/pc/obj/src/pc/game/frontend.o"][2]["cflags"]
    vt = e["build/pc/pc_videotest"]
    assert vt[0] == "linksdl" and vt[2]["libs"] == "build/pc/libpcsdl.a build/pc/libpcrt.a"
    assert vt[2]["objs"] == "build/pc/obj/src/pc/videotest/videotest.o"
    cflags = e["build/pc/obj/src/pc/videotest/videotest.o"][2]["cflags"]
    assert "-Ibuild/pc/sdl3/install/include" in cflags.split() and f'-DPC_REPO_ROOT="{tmp_path.resolve()}"' in shlex.split(cflags)
    assert "build/pc/pc_videotest" in e["pc"][1].split()


def test_the_functest_program_links_the_game_without_sdl(tmp_path):
    text, _ = generate(tmp_path)
    e = edges(text)
    ft = e["build/pc/pc_functest"]
    assert ft[0] == "linkfunctest"
    assert ft[2]["libs"] == "build/pc/libpcrt.a build/pc/libgame.a build/pc/libpcovl.a build/pc/libpcstubs.a"
    assert " ".join(o for o in ft[2]["objs"].split() if not o.endswith(".weak.o")) == "build/pc/obj/src/pc/functest/Model_table_entry.o build/pc/obj/src/pc/functest/main.o" and ft[2]["syms"] == "build/pc/syms.ld"
    assert "build/pc/pc_functest" in e["pc"][1].split()
    link = [ln for ln in text.splitlines() if ln.startswith("rule linkfunctest")]
    linkft = unwrap(text).split("rule linkfunctest")[1].split("rule ")[0]
    assert link and "libpcsdl" not in linkft and "pkg-config" not in linkft
    # m7-farmid1fix: the link step writes the build revision beside the binary (pc_functest.rev, functest_farm.py's verdict line)
    assert "&& .venv/bin/python tools/pc/build_rev.py --write $out" in linkft
    assert "-Ibuild/pc/sdl3/install/include" not in e["build/pc/obj/src/pc/functest/main.o"][2]["cflags"]


def test_the_cardtest_program_links_the_runtime_and_the_arena(tmp_path):
    text, _ = generate(tmp_path)
    e = edges(text)
    ct = e["build/pc/pc_cardtest"]
    assert ct[0] == "linkrt" and ct[2]["libs"] == "build/pc/libpcrt.a"
    assert "src/pc/runtime/arena.ld" in ct[1].split() or any(x.endswith("arena.ld") for x in ct[1].split())
    assert ct[2]["objs"] == "build/pc/obj/src/pc/cardtest/cardtest.o"
    assert "build/pc/pc_cardtest" in e["pc"][1].split()
    assert "-Isrc/pc/card" in e["build/pc/obj/src/pc/cardtest/cardtest.o"][2]["cflags"].split()
    assert "build/pc/obj/src/pc/card/mcd.o" in e["build/pc/libpcrt.a"][1].split()
    assert "build/pc/obj/src/pc/card/card_model.o" in e["build/pc/libpcrt.a"][1].split()
    assert "build/pc/obj/src/pc/psyq/libcard.o" in e["build/pc/libpcrt.a"][1].split()
    assert "-Ibuild/pc/sdl3/install/include" not in e["build/pc/obj/src/pc/cardtest/cardtest.o"][2]["cflags"]


@pytest.mark.parametrize("sanitize", [False, True])
def test_snapshot_store_workaround_is_confined_to_fixture_objects(tmp_path, sanitize):
    """Keep the GCC 13 snapshot-store workaround out of game/runtime/double objects."""
    build = "build/pc-san" if sanitize else "build/pc"
    text, _ = generate(tmp_path, build=build, sanitize=sanitize)
    fixture_count = 0
    for rule, source, variables in edges(text).values():
        if rule != "cc":
            continue
        fixture = source.split()[0].startswith("src/pc/functest/")
        assert ("-fno-dse" in variables["cflags"].split()) == fixture, source
        fixture_count += fixture
    assert fixture_count == 2


@pytest.mark.parametrize("sanitize", [False, True])
@pytest.mark.parametrize("rel", list(dict.fromkeys(d[0] for d in configure_pc.FUNCTEST_DOUBLES)))
def test_the_test_double_is_a_functest_only_copy_of_its_unit(tmp_path, sanitize, rel):
    """-fno-inline and the weakened symbol belong to a copy of the unit that FUNCTEST_DOUBLES names, linked into pc_functest only: the game's
    own objects (libgame.a, the overlays' libpcovl.a) keep the flags they had."""
    entries = [(d[1], len(d) > 2) for d in configure_pc.FUNCTEST_DOUBLES if d[0] == rel]     # one copy per source, every symbol of its entries weakened
    stem = Path(rel).stem
    b = "build/pc-san" if sanitize else "build/pc"
    text, _ = generate(tmp_path, [*TREE, rel], build=b, sanitize=sanitize)
    e = edges(text)
    normal = e[f"{b}/obj/{rel[:-2]}.o"]
    assert "-fno-inline" not in normal[2]["cflags"].split()                      # the game object: unchanged flags
    for out, (rule, _inputs, variables) in e.items():
        if rule == "cc" and not (out.startswith(f"{b}/functest/") and out.endswith(".dbl.o")):      # the functest-only copies of the other doubled units (and st05's) have it too
            assert "-fno-inline" not in variables["cflags"].split(), out          # no other object has it (the overlays' included)
    dbl = e[f"{b}/functest/{stem}.dbl.o"]
    assert dbl[0] == "cc" and dbl[1].split()[0] == rel and "-fno-inline" in dbl[2]["cflags"].split()
    own = [f for f in dbl[2]["cflags"].split() if f not in configure_pc.DOUBLE_NOINLINE]      # the copy's whole ordered flag list less the four instrumentation options: nothing else may differ, the unit's own flags and anything after the warnings included
    assert own == normal[2]["cflags"].split() and all(f in dbl[2]["cflags"].split() for f in configure_pc.DOUBLE_NOINLINE)
    weak = e[f"{b}/functest/{stem}.weak.o"]
    assert weak[0] == "weaken" and weak[1].split()[0] == f"{b}/functest/{stem}.dbl.o" and weak[2]["sym"] == " --weaken-symbol=".join(sym for sym, _ in entries)
    aliases = [(sym, f"__real_{sym}" if keep else configure_pc.FUNCTEST_REAL_ALIAS.get(sym)) for sym, keep in entries]   # a double that forwards to the production body keeps it under a second name, added in this edge only
    want = " ".join(f"--add-symbol {a}=.text.{sym}:0,global,function" for sym, a in aliases if a)
    assert weak[2].get("alias") == (want or None)
    ft = e[f"{b}/pc_functest"]
    assert f"{b}/functest/{stem}.weak.o" in ft[2]["objs"].split() and f"{b}/obj/{rel[:-2]}.o" not in ft[2]["objs"].split()
    for prog, (rule, _inputs, variables) in e.items():                           # nothing else links the copy
        if prog != f"{b}/pc_functest" and rule.startswith("link"):
            assert f"{stem}.weak.o" not in variables.get("objs", "")
    assert f"{b}/obj/{rel[:-2]}.o" in e[f"{b}/libgame.a"][1].split()


def _wrap_tree(tmp_path, files):
    for rel, text in files.items():
        (tmp_path / rel).parent.mkdir(parents=True, exist_ok=True)
        (tmp_path / rel).write_text(text)
    return sorted(files)


def test_a_wrapped_overlay_function_that_is_c_and_called_in_its_overlay_fails_the_configure(tmp_path):
    """`ld --wrap` redirects an undefined reference only: ovl_link merges an overlay into one object, so a wrapped C function with a caller in the overlay
    (here in another file of it) runs for real in the functest. m7-swarm6c: st05's func_80105C18 became C and `make pc-test` aborted in ps1_to_host."""
    game = _wrap_tree(tmp_path, {
        "src/ovl/st05/text.c": "void func_80105C18(s32 a) {\n    a = 1;\n}\n",
        "src/ovl/st05/text_8010.c": "void func_80105C18(s32);\nvoid caller(void) {\n    func_80105C18(3);\n}\n",
        "src/main/game_1.c": "void other(void) {\n}\n"})
    msgs = configure_pc.check_wrap_reach(tmp_path, game, wraps=["st05__func_80105C18"], doubles=set())
    assert len(msgs) == 1 and "st05__func_80105C18" in msgs[0] and "FUNCTEST_OVL_DOUBLES" in msgs[0]
    # a FUNCTEST_OVL_DOUBLES entry is handled by the weakened copy, not by a wrap
    assert configure_pc.check_wrap_reach(tmp_path, game, wraps=["st05__func_80105C18"], doubles={"st05__func_80105C18"}) == []


def test_a_wrapped_function_that_is_asm_or_has_no_caller_in_its_overlay_is_fine(tmp_path):
    game = _wrap_tree(tmp_path, {
        "src/ovl/st05/text.c": 'INCLUDE_ASM("asm/us/ovl/st05/nonmatchings/text", func_80105D08);\nvoid func_80105D08(void);\nvoid caller(void) {\n    func_80105D08();\n}\n',
        "src/ovl/st05/text_8010.c": "void Stg_scene_slots_reset(void) {\n}\n"})
    assert configure_pc.check_wrap_reach(tmp_path, game, wraps=["st05__func_80105D08", "st05__Stg_scene_slots_reset"], doubles=set()) == []


@pytest.mark.parametrize("caller", [
    "void caller(void) {\n    return func_80105D08();\n}\n",                      # a call in a return statement is not a prototype
    "int caller(void) { return func_80105D08(); }\n",                               # one-line body, no indentation
    "void caller(void) { func_80105D08(); }\n",
    "void caller(void) {\nif (x) func_80105D08();\n}\n",                          # no indentation, a call after a condition
    "void caller(void) {\nint v = func_80105D08();\n}\n",
    "void caller(void) {\nelse func_80105D08();\n}\n",
])
def test_the_wrap_guard_sees_calls_in_return_statements_and_one_line_bodies(tmp_path, caller):
    """A call is found by its tokens, not by a leading indent: `return func();` is no prototype and `int f(void) { return g(); }` has no indented line."""
    game = _wrap_tree(tmp_path, {
        "src/ovl/st05/text.c": "void func_80105D08(void) {\n}\n",
        "src/ovl/st05/text_8010.c": "void func_80105D08(void);\n" + caller})
    msgs = configure_pc.check_wrap_reach(tmp_path, game, wraps=["st05__func_80105D08"], doubles=set())
    assert len(msgs) == 1 and "st05__func_80105D08" in msgs[0]


@pytest.mark.parametrize("other", [
    "void func_80105D08(void);\n",
    "extern int func_80105D08(void);\n",
    "static void func_80105D08(s32 a, s32 b);\n#define X 1\n",
    "#include \"x.h\"\nvoid func_80105D08(void);\nvoid f(void) { }\n",
    "void f(void) {\n    void func_80105D08(void);\n}\n",
    "/* func_80105D08(); */\n// return func_80105D08();\nvoid g(void);\n",
])
def test_the_wrap_guard_ignores_prototypes_and_comments(tmp_path, other):
    game = _wrap_tree(tmp_path, {
        "src/ovl/st05/text.c": "void func_80105D08(void) {\n}\n",
        "src/ovl/st05/text_8010.c": other})
    assert configure_pc.check_wrap_reach(tmp_path, game, wraps=["st05__func_80105D08"], doubles=set()) == []


@pytest.mark.parametrize("other", [
    'char *example = "func_80105D08();";\n',
    'char *example = "say \\"func_80105D08(1)\\" twice";\n',
    "int c = '\\''; char *s = \"func_80105D08();\";\n",
    'void f(void) { puts("// not a comment: func_80105D08();"); }\n',
    "/* it's func_80105D08(); */\nchar *s = \"x\";\n",
])
def test_the_wrap_guard_ignores_string_and_character_literals(tmp_path, other):
    """Text in quotes is no call: a diagnostic or an example string must not block the configure."""
    game = _wrap_tree(tmp_path, {
        "src/ovl/st05/text.c": "int func_80105D08(void) { return 1; }\n",
        "src/ovl/st05/text_8010.c": other})
    assert configure_pc.check_wrap_reach(tmp_path, game, wraps=["st05__func_80105D08"], doubles=set()) == []


def test_the_wrap_guard_still_sees_a_call_after_a_string_literal(tmp_path):
    game = _wrap_tree(tmp_path, {
        "src/ovl/st05/text.c": "int func_80105D08(void) { return 1; }\n",
        "src/ovl/st05/text_8010.c": 'void caller(void) { puts("a // b"); func_80105D08(); }\n'})
    assert len(configure_pc.check_wrap_reach(tmp_path, game, wraps=["st05__func_80105D08"], doubles=set())) == 1


def test_a_wrapped_main_function_is_flagged_only_when_every_caller_is_in_its_own_unit(tmp_path):
    game = _wrap_tree(tmp_path, {
        "src/main/game_1.c": "void func_80042238(void) {\n}\nvoid user(void) {\n    func_80042238();\n}\n",
        "src/main/game_2.c": "void other(void) {\n}\n"})
    assert len(configure_pc.check_wrap_reach(tmp_path, game, wraps=["func_80042238"], doubles=set())) == 1
    game2 = _wrap_tree(tmp_path, {"src/ovl/st05/text.c": "void func_80042238(void);\nvoid caller(void) {\n    func_80042238();\n}\n"})
    assert configure_pc.check_wrap_reach(tmp_path, game + game2, wraps=["func_80042238"], doubles=set()) == []


def test_the_real_wrap_lists_are_reachable():
    """The shipped lists against the shipped sources (what `make pc` checks at configure time)."""
    game, *_ = configure_pc.pc_sources(ROOT)
    assert configure_pc.check_wrap_reach(ROOT, game) == []


def test_callmap_tree_only_instruments_main_and_links_the_hooks(tmp_path):
    # m7-callmap1: src/pc/callmap/ is in no source list; --callmap adds it to pc_game and the hook flags to main's game objects alone
    files = TREE + ["src/pc/callmap/callmap.c"]
    assert not any("callmap" in rel for group in configure_pc.pc_sources(make_tree(tmp_path / "a", files)) for rel in group)
    normal = edges(generate(tmp_path / "b", files)[0])
    assert not any("callmap" in k or "-finstrument-functions" in v[2].get("cflags", "") for k, v in normal.items())
    e = edges(generate(tmp_path / "c", files, build="build/pc-callmap", callmap=True)[0])
    assert "-finstrument-functions" in e["build/pc-callmap/obj/src/main/game.o"][2]["cflags"]
    assert "-finstrument-functions" not in e["build/pc-callmap/obj/src/ovl/st05/text.o"][2]["cflags"]
    assert "-finstrument-functions" not in e["build/pc-callmap/obj/src/pc/callmap/callmap.o"][2]["cflags"]
    assert "build/pc-callmap/obj/src/pc/callmap/callmap.o" in e["build/pc-callmap/pc_game"][2]["objs"]


# --- m7-harden5 r1 row 3: every command matched as one string reads the ninja file through unwrap() ------------------------

def test_unwrap_joins_a_wrapped_rule_and_keeps_an_escaped_dollar():
    out = io.StringIO()
    w = configure_pc.ninja_syntax.Writer(out, width=30)
    w.rule("linkx", "gcc -m64 -no-pie -o $out $objs $libs -T src/pc/runtime/arena.ld -lm && echo $$HOME")
    w.build("build/pc/a_long_program_name", "linkx", ["build/pc/obj/one.o", "build/pc/obj/two.o"], variables={"objs": "a.o b.o c.o d.o e.o"})
    text = out.getvalue()
    assert "$\n      " in text and "$\n    " in text                        # both indents of a continuation occur
    flat = unwrap(text)
    assert "  command = gcc -m64 -no-pie -o $out $objs $libs -T src/pc/runtime/arena.ld -lm && echo $$HOME\n" in flat
    assert "build build/pc/a_long_program_name: linkx build/pc/obj/one.o build/pc/obj/two.o\n" in flat
    assert unwrap("a $$\nb\n") == "a $$\nb\n" and unwrap("a $$ $\n    b\n") == "a $$ b\n"


def test_a_narrow_ninja_file_reads_the_same_as_a_wide_one(tmp_path, monkeypatch):
    """Wrapping only splits lines at spaces: through unwrap() the whole PC ninja file is the same at width 40 as at 120, so no
    command or edge assertion depends on where ninja_syntax breaks a line."""
    wide, _ = generate(tmp_path)                 # one tree path for both: the repository root is in a define
    real = configure_pc.ninja_syntax.Writer
    monkeypatch.setattr(configure_pc.ninja_syntax, "Writer", lambda out, width=78: real(out, width=40))
    narrow, _ = generate(tmp_path)
    def body(t):            # comments wrap as comments, with no `$`: left out
        return [ln for ln in unwrap(t).splitlines() if not ln.startswith("#")]
    assert narrow != wide and body(narrow) == body(wide)


@pytest.mark.parametrize("sanitize", [False, True])
def test_functest_revision_refreshes_after_head_moves(tmp_path, monkeypatch, sanitize):
    """Exercise the generated link/state rules with a tiny invented C program, without game inputs or the farm."""
    import os
    import build_rev

    monkeypatch.delenv(build_rev.ENV, raising=False)
    build = "build/pc-san" if sanitize else "build/pc"
    text, _ = generate(tmp_path, build=build, sanitize=sanitize)
    parsed = edges(text)
    binary = f"{build}/pc_functest"
    # Keep the production link command's stamp suffix; substitute only its expensive game link.
    rules = unwrap(text).splitlines()
    link = next(line.strip().removeprefix("command = ") for i, line in enumerate(rules)
                if i and rules[i - 1] == "rule linkfunctest")
    link = "gcc main.c -o $out && " + link.split(" && ", 1)[1]
    graph = f"rule linkfunctest\n  command = {link}\n"
    state = f"{build}/functest-build-state"
    if state in parsed:
        assert parsed[state][0] == "buildstate"
        assert f"{build}/force-build-state" in parsed[state][1].split()
        assert parsed[f"{build}/force-build-state"][0] == "phony"
        state_command = next(line.strip().removeprefix("command = ") for i, line in enumerate(rules)
                             if i and rules[i - 1] == "rule buildstate")
        state_rule = unwrap(text).split("rule buildstate\n", 1)[1].split("rule ", 1)[0]
        assert "restat = 1" in state_rule
        graph += f"rule buildstate\n  command = {state_command}\n  restat = 1\n"
        graph += f"build {build}/force-build-state: phony\n"
        graph += f"build {state}: buildstate {build}/force-build-state | tools/pc/build_rev.py\n"
    # Use the real generated dependency: before the fix the state edge/input is absent.
    implicit = [p for p in parsed[binary][1].split() if p in (state, "tools/pc/build_rev.py")]
    graph += f"build {binary}: linkfunctest main.c | {' '.join(implicit)}\n"
    (tmp_path / build).mkdir(parents=True, exist_ok=True)
    (tmp_path / "build.ninja").write_text(graph)
    (tmp_path / "tools/pc").mkdir(parents=True)
    shutil.copy(ROOT / "tools/pc/build_rev.py", tmp_path / "tools/pc/build_rev.py")
    (tmp_path / ".venv/bin").mkdir(parents=True)
    (tmp_path / ".venv/bin/python").symlink_to(sys.executable)
    (tmp_path / "main.c").write_text("int main(void) { return 0; }\n")
    (tmp_path / ".gitignore").write_text("build/\n.venv/\n.ninja*\n")
    env = {**os.environ, "GIT_AUTHOR_NAME": "Test", "GIT_COMMITTER_NAME": "Test",
           "GIT_AUTHOR_EMAIL": "test@example.invalid", "GIT_COMMITTER_EMAIL": "test@example.invalid"}

    def run(*args):
        r = subprocess.run(args, cwd=tmp_path, env=env, text=True, capture_output=True, timeout=30)
        assert r.returncode == 0, r.stdout + r.stderr
        return r.stdout.strip()

    run("git", "init", "-q")
    run("git", "add", ".")
    run("git", "commit", "-qm", "initial synthetic inputs")
    first = run("git", "rev-parse", "HEAD")
    run("ninja", binary)
    assert build_rev.read(tmp_path / binary) == first[:12]
    stamp = build_rev.sidecar(tmp_path / binary)
    before = stamp.stat().st_mtime_ns
    run("ninja", binary)
    assert stamp.stat().st_mtime_ns == before  # restat prevents gratuitous links
    run("git", "commit", "--allow-empty", "-qm", "HEAD moved")
    second = run("git", "rev-parse", "HEAD")
    run("ninja", binary)
    assert build_rev.read(tmp_path / binary) == second[:12]
    # An unrelated untracked file changes dirty state without recompiling the C input.
    (tmp_path / "untracked-note").write_text("synthetic dirty-state control\n")
    run("ninja", binary)
    assert build_rev.read(tmp_path / binary) == second[:12] + "+dirty"
    (tmp_path / "untracked-note").unlink()
    run("ninja", binary)
    assert build_rev.read(tmp_path / binary) == second[:12]
    (tmp_path / "main.c").write_text("int main(void) { return 1; }\n")
    run("ninja", binary)
    assert build_rev.read(tmp_path / binary) == second[:12] + "+dirty"
    # A dirty-to-clean transition must also refresh an otherwise unchanged link.
    run("git", "add", "main.c")
    run("git", "commit", "-qm", "changed synthetic input")
    third = run("git", "rev-parse", "HEAD")
    run("ninja", binary)
    assert build_rev.read(tmp_path / binary) == third[:12]


def test_functest_build_state_uses_snapshot_provenance_and_preserves_mtime(tmp_path, monkeypatch):
    import build_rev

    path = tmp_path / "state"
    monkeypatch.setenv(build_rev.ENV, "a" * 40)
    assert build_rev.main(["--state", str(path)]) == 0
    assert path.read_text() == "a" * 40 + "\n"
    before = path.stat().st_mtime_ns
    build_rev.main(["--state", str(path)])
    assert path.stat().st_mtime_ns == before
    monkeypatch.setenv(build_rev.ENV, "b" * 40 + "+dirty")
    build_rev.main(["--state", str(path)])
    assert path.read_text() == "b" * 40 + "+dirty\n"
    monkeypatch.setenv(build_rev.ENV, "none")
    build_rev.main(["--state", str(path)])
    assert path.read_text() == "none\n"


def test_build_state_mid_write_failure_preserves_old_state(tmp_path, monkeypatch):
    import build_rev

    path = tmp_path / "state"
    old = "a" * 40 + "\n"
    path.write_text(old)
    monkeypatch.setenv(build_rev.ENV, "b" * 40)

    def interrupted_write(target, text, *args, **kwargs):
        with target.open("w") as stream:
            stream.write(text[:7])
        raise OSError("synthetic mid-write failure")

    monkeypatch.setattr(Path, "write_text", interrupted_write)
    with pytest.raises(OSError, match="synthetic mid-write failure"):
        build_rev.write_state(path)
    assert path.read_text() == old
    assert not (tmp_path / "state.tmp").exists()


@pytest.mark.parametrize("present", [True, False])
def test_pc_submodules_in_a_portable_code_job_need_only_their_files(tmp_path, monkeypatch, present):
    """m7-sanbuildfarm1fix1: in a portable code job the entry has checked each re-created submodule's tree id against the pin,
    and `git submodule status` cannot read those unregistered repositories: only the files are required."""
    (tmp_path / ".git").mkdir()
    if present:
        (tmp_path / "tools/libchdr").mkdir(parents=True)
        (tmp_path / "tools/libchdr/CMakeLists.txt").write_text("invented")
    monkeypatch.setenv("MML_PORTABLE_CODE", "1")
    monkeypatch.setattr(configure_pc.subprocess, "run", lambda *a, **k: pytest.fail("asked git submodule status"))
    if present:
        configure_pc.check_pc_submodules(tmp_path, callmap=True)
    else:
        with pytest.raises(configure_pc.SetupError, match="tools/libchdr"):
            configure_pc.check_pc_submodules(tmp_path, callmap=True)
    monkeypatch.delenv("MML_PORTABLE_CODE")
    def no_pins(args, **kw):
        raise subprocess.CalledProcessError(128, args)  # an unregistered submodule: git cannot read its pin
    monkeypatch.setattr(configure_pc.subprocess, "run", no_pins)
    with pytest.raises(configure_pc.SetupError, match="cannot read PC submodule pins"):
        configure_pc.check_pc_submodules(tmp_path, callmap=True)  # outside a portable job: the git check as before

# --- Darwin host branch (issue #2) -------------------------------------------------------------------------------------

def darwin_text(tmp_path, **kw):
    return unwrap(generate(tmp_path, platform="darwin", **kw)[0])


def test_host_platform_detects_darwin(monkeypatch):
    monkeypatch.setattr(sys, "platform", "darwin")
    assert configure_pc.host_platform() == "darwin"
    monkeypatch.setattr(sys, "platform", "linux")
    assert configure_pc.host_platform() == "linux"


def test_host_compilers_pick_clang_and_honor_cc_cxx_on_darwin(monkeypatch):
    assert configure_pc.host_c_compiler(platform="linux", env={"CC": "other"}) == "gcc"
    assert configure_pc.host_cxx_compiler(platform="linux", env={"CXX": "other"}) == "g++"
    monkeypatch.setattr(configure_pc.shutil, "which", lambda name: "/usr/bin/clang" if name == "clang" else None)
    assert configure_pc.host_c_compiler(platform="darwin", env={}) == "clang"
    monkeypatch.setattr(configure_pc.shutil, "which", lambda name: "/usr/bin/cc" if name == "cc" else None)
    assert configure_pc.host_c_compiler(platform="darwin", env={}) == "cc"
    monkeypatch.setattr(configure_pc.shutil, "which", lambda name: "/usr/bin/clang++" if name == "clang++" else None)
    assert configure_pc.host_cxx_compiler(platform="darwin", env={}) == "clang++"
    assert configure_pc.host_c_compiler(platform="darwin", env={"CC": "/opt/tools/clang-21"}) == "/opt/tools/clang-21"
    assert configure_pc.host_cxx_compiler(platform="darwin", env={"CXX": "  ", "CC": ""}) in ("clang++", "c++")


def test_darwin_generation_uses_clang_and_macho_flags(tmp_path):
    text = darwin_text(tmp_path)
    e = edges(text)
    fl = e["build/pc/obj/src/main/game.o"][2]["cflags"].split()
    assert "-std=gnu17" in fl and "-O2" in fl and "-g" in fl and "-DVERSION_PC" in fl and "-fcommon" in fl
    for flag in ("-m64", "-fno-pie", "-no-pie", "-fno-ipa-ra", "-fno-ipa-cp", "-fno-ipa-icf"):
        assert flag not in fl and flag not in text
    assert e["build/pc/obj/src/pc/runtime/ps1ram.o"][2]["cflags"].split()[0] == "-std=gnu17"
    assert e["build/pc/obj/src/pc/runtime/ps1ram.o"][2]["cflags"].split().count("-Werror") == 1
    # every link rule uses Mach-O options or no linker script, never GNU ld's
    for bad in ("--gc-sections", "--start-group", "--end-group", "--strip-debug", "-static-libstdc++",
                "-static-libgcc", "-T src/pc/runtime/arena.ld", "objcopy", "--wrap="):
        assert bad not in text, bad
    assert "-Wl,-dead_strip" in text and "-Wl,-S" in text
    assert "clang $cflags" in text and "clang++ $cxxflags" in text
    assert "clang++ -Wl,-U,_Sound_queue_command" in text
    # the archives are still built; no GNU linker script / symbol file is an input on Darwin
    libs = [ln for ln in text.splitlines() if ln.startswith("build libs:")][0]
    assert "libgame.a" in libs and "libpcrt.a" in libs and "syms.ld" not in libs
    for name in ("build/pc/pc_game", "build/pc/pc_selftest", "build/pc/pc_gputest"):
        assert "arena.ld" not in e[name][1] and "syms.ld" not in e[name][1], name
    # launcher link uses clang++/system libc++ (no GNU static runtime)
    launcher = text.split("rule launcher_link\n")[1].split("\nrule ", 1)[0]
    assert "clang++" in launcher and "static-libstdc++" not in launcher and "static-libgcc" not in launcher


def test_darwin_honors_cc_and_cxx_environment(tmp_path, monkeypatch):
    monkeypatch.setenv("CC", "/opt/tools/clang-21")
    monkeypatch.setenv("CXX", "/opt/tools/clang++-21")
    text, _ = generate(tmp_path, platform="darwin")
    assert "command = /opt/tools/clang-21 $cflags" in text
    assert "command = /opt/tools/clang++-21 $cxxflags" in text


def test_darwin_skips_linux_only_targets(tmp_path):
    text, _ = generate(tmp_path, [*TREE, "src/pc/launcher/launcher.cpp"], platform="darwin")
    text = unwrap(text)
    e = edges(text)
    assert "pc_desktop_entry" not in text and "/desktop/applications/" not in text
    assert e["build/pc/pc_launcher_demo"][0] == "launcher_link"
    assert "build/pc/desktop/applications/org.mml1.MegaManLegends.desktop" not in e
    # pc_functest and its GNU-only weaken/wrap steps are omitted
    assert "pc_functest" not in text and "functest/Model_table_entry.o" not in e and "linkfunctest" not in text
    assert "build/pc/pc_functest" not in e and "weaken" not in text
    pc = [ln for ln in text.splitlines() if ln.startswith("build pc:")][0]
    assert "pc_game" in pc and "pc_selftest" in pc and "pc_functest" not in pc and "desktop" not in pc


def test_darwin_sanitizer_tree_uses_darwin_flags_and_no_functest(tmp_path):
    text = darwin_text(tmp_path, build="build/pc-san", sanitize=True)
    e = edges(text)
    fl = e["build/pc-san/obj/src/main/game.o"][2]["cflags"].split()
    assert "-fsanitize=address,undefined" in fl
    assert "-m64" not in fl and "-fno-pie" not in fl
    assert "build/pc-san/pc_functest" not in e and "build/pc-san/pc_santest" in e
    assert "-Wl,-dead_strip" in text and "--gc-sections" not in text


def test_darwin_platform_option_and_report_root(tmp_path, monkeypatch, capsys):
    root = make_tree(tmp_path)
    (root / "build" / "us").mkdir(parents=True)
    (root / "build" / "us" / "main.elf").write_text("")
    monkeypatch.setattr(configure_pc, "ROOT", root)
    monkeypatch.setattr(configure_pc.pc_check, "gcc_flags", lambda r, rel: fake_flags(rel))
    assert configure_pc.main(["--platform", "darwin", "--repo-root", "/home/x/tree"]) == 0
    text = (root / "build" / "pc" / "build.ninja").read_text()
    assert "clang $cflags" in text and "--gc-sections" not in text
    assert '-DPC_REPO_ROOT="/home/x/tree"' in text
    assert configure_pc.main(["--platform", "linux", "--build-dir", "build/pc-linux"]) == 0
    linux = (root / "build" / "pc-linux" / "build.ninja").read_text()
    assert "gcc $cflags" in linux and "-m64 -no-pie" in linux and "-Wl,--gc-sections" in linux


@pytest.mark.skipif(shutil.which("ninja") is None, reason="needs ninja")
def test_darwin_ninja_accepts_the_file_and_plans_the_archives(tmp_path):
    text, _ = generate(tmp_path, platform="darwin")
    marker = tmp_path / "bin" / ".sdl3-src.sha256"
    marker.parent.mkdir(parents=True)
    marker.write_text("x\n")
    (tmp_path / "build" / "us").mkdir(parents=True)
    (tmp_path / "build" / "us" / "main.elf").write_text("")
    (tmp_path / "src" / "pc" / "runtime" / "arena.ld").write_text("")
    (tmp_path / "tools" / "pc").mkdir(parents=True)
    (tmp_path / "tools" / "pc" / "arena_macho.S").write_text("")
    (tmp_path / "build" / "us" / "ovl").mkdir()
    for f in ("st05.elf", "st05.bin"):
        (tmp_path / "build" / "us" / "ovl" / f).write_text("")
    for f in ("gen_syms.py", "build_sdl3.py", "build_libchdr.py", "closure.py", "redux_fncov.py", "ovl_link.py",
              "build_rev.py", "macho_arena.py"):
        (tmp_path / "tools" / "pc" / f).write_text("")
    (tmp_path / "tools" / "progress.py").write_text("")
    (tmp_path / "tools" / "ovl_symbols.py").write_text("")
    (tmp_path / "config").mkdir(exist_ok=True)
    (tmp_path / "config" / "link_aliases.us.txt").write_text("")
    (tmp_path / "objdiff.json").write_text("{}")
    bd = tmp_path / "build" / "pc"
    bd.mkdir(parents=True)
    (bd / "build.ninja").write_text(text.replace("  pool = console\n", ""))
    r = subprocess.run(["ninja", "-n", "-f", "build/pc/build.ninja", "pc"], cwd=tmp_path, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr + r.stdout
    assert "LINK build/pc/pc_game" in r.stdout and "LINK build/pc/pc_selftest" in r.stdout
    assert "GEN build/pc/syms.s" in r.stdout and "AS tools/pc/arena_macho.S" in r.stdout and "AS build/pc/syms.s" in r.stdout
    assert "pc_functest" not in r.stdout and "DESKTOP" not in r.stdout and "syms.ld" not in r.stdout
    r = subprocess.run(["ninja", "-n", "-f", "build/pc/build.ninja", "libs"], cwd=tmp_path, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr + r.stdout
    assert "AR build/pc/libgame.a" in r.stdout and "AR build/pc/libpcrt.a" in r.stdout and "syms.ld" not in r.stdout
    assert "AS tools/pc/arena_macho.S" in r.stdout and "AS build/pc/syms.s" in r.stdout


def test_darwin_arena_provider_and_macho_symbols_are_wired(tmp_path):
    text = darwin_text(tmp_path)
    flat = unwrap(text)
    e = edges(text)
    # the standalone arena provider object and the generated/assembled data symbols
    assert e["build/pc/arena_macho.o"][0] == "asm"
    assert e["build/pc/arena_macho.o"][1].split() == ["tools/pc/arena_macho.S"]
    assert e["build/pc/syms.s"][0] == "gensyms"
    assert e["build/pc/syms.o"][0] == "asm" and e["build/pc/syms.o"][1].split(" |")[0].split() == ["build/pc/syms.s"]
    gen_rule = text.split("rule gensyms\n", 1)[1].split("\nrule ", 1)[0]
    assert "--format macho" in gen_rule and "--nm nm" in gen_rule and "gen_syms.py" in gen_rule
    assert "tools/pc/arena_macho.S" in e["build/pc/syms.s"][1]
    # links with data symbols use syms.o (which carries the arena provider); other programs use arena_macho.o.
    # the provider is the first input so Mach-O lays out __ps1ram before __psxprim, and the post-link check runs.
    assert e["build/pc/pc_selftest"][2]["syms"] == "build/pc/syms.o"
    for rule in ("link", "linksyms", "linkgame", "linkpcgame", "linkpcgame_release"):
        cmd = text.split(f"rule {rule}\n", 1)[1].split("\nrule ", 1)[0]
        assert "-o $out $syms $objs" in cmd, rule
        assert "arena_macho.o" not in cmd and "-T " not in cmd, rule
        assert "macho_arena.py $out" in cmd, rule
    for rule in ("linkrt", "linksdl"):
        cmd = text.split(f"rule {rule}\n", 1)[1].split("\nrule ", 1)[0]
        assert "-o $out $arena $objs" in cmd, rule
        assert "-T " not in cmd and "macho_arena.py $out" in cmd, rule
        assert "$syms" not in cmd, rule
    assert "arena = build/pc/arena_macho.o" in flat
    # no PRIM_BUF required: linkrt/linksyms/linkplain still take the provider's empty __psxprim section
    for name in ("pc_gputest", "pc_cdtest", "pc_cardtest"):
        assert "build/pc/arena_macho.o" in e[f"build/pc/{name}"][1]
    plain = text.split("rule linkplain\n", 1)[1].split("\nrule ", 1)[0]
    assert "-o $out $arena $objs" in plain and "macho_arena.py $out" in plain
    launcher = text.split("rule launcher_link\n", 1)[1].split("\nrule ", 1)[0]
    assert "-o $out $arena $in" in launcher and "macho_arena.py $out" in launcher
    libs = [ln for ln in flat.splitlines() if ln.startswith("build libs:")][0]
    assert "build/pc/syms.o" in libs and "build/pc/arena_macho.o" in libs and "syms.ld" not in libs
    # the Linux generator still passes the GNU ld -T script and syms.ld without the Mach-O provider
    ltext, _ = generate(tmp_path / "linux")
    lflat = unwrap(ltext)
    lrule = ltext.split("rule link\n", 1)[1].split("\nrule ", 1)[0]
    assert "-o $out $objs $libs $chdr $syms -T src/pc/runtime/arena.ld" in lrule
    assert "macho_arena.py" not in lflat and "arena_macho.S" not in lflat and "--format macho" not in lflat


# --- Darwin launcher (issue #9) ------------------------------------------------------------------------------------------

LAUNCHER_IMGUI = ("tools/imgui/imgui", "tools/imgui/imgui_draw", "tools/imgui/imgui_tables", "tools/imgui/imgui_widgets",
                  "tools/imgui/backends/imgui_impl_sdl3", "tools/imgui/backends/imgui_impl_sdlrenderer3")
LAUNCHER_TREE = [*TREE, "src/pc/launcher/launcher.cpp", "src/pc/launcher/demo.cpp",
                 "src/pc/launcher/desktop_install.cpp", "src/pc/launcher/desktop_entry.cpp",
                 "src/pc/game/user_config.c", "src/pc/game/user_paths.c", "src/pc/game/settings_registry.c"]


def test_darwin_launcher_builds_imgui_with_clang_and_skips_desktop_install(tmp_path):
    """issue #9: the pinned ImGui core and SDL3/SDL_Renderer3 backends compile as C++17 clang++ objects and link with
    system libc++; Linux-only desktop_install/desktop_entry are not built or linked on Darwin."""
    text = darwin_text(tmp_path, files=LAUNCHER_TREE)
    e = edges(text)
    cxx_rule = text.split("rule cxx\n", 1)[1].split("\nrule ", 1)[0]
    assert "clang++ $cxxflags" in cxx_rule
    for rel in LAUNCHER_IMGUI:
        entry = e[f"build/pc/obj/{rel}.o"]
        assert entry[0] == "cxx" and entry[1].split()[0] == f"{rel}.cpp", rel
        flags = entry[2]["cxxflags"].split()
        for want in ("-std=c++17", "-O2", "-g", "-fdata-sections", "-ffunction-sections",
                     "-Ibuild/pc/sdl3/install/include", "-Itools/imgui", "-Itools/imgui/backends"):
            assert want in flags, (rel, want)
        for bad in ("-m64", "-fno-pie", "-no-pie"):
            assert bad not in flags
    assert e["build/pc/libimgui.a"][0] == "ar"
    assert e["build/pc/libimgui.a"][1].split() == [f"build/pc/obj/{rel}.o" for rel in LAUNCHER_IMGUI]
    launcher_obj = e["build/pc/obj/src/pc/launcher/launcher.o"]
    assert launcher_obj[0] == "cxx" and "-Wall" in launcher_obj[2]["cxxflags"].split() and "-Werror" in launcher_obj[2]["cxxflags"].split()
    assert "-DPC_LAUNCHER_TEST" in e["build/pc/obj/src/pc/launcher/launcher_test.o"][2]["cxxflags"].split()
    assert "build/pc/obj/src/pc/launcher/demo.o" in e
    assert "build/pc/obj/src/pc/launcher/desktop_install.o" not in e
    assert "build/pc/obj/src/pc/launcher/desktop_entry.o" not in e
    assert "pc_desktop_entry" not in text and "/desktop/applications/" not in text

    demo = e["build/pc/pc_launcher_demo"]
    assert demo[0] == "launcher_link"
    inputs = demo[1].split(" |")[0].split()
    assert "build/pc/obj/src/pc/launcher/demo.o" in inputs
    assert "build/pc/obj/src/pc/launcher/launcher_test.o" in inputs
    assert "build/pc/obj/src/pc/launcher/desktop_install.o" not in inputs
    assert "build/pc/arena_macho.o" in demo[1].split()
    assert demo[2]["libs"] == "build/pc/libimgui.a build/pc/libpcsdl.a build/pc/libpcrt.a"
    launcher_rule = text.split("rule launcher_link\n", 1)[1].split("\nrule ", 1)[0]
    assert "clang++" in launcher_rule and "-Wl,-dead_strip" in launcher_rule
    assert "-o $out $arena $in $libs $chdr" in launcher_rule and "pkg-config" in launcher_rule
    assert "--static --libs sdl3" in launcher_rule and "macho_arena.py $out" in launcher_rule
    for bad in ("-static-libstdc++", "-static-libgcc", "--start-group", "--end-group", "syms.ld"):
        assert bad not in launcher_rule, bad

    pcg = e["build/pc/pc_game"]
    pcg_objs = pcg[2]["objs"].split()
    assert "build/pc/obj/src/pc/launcher/launcher.o" in pcg_objs
    assert "build/pc/obj/gen/launcher_banner.o" in pcg_objs
    assert "build/pc/obj/src/pc/launcher/desktop_install.o" not in pcg_objs
    assert "build/pc/libimgui.a" in pcg[2]["libs"].split()
    rel_objs = e["build/pc/release/pc_game"][2]["objs"].split()
    assert "build/pc/obj/src/pc/launcher/launcher.o" in rel_objs
    assert "build/pc/obj/src/pc/launcher/desktop_install.o" not in rel_objs


def test_linux_launcher_keeps_desktop_entry_and_static_cxx_runtime(tmp_path):
    """The Linux build keeps desktop_install/desktop_entry and the static C++ runtime."""
    root = make_tree(tmp_path, LAUNCHER_TREE)
    identity = root / "src/pc/sdl/app_identity.h"
    identity.parent.mkdir(parents=True, exist_ok=True)
    identity.write_text('#define PC_APP_ID "org.mml1.MegaManLegends"\n')
    out = io.StringIO()
    configure_pc.generate(root, "build/pc", fake_flags, "build/us/main.elf", out, platform="linux")
    text = out.getvalue()
    e = edges(text)
    assert "build/pc/obj/src/pc/launcher/desktop_install.o" in e
    assert "build/pc/obj/src/pc/launcher/desktop_entry.o" in e
    assert e["build/pc/pc_desktop_entry"][0] == "launcher_link"
    assert "build/pc/desktop/applications/org.mml1.MegaManLegends.desktop" in e
    demo_inputs = e["build/pc/pc_launcher_demo"][1].split(" |")[0].split()
    assert "build/pc/obj/src/pc/launcher/desktop_install.o" in demo_inputs
    assert "build/pc/obj/src/pc/launcher/desktop_install.o" in e["build/pc/pc_game"][2]["objs"].split()
    assert "build/pc/obj/src/pc/launcher/desktop_install.o" in e["build/pc/release/pc_game"][2]["objs"].split()
    launcher_rule = text.split("rule launcher_link\n", 1)[1].split("\nrule ", 1)[0]
    assert "-static-libstdc++" in launcher_rule and "-static-libgcc" in launcher_rule
    assert "clang++" not in launcher_rule and "clang++" not in text


# --- Darwin Metal presenter (issue #18) -----------------------------------------------------------------------------------

METAL_TREE = [*TREE, "src/pc/gpu/presenter.c", "src/pc/gpu/gpu_front.c",
              "src/pc/gpu/metal/metal_presenter.mm", "src/pc/gpu/metal/metal_gpu.mm",
              "src/pc/gpu/metal/presenter.metal", "src/pc/gpu/metal/upscaler.metal",
              "src/pc/gpu/metal/gpu.metal"]


def _metal_tree(tmp_path, platform):
    root = make_tree(tmp_path, METAL_TREE)
    script = root / "tools/pc/build_metal_shader.py"
    script.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy(ROOT / "tools/pc/build_metal_shader.py", script)
    out = io.StringIO()
    configure_pc.generate(root, "build/pc", fake_flags, "build/us/main.elf", out, platform=platform)
    return unwrap(out.getvalue()), edges(out.getvalue())


def test_darwin_metal_presenter_objcxx_shader_and_weak_framework_wiring(tmp_path):
    text, e = _metal_tree(tmp_path, "darwin")
    obj = e["build/pc/obj/src/pc/gpu/metal/metal_presenter.o"]
    assert obj[0] == "objcxx" and obj[1].split()[0] == "src/pc/gpu/metal/metal_presenter.mm"
    flags = obj[2]["objcxxflags"].split()
    for want in ("-std=gnu++17", "-Ibuild/pc/sdl3/install/include", "-mmacosx-version-min=11.0", "-Wall", "-Werror"):
        assert want in flags, want
    assert "-std=gnu17" not in flags and "-m64" not in flags
    objcxx_rule = text.split("rule objcxx\n", 1)[1].split("\nrule ", 1)[0]
    assert "clang++ $objcxxflags" in objcxx_rule and "-MMD" in objcxx_rule
    # .m (Objective-C) rule exists for future C-only Metal helpers, using clang.
    assert "rule objc\n" in text and "clang $objcflags" in text.split("rule objc\n", 1)[1].split("\nrule ", 1)[0]
    # The presenter object is in libpcsdl (with the SDL window) so runtime-only programs stay SDL/Metal-free.
    pcsdl = e["build/pc/libpcsdl.a"]
    assert pcsdl[0] == "ar"
    assert "build/pc/obj/src/pc/gpu/metal/metal_presenter.o" in pcsdl[1].split()
    assert "build/pc/obj/src/pc/gpu/metal/metal_gpu.o" in pcsdl[1].split()
    metal_gpu_obj = e["build/pc/obj/src/pc/gpu/metal/metal_gpu.o"]
    assert metal_gpu_obj[0] == "objcxx" and metal_gpu_obj[1].split()[0] == "src/pc/gpu/metal/metal_gpu.mm"
    assert "build/pc/obj/src/pc/gpu/presenter.o" in e["build/pc/libpcrt.a"][1].split()
    assert "build/pc/obj/src/pc/gpu/gpu_front.o" in e["build/pc/libpcrt.a"][1].split()
    # Shader precompile rule and default target + pc_game dependency.
    shader = e["build/pc/presenter.metallib"]
    assert shader[0] == "metallib" and shader[1].split()[0] == "src/pc/gpu/metal/presenter.metal"
    assert "tools/pc/build_metal_shader.py" in shader[1]
    metal_rule = text.split("rule metallib\n", 1)[1].split("\nrule ", 1)[0]
    assert "build_metal_shader.py $in $out" in metal_rule
    assert "build/pc/presenter.metallib" in e["pc"][1]
    assert "build/pc/presenter.metallib" in e["build/pc/pc_game"][1]
    # Issue #19: the FSR 1 upscaler shader has its own metallib edge and is a pc_game dependency too.
    ushader = e["build/pc/upscaler.metallib"]
    assert ushader[0] == "metallib" and ushader[1].split()[0] == "src/pc/gpu/metal/upscaler.metal"
    assert "tools/pc/build_metal_shader.py" in ushader[1]
    assert "build/pc/upscaler.metallib" in e["pc"][1]
    assert "build/pc/upscaler.metallib" in e["build/pc/pc_game"][1]
    assert "build/pc/upscaler.metallib" in e["build/pc/release/pc_game"][1]
    # Issue #20: the R1 GPU renderer shader is precompiled to gpu.metallib and linked into the game dependencies too.
    gshader = e["build/pc/gpu.metallib"]
    assert gshader[0] == "metallib" and gshader[1].split()[0] == "src/pc/gpu/metal/gpu.metal"
    assert "tools/pc/build_metal_shader.py" in gshader[1]
    assert "build/pc/gpu.metallib" in e["pc"][1]
    assert "build/pc/gpu.metallib" in e["build/pc/pc_game"][1]
    assert "build/pc/gpu.metallib" in e["build/pc/release/pc_game"][1]
    # Metal/MetalFX frameworks on link rules, MetalFX weak-linked for macOS 11/12.
    for rule in ("link", "linksdl", "linkpcgame", "linkpcgame_release", "linkplain", "linkrt", "launcher_link"):
        cmd = text.split(f"rule {rule}\n", 1)[1].split("\nrule ", 1)[0]
        assert "-framework Metal" in cmd and "-framework Foundation" in cmd and "-framework QuartzCore" in cmd, rule
        assert "-Wl,-weak_framework,MetalFX" in cmd, rule
        assert "-framework CoreMotion" not in cmd, rule
    # No Linux linker constructs on Darwin.
    assert "--gc-sections" not in text and "-static-libstdc++" not in text


def test_linux_metal_sources_and_rules_are_absent(tmp_path):
    text, e = _metal_tree(tmp_path, "linux")
    for absent in ("objcxx", "metallib", "MetalFX", "presenter.metallib", "upscaler.metallib", "gpu.metallib",
                   "metal_presenter.o", "metal_gpu.o", "-framework Metal"):
        assert absent not in text, absent
    pcsdl = e["build/pc/libpcsdl.a"][1].split()
    assert not any("metal" in p for p in pcsdl)
    # Linux still compiles the pure-C presenter helpers into libpcrt.a.
    assert "build/pc/obj/src/pc/gpu/presenter.o" in e["build/pc/libpcrt.a"][1].split()
    assert "this platform" not in text


# --- macOS architecture selection and universal build (issue #24) -------------------------------------------------------

@pytest.mark.parametrize("arch", ["arm64", "x86_64"])
def test_darwin_arch_selection_sets_compiler_asm_link_and_tool_arch_flags(tmp_path, arch):
    build = "build/pc" if arch == "arm64" else "build/pc-x86_64"
    text, outputs = generate(tmp_path, build=build, platform="darwin", arch=arch)
    flat = unwrap(text)
    e = edges(text)
    fl = e[f"{build}/obj/src/main/game.o"][2]["cflags"].split()
    assert fl[fl.index("-arch") + 1] == arch
    assert "-mmacosx-version-min=11.0" in fl
    # every link rule carries the slice and the 11.0 deployment target (the bundle minimum)
    for rule in ("link", "linkrt", "linkplain", "linksyms", "linkgame", "linkpcgame", "linkpcgame_release",
                 "linksdl", "launcher_link"):
        cmd = flat.split(f"rule {rule}\n", 1)[1].split("\nrule ", 1)[0]
        assert f"-arch {arch} -mmacosx-version-min=11.0" in cmd, rule
    asm_rule = text.split("rule asm\n", 1)[1].split("\nrule ", 1)[0]
    assert f"clang -arch {arch} -mmacosx-version-min=11.0 -c $in -o $out" in asm_rule
    assert f"--build {build}/chdr --arch {arch} --deployment-target 11.0" in flat
    assert f"--build {build}/sdl3 --arch {arch} --deployment-target 11.0" in flat
    assert all(o.startswith(build + "/") for o in outputs)
    # Linux refuses an explicit macOS --arch instead of silently ignoring it
    with pytest.raises(configure_pc.SetupError, match="only supported on macOS"):
        generate(tmp_path / "linux", platform="linux", arch=arch)


def test_darwin_arch_flags_reach_cxx_objcxx_and_banner_objects(tmp_path):
    files = list(dict.fromkeys([*LAUNCHER_TREE, "src/pc/gpu/metal/metal_presenter.mm",
                                "src/pc/gpu/metal/metal_gpu.mm", "src/pc/gpu/metal/presenter.metal",
                                "src/pc/gpu/metal/upscaler.metal", "src/pc/gpu/metal/gpu.metal"]))
    text, _ = generate(tmp_path, files=files, platform="darwin", arch="x86_64")
    e = edges(text)
    for key, var in (("build/pc/obj/tools/imgui/imgui.o", "cxxflags"),
                     ("build/pc/obj/src/pc/gpu/metal/metal_presenter.o", "objcxxflags"),
                     ("build/pc/obj/gen/launcher_banner.o", "cflags")):
        fl = e[key][2][var].split()
        assert fl[fl.index("-arch") + 1] == "x86_64" and "-mmacosx-version-min=11.0" in fl, key
    # Metal's .metallib is architecture-independent: the shader edge stays the same per slice
    assert e["build/pc/presenter.metallib"][0] == "metallib"


def test_darwin_universal_generates_isolated_slices_and_top_level_lipo(tmp_path):
    files = list(dict.fromkeys([*LAUNCHER_TREE, "src/pc/gpu/metal/metal_presenter.mm",
                                "src/pc/gpu/metal/metal_gpu.mm", "src/pc/gpu/metal/presenter.metal",
                                "src/pc/gpu/metal/upscaler.metal", "src/pc/gpu/metal/gpu.metal"]))
    text, outputs = generate(tmp_path, files=files, build="build/pc-universal", platform="darwin", arch="universal")
    flat = unwrap(text)
    arm_ninja = (tmp_path / "build/pc-universal/arm64/build.ninja").read_text()
    x86_ninja = (tmp_path / "build/pc-universal/x86_64/build.ninja").read_text()
    # clean per-architecture slice trees: no object, SDL3, libchdr or ImGui path is shared between them
    assert "build/pc-universal/arm64/obj/src/main/game.o" in arm_ninja
    assert "build/pc-universal/arm64/sdl3" in arm_ninja and "build/pc-universal/x86_64" not in arm_ninja
    assert "build/pc-universal/x86_64/obj/src/main/game.o" in x86_ninja
    assert "build/pc-universal/x86_64/chdr" in x86_ninja and "build/pc-universal/arm64" not in x86_ninja
    assert "-arch arm64" in arm_ninja and "-arch x86_64" not in arm_ninja
    assert "-arch x86_64" in x86_ninja and "-arch arm64" not in x86_ninja
    assert "--arch arm64 --deployment-target 11.0" in unwrap(arm_ninja)
    assert "--arch x86_64 --deployment-target 11.0" in unwrap(x86_ninja)
    for slice_text in (arm_ninja, x86_ninja):
        assert "build pc:" not in slice_text and "build libs:" not in slice_text and "default " not in slice_text
    # the top-level file subninjas both slices and lipo's every executable and archive
    assert "subninja build/pc-universal/arm64/build.ninja" in flat
    assert "subninja build/pc-universal/x86_64/build.ninja" in flat
    assert "rule lipo\n  command = lipo -create $in -output $out" in flat
    assert "rule lipo_exe" in flat and "macho_arena.py $out" in flat
    for exe in ("pc_game", "release/pc_game", "pc_selftest", "pc_launcher_demo"):
        assert (f"build build/pc-universal/{exe}: lipo_exe build/pc-universal/arm64/{exe} "
                f"build/pc-universal/x86_64/{exe}") in flat
    for lib in ("libgame.a", "libpcrt.a", "libpcsdl.a", "libimgui.a", "sdl3/install/lib/libSDL3.a",
                "chdr/libchdr-static.a"):
        assert f"build build/pc-universal/{lib}: lipo build/pc-universal/arm64/{lib} build/pc-universal/x86_64/{lib}" in flat
    assert "build build/pc-universal/presenter.metallib: copy_arch build/pc-universal/arm64/presenter.metallib" in flat
    assert all(o.startswith("build/pc-universal/") for o in outputs)
    assert "build/pc/obj" not in text
    assert "build pc: phony" in flat and "build/pc-universal/pc_game" in flat
    # the slice-only check programs stay out of the universal default `pc` target
    pc_phony = flat.split("build pc: phony", 1)[1].split("\n", 1)[0]
    assert "pc_cdcheck" not in pc_phony and "pc_xacheck" not in pc_phony and "pc_datacheck" not in pc_phony
    assert "build/pc-universal/libgame.a" in pc_phony and "build/pc-universal/presenter.metallib" in pc_phony
    assert "build/pc-universal/sdl3/install/lib/libSDL3.a" in pc_phony


def test_universal_arch_is_refused_with_sanitize_or_callmap(tmp_path):
    for kwargs in ({"sanitize": True}, {"callmap": True}):
        with pytest.raises(configure_pc.SetupError, match="universal macOS build"):
            generate(tmp_path, platform="darwin", arch="universal", **kwargs)


def test_configure_pc_main_default_build_dirs_for_arch(tmp_path, monkeypatch):
    root = make_tree(tmp_path)
    (root / "build" / "us").mkdir(parents=True)
    (root / "build" / "us" / "main.elf").write_text("")
    monkeypatch.setattr(configure_pc, "ROOT", root)
    monkeypatch.setattr(configure_pc.pc_check, "gcc_flags", lambda r, rel: fake_flags(rel))
    assert configure_pc.main(["--platform", "darwin", "--arch", "x86_64"]) == 0
    assert (root / "build/pc-x86_64/build.ninja").is_file()
    assert configure_pc.main(["--platform", "darwin", "--arch", "universal"]) == 0
    assert (root / "build/pc-universal/build.ninja").is_file()
    assert (root / "build/pc-universal/arm64/build.ninja").is_file()
    assert (root / "build/pc-universal/x86_64/build.ninja").is_file()
    assert configure_pc.main(["--platform", "linux", "--arch", "arm64"]) == 2


# --- iOS build path (issue #25) -----------------------------------------------------------------------------------------

def _ios_monkeypatch(monkeypatch):
    monkeypatch.setattr(configure_pc, "resolve_ios_sysroot", lambda sdk: f"/fake/{sdk}.sdk")
    monkeypatch.setattr(configure_pc, "host_c_compiler", lambda platform=None, env=None: "clang")
    monkeypatch.setattr(configure_pc, "host_cxx_compiler", lambda platform=None, env=None: "clang++")


def ios_generate(tmp_path, monkeypatch, sdk="iphonesimulator"):
    _ios_monkeypatch(monkeypatch)
    files = list(dict.fromkeys([*LAUNCHER_TREE, "src/pc/gpu/metal/metal_presenter.mm",
                                "src/pc/gpu/metal/metal_gpu.mm", "src/pc/gpu/metal/presenter.metal",
                                "src/pc/gpu/metal/upscaler.metal", "src/pc/gpu/metal/gpu.metal",
                                "tools/imgui/imgui.cpp"]))
    build = "build/ios-sim" if sdk == "iphonesimulator" else "build/ios-device"
    out = io.StringIO()
    outputs = configure_pc.generate(make_tree(tmp_path, files), build, fake_flags, "build/us/main.elf", out,
                                    platform="ios", ios_sdk=sdk)
    return out.getvalue(), outputs, build


def test_ios_simulator_generation_uses_ios_flags_metal_and_no_desktop_targets(tmp_path, monkeypatch):
    text, outputs, build = ios_generate(tmp_path, monkeypatch, "iphonesimulator")
    flat = unwrap(text)
    e = edges(text)
    game = e[f"{build}/obj/src/main/game.o"][2]["cflags"].split()
    assert "-DPC_IOS=1" in game and "-mmacosx-version-min=11.0" not in game
    assert game[game.index("-arch") + 1] == "arm64"
    assert game[game.index("-target") + 1] == "arm64-apple-ios16.0-simulator"
    assert game[game.index("-isysroot") + 1] == "/fake/iphonesimulator.sdk"
    # the app is the release-style entry: no desktop root define/launcher, but the SDL3 headers for SDL_main.h.
    main_flags = e[f"{build}/obj/src/pc/game/pc_main.o"][2]["cflags"].split()
    assert "-DPC_RELEASE" in main_flags and "-DPC_IOS=1" in main_flags
    assert not any(f.startswith("-DPC_REPO_ROOT") for f in main_flags) and "-DPC_GAME_LAUNCHER" not in main_flags
    assert f"-I{build}/sdl3/install/include" in main_flags
    assert f"{build}/sdl3/install/include/SDL3/SDL.h" in e[f"{build}/obj/src/pc/game/pc_main.o"][1]
    # Metal presenter and shaders use the iOS Simulator SDK; MetalFX is not linked on the simulator.
    mm = e[f"{build}/obj/src/pc/gpu/metal/metal_presenter.o"][2]["objcxxflags"].split()
    assert "-std=gnu++17" in mm and "-target" in mm and mm[mm.index("-target") + 1] == "arm64-apple-ios16.0-simulator"
    metal_rule = text.split("rule metallib\n", 1)[1].split("\nrule ", 1)[0]
    assert "build_metal_shader.py --sdk iphonesimulator $in $out" in metal_rule
    assert e[f"{build}/presenter.metallib"][0] == "metallib"
    pcg = e[f"{build}/pc_game"]
    link_rule = unwrap(text.split("rule linkpcgame\n", 1)[1].split("\nrule ", 1)[0])
    assert "-framework UIKit" in link_rule and "-framework Metal" in link_rule
    assert "-framework Foundation" in link_rule and "-framework QuartzCore" in link_rule
    assert "-framework AVFoundation" in link_rule and "-framework UniformTypeIdentifiers" in link_rule
    assert "-framework CoreMotion" in link_rule
    assert "-Wl,-weak_framework,MetalFX" not in link_rule
    assert f"--ios-sdk iphonesimulator --deployment-target 16.0" in flat
    assert "macho_arena.py $out" in link_rule
    # Dear ImGui is built for iOS but not linked into the app; the desktop programs and release twin are not built.
    assert f"{build}/libimgui.a" in e
    imgui_flags = e[f"{build}/obj/tools/imgui/imgui.o"][2]["cxxflags"].split()
    assert "-std=c++17" in imgui_flags and imgui_flags[imgui_flags.index("-arch") + 1] == "arm64"
    assert "pc_selftest" not in e and "pc_launcher_demo" not in e and "pc_desktop_entry" not in e
    assert f"{build}/release/pc_game" not in e and "pc_functest" not in flat
    assert pcg[0] == "linkpcgame" and pcg[2]["driver"] == "clang++"
    assert all(o.startswith(build + "/") for o in outputs)


def test_ios_device_generation_uses_device_triple_and_weak_metalfx(tmp_path, monkeypatch):
    text, _, build = ios_generate(tmp_path, monkeypatch, "iphoneos")
    flat = unwrap(text)
    e = edges(text)
    game = e[f"{build}/obj/src/main/game.o"][2]["cflags"].split()
    assert game[game.index("-target") + 1] == "arm64-apple-ios16.0"
    assert game[game.index("-isysroot") + 1] == "/fake/iphoneos.sdk"
    for rule in ("linkpcgame",):
        cmd = unwrap(text.split(f"rule {rule}\n", 1)[1].split("\nrule ", 1)[0])
        assert "-framework UIKit" in cmd and "-framework AVFoundation" in cmd and "-Wl,-weak_framework,MetalFX" in cmd
        assert "-framework UniformTypeIdentifiers" in cmd and "-framework Metal" in cmd
        assert "-framework Foundation" in cmd and "-framework QuartzCore" in cmd
        assert "-framework CoreMotion" in cmd
    assert "--ios-sdk iphoneos --deployment-target 16.0" in flat
    assert "build_metal_shader.py --sdk iphoneos $in $out" in flat


def test_ios_generation_refuses_desktop_only_options(tmp_path, monkeypatch):
    _ios_monkeypatch(monkeypatch)
    root = make_tree(tmp_path, [*TREE, "tools/imgui/imgui.cpp"])
    for kwargs in ({"sanitize": True}, {"callmap": True}):
        out = io.StringIO()
        with pytest.raises(configure_pc.SetupError, match="iOS build is not supported"):
            configure_pc.generate(root, "build/ios-sim", fake_flags, "build/us/main.elf", out, platform="ios",
                                  ios_sdk="iphonesimulator", **kwargs)
    assert configure_pc.normalize_platform("ios") == "ios"
    assert configure_pc.normalize_arch("ios") == "arm64"
    with pytest.raises(configure_pc.SetupError, match="unsupported iOS architecture"):
        configure_pc.normalize_arch("ios", "x86_64")


def test_ios_resolve_sysroot_rejects_an_unknown_sdk():
    with pytest.raises(configure_pc.SetupError, match="unsupported iOS SDK"):
        configure_pc.resolve_ios_sysroot("macosx")


def test_ios_main_default_build_dirs_and_sdk_argument(tmp_path, monkeypatch):
    root = make_tree(tmp_path, [*TREE, "tools/imgui/imgui.cpp"])
    (root / "build" / "us").mkdir(parents=True)
    (root / "build" / "us" / "main.elf").write_text("")
    monkeypatch.setattr(configure_pc, "ROOT", root)
    monkeypatch.setattr(configure_pc.pc_check, "gcc_flags", lambda r, rel: fake_flags(rel))
    _ios_monkeypatch(monkeypatch)
    assert configure_pc.main(["--platform", "ios"]) == 0
    assert (root / "build/ios-sim/build.ninja").is_file()
    assert configure_pc.main(["--platform", "ios", "--ios-sdk", "iphoneos"]) == 0
    assert (root / "build/ios-device/build.ninja").is_file()
    assert configure_pc.main(["--platform", "darwin", "--ios-sdk", "iphoneos"]) == 2
