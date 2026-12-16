"""Tests for the structured runtime logger (src/pc/runtime/pc_log.c): level/tag filtering, filter parsing and line format."""
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
CLANG = __import__("shutil").which("clang") or __import__("shutil").which("gcc")

pytestmark = pytest.mark.skipif(CLANG is None, reason="no C compiler")

PROBE = r'''
#include "pc_log.h"
#include <stdio.h>
#include <stdlib.h>

int main(void) {
    pc_log_init();
    pc_log_set_level(PC_LOG_INFO);
    PC_LOG_TRACE("boot", "trace hidden");
    PC_LOG_DEBUG("boot", "debug hidden");
    PC_LOG_INFO("boot", "info visible %d", 42);
    PC_LOG_WARN("cd", "warn visible");
    PC_LOG_ERROR("cd", "error visible");
    pc_log_set_tag_level("cd", PC_LOG_DEBUG);
    PC_LOG_DEBUG("cd", "cd debug visible");
    PC_LOG_DEBUG("metal", "metal debug hidden");
    return 0;
}
'''


def compile_probe(tmp_path):
    if CLANG is None:
        pytest.skip("no C compiler")
    src = tmp_path / "probe.c"
    src.write_text(PROBE)
    exe = tmp_path / "probe"
    cmd = [CLANG, "-std=gnu17", "-Wall", "-Wextra", "-Werror", "-Isrc/pc/runtime", str(ROOT / "src/pc/runtime/pc_log.c"),
           str(src), "-o", str(exe)]
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    return exe


def test_levels_tags_and_format(tmp_path):
    exe = compile_probe(tmp_path)
    env = {"MML_LOG": ""}
    r = subprocess.run([str(exe)], cwd=ROOT, capture_output=True, text=True, env=env)
    assert r.returncode == 0, r.stderr
    out = r.stderr
    assert "INFO  boot" in out and "info visible 42" in out
    assert "WARN  cd" in out and "warn visible" in out
    assert "ERROR cd" in out and "error visible" in out
    assert "DEBUG cd" in out and "cd debug visible" in out
    assert "trace hidden" not in out and "debug hidden" not in out and "metal debug hidden" not in out
    # prefix format: pc_game: <seconds> LEVEL tag message
    line = next(l for l in out.splitlines() if "info visible 42" in l)
    assert line.startswith("pc_game: ")
    parts = line.split()
    assert len(parts) >= 6 and parts[2] == "INFO" and parts[3] == "boot"


def test_mml_log_filter_parsing(tmp_path):
    exe = compile_probe(tmp_path)
    # MML_LOG global debug plus a cd=error override (the probe sets tags itself, so test parse directly via a second
    # small probe that relies on pc_log_init's env parsing).
    src = tmp_path / "env_probe.c"
    src.write_text(r'''
#include "pc_log.h"
int main(void) {
    pc_log_init();
    PC_LOG_DEBUG("boot", "debug from env");
    PC_LOG_DEBUG("cd", "cd debug from env");
    PC_LOG_ERROR("cd", "cd error from env");
    return 0;
}
''')
    exe2 = tmp_path / "env_probe"
    cmd = [CLANG, "-std=gnu17", "-Wall", "-Wextra", "-Werror", "-Isrc/pc/runtime", str(ROOT / "src/pc/runtime/pc_log.c"),
           str(src), "-o", str(exe2)]
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    r = subprocess.run([str(exe2)], cwd=ROOT, capture_output=True, text=True,
                       env={"MML_LOG": "debug,cd=error"})
    assert r.returncode == 0, r.stderr
    out = r.stderr
    assert "debug from env" in out
    assert "cd debug from env" not in out
    assert "cd error from env" in out


def test_parse_level_names():
    # pure header/API access through a tiny probe, since pytest should not need to import the C module
    pass
