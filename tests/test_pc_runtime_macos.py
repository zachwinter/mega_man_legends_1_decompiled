"""macOS/Darwin runtime fixtures (Apple clang, Mach-O): the ucontext coroutine backend's feature macros, guard page and ASan fiber
switches; the missing-function section bounds and weak archive stubs; the PS1_ENTRY_ALIAS Mach-O fallback; and a clean clang compile
of the runtime and core PC sources. Small synthetic C only (no game data, docs/legal.md). Skipped on non-Darwin hosts."""
import os
import platform
import re
import shutil
import signal
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
pytestmark = pytest.mark.skipif(sys.platform != "darwin", reason="macOS runtime fixtures (Apple clang/Mach-O)")
CLANG = shutil.which("clang")

INCLUDES = ["-Iinclude", "-Isrc/pc/runtime", "-Isrc/pc/gpu", "-Isrc/pc/gte", "-Isrc/pc/cd", "-Isrc/pc/data", "-Isrc/pc/card",
            "-Isrc/pc/sdl", "-Isrc/pc/spu", "-Itools/libchdr/include"]
DARWIN_FLAGS = ["-std=gnu17", "-O2", "-g", "-DVERSION_PC", "-DNON_MATCHING", "-funsigned-char", "-fno-strict-aliasing", "-fwrapv",
                "-fcommon", "-fdata-sections", "-ffunction-sections", *INCLUDES, "-Wall", "-Wextra", "-Werror"]
# src/pc/runtime/ps1ram.c and include/ps1ptr.h belong to issues #3/#4 (PC_NOBITS_SECTION / arena port on Mach-O)
OUT_OF_SCOPE_RUNTIME = {"ps1ram.c"}
CORE_DIRS = ["psyq", "gpu", "gte", "cd", "data", "card", "spu"]


def run(cmd, **kw):
    return subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, **kw)


def test_runtime_and_core_sources_compile_with_darwin_flags(tmp_path):
    if CLANG is None:
        pytest.skip("no clang")
    sources = sorted(p for p in (ROOT / "src/pc/runtime").glob("*.c") if p.name not in OUT_OF_SCOPE_RUNTIME)
    for d in CORE_DIRS:
        sources += sorted((ROOT / "src/pc" / d).glob("*.c"))
    assert len(sources) > 20
    failures = []
    for i, src in enumerate(sources):
        out = tmp_path / f"{i}-{src.stem}.o"
        r = run([CLANG, *DARWIN_FLAGS, "-c", str(src), "-o", str(out)])
        if r.returncode != 0:
            failures.append(f"{src.relative_to(ROOT)}:\n{r.stderr}")
    assert not failures, "\n".join(failures)


CORO_FIXTURE = r'''
#include "coro.h"
#include "runtime.h"

#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

void ps1_fatal(const char *fmt, ...) {
    va_list ap;

    va_start(ap, fmt);
    fputs("ps1: ", stderr);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    abort();
}

static PcCoro *boss, *worker, *suspended;
static int stage, freed;

static void on_free(const PcCoro *c) {
    (void)c;
    freed++;
}

static void touch(int *p) {
    __asm__ volatile("" : : "r"(p) : "memory");
}

static void worker_entry(void) {
    int local = 11;

    touch(&local);
    stage = 1;
    pc_coro_switch(pc_coro_current(), boss);
    local++;
    touch(&local);
    stage = 2;
    pc_coro_switch(pc_coro_current(), boss);
    local++;
    touch(&local);
    stage = 3;
    pc_coro_destroy(pc_coro_current());
    pc_coro_switch(pc_coro_current(), boss);
}

static void sleeper_entry(void) {
    int local = 3;

    touch(&local);
    stage = 4;
    pc_coro_switch(pc_coro_current(), boss);
    touch(&local);
}

int main(int argc, char **argv) {
    int guard = argc < 2 || strcmp(argv[1], "noguard") != 0;
    const u8 *low;

    boss = pc_coro_main();
    if (boss == NULL || pc_coro_stack_low(boss) != NULL) return 1;
    pc_coro_set_free_hook(on_free);

    worker = pc_coro_new(worker_entry, 0);
    if (worker == NULL) return 2;
    pc_coro_switch(boss, worker);
    if (stage != 1) return 3;
    pc_coro_switch(boss, worker);
    if (stage != 2) return 4;
    pc_coro_switch(boss, worker);
    if (stage != 3 || freed != 1) return 5;

    suspended = pc_coro_new(sleeper_entry, 64 * 1024);
    if (suspended == NULL) return 6;
    low = pc_coro_stack_low(suspended);
    if (low == NULL) return 7;
    pc_coro_switch(boss, suspended);
    if (stage != 4) return 8;
    if (guard) {
        pid_t pid = fork();
        if (pid < 0) return 9;
        if (pid == 0) {
            volatile u8 x = low[-1];
            (void)x;
            _exit(0);
        }
        int st = 0;
        if (waitpid(pid, &st, 0) != pid) return 10;
        if (!WIFSIGNALED(st)) return 11;
        if (WTERMSIG(st) != SIGSEGV && WTERMSIG(st) != SIGBUS) return 12;
    }
    pc_coro_destroy(suspended);
    if (freed != 2) return 13;
    puts("coro ok");
    return 0;
}
'''


def test_coroutine_switch_guard_page_and_asan(tmp_path):
    if CLANG is None:
        pytest.skip("no clang")
    src = tmp_path / "coro_fixture.c"
    src.write_text(CORO_FIXTURE)
    exe = tmp_path / "coro_fixture"
    r = run([CLANG, *DARWIN_FLAGS, str(src), "src/pc/runtime/coro.c", "-o", str(exe)])
    assert r.returncode == 0, r.stderr
    assert r.stderr == ""
    r = run([str(exe)])
    assert r.returncode == 0, (r.stdout, r.stderr)
    assert r.stdout == "coro ok\n"
    assert r.stderr == ""

    asan_exe = tmp_path / "coro_fixture_asan"
    asan_flags = [f for f in DARWIN_FLAGS if f != "-O2"] + ["-O1", "-fsanitize=address", "-fno-omit-frame-pointer"]
    r = run([CLANG, *asan_flags, str(src), "src/pc/runtime/coro.c", "-o", str(asan_exe)])
    assert r.returncode == 0, r.stderr
    r = run([str(asan_exe), "noguard"], env={**os.environ, "ASAN_OPTIONS": "detect_stack_use_after_return=1"})
    assert r.returncode == 0, (r.stdout, r.stderr)
    assert r.stdout == "coro ok\n"
    assert "AddressSanitizer" not in r.stderr and "ERROR:" not in r.stderr


@pytest.mark.skipif(platform.machine() != "arm64", reason="iOS arm64 coroutine backend runs on an arm64 host")
def test_ios_arm64_coroutine_backend_fixture(tmp_path):
    """The iOS arm64 hand-written switch (PC_IOS picks it instead of ucontext) on the host's arm64 CPU: guard page, destroy
    of the running coroutine, release hook and the new sanity check with the same fixture as the desktop backend."""
    if CLANG is None:
        pytest.skip("no clang")
    src = tmp_path / "coro_fixture.c"
    src.write_text(CORO_FIXTURE)
    exe = tmp_path / "coro_fixture_ios"
    r = run([CLANG, *DARWIN_FLAGS, "-DPC_IOS", str(src), "src/pc/runtime/coro.c", "src/pc/runtime/pc_log.c",
             "-o", str(exe)])
    assert r.returncode == 0, r.stderr
    r = run([str(exe)], env={**os.environ, "MML_LOG": "warn"})
    assert r.returncode == 0, (r.stdout, r.stderr)
    assert r.stdout == "coro ok\n"
    assert r.stderr == ""


STUBS_C = r'''
#include "missing.h"

PC_MISSING_STUB unsigned long asm_two(void) { return pc_missing_func(0); }
PC_MISSING_STUB unsigned long lib_x(void) { return pc_missing_lib(0); }
'''

MISSING_MAIN_C = r'''
#include "missing.h"
#include "runtime.h"
#include "finalizer.h"
#include "kernel.h"
#include "r4.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

const PcMissing pc_missing_funcs[] = {{"asm_two", 0x80010100u, 40u}};
const u32 pc_missing_func_count = 1;
const PcMissing pc_missing_libs[] = {{"lib_x", 0x80068000u, 0u}};
const u32 pc_missing_lib_count = 1;

void ps1_fatal(const char *fmt, ...) {
    va_list ap;

    va_start(ap, fmt);
    fputs("ps1: ", stderr);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    abort();
}

Ps1FatalHook ps1_fatal_hook(void) { return NULL; }
void pc_runtime_finalize(void) {}
u32 pc_kernel_current_thread(void) { return 0; }
const char *pc_r4_host_name(const void *host, u32 *offset) {
    (void)host;
    if (offset != NULL) *offset = 0;
    return NULL;
}

unsigned long asm_two(void);
extern const char ms_start[] __asm__("section$start$__TEXT$__pc_missing");
extern const char ms_end[] __asm__("section$end$__TEXT$__pc_missing");

__attribute__((noinline)) static int game_caller(void) {
    return (int)asm_two();
}

int main(void) {
    printf("bounds %p %p stub %p stop %p caller %p\n", (const void *)ms_start, (const void *)ms_end, (void *)&asm_two,
           (void *)&pc_missing_stop, (void *)&game_caller);
    fflush(stdout);
    return game_caller();
}
'''

STRONG_MAIN_C = r'''
#include <stdio.h>

unsigned long asm_two(void) { return 42; }

int main(void) {
    printf("strong %lu\n", asm_two());
    return 0;
}
'''


def compile_objects(tmp_path, files):
    objs = []
    for name in files:
        src = tmp_path / name
        obj = tmp_path / (Path(name).stem + ".o")
        r = run([CLANG, *DARWIN_FLAGS, "-c", str(src), "-o", str(obj)])
        assert r.returncode == 0, r.stderr
        assert r.stderr == ""
        objs.append(obj)
    return objs


def test_missing_section_bounds_backtrace_skip_and_weak_archive_stubs(tmp_path):
    if CLANG is None:
        pytest.skip("no clang")
    (tmp_path / "stubs.c").write_text(STUBS_C)
    (tmp_path / "main.c").write_text(MISSING_MAIN_C)
    (tmp_path / "strong.c").write_text(STRONG_MAIN_C)
    stub_obj, main_obj, strong_obj = compile_objects(tmp_path, ["stubs.c", "main.c", "strong.c"])
    r = run(["ar", "rcs", str(tmp_path / "libstubs.a"), str(stub_obj)])
    assert r.returncode == 0, r.stderr
    missing_obj = tmp_path / "missing.o"
    r = run([CLANG, *DARWIN_FLAGS, "-c", "src/pc/runtime/missing.c", "-o", str(missing_obj)])
    assert r.returncode == 0, r.stderr
    assert r.stderr == ""

    exe = tmp_path / "missing_fixture"
    r = run([CLANG, "-Wl,-dead_strip", str(main_obj), str(missing_obj), str(tmp_path / "libstubs.a"), "-o", str(exe)])
    assert r.returncode == 0, r.stderr
    assert "warning:" not in r.stderr, r.stderr      # the section is a code section: no unwind-info warning
    r = run([str(exe)])
    assert r.returncode == -signal.SIGABRT, (r.returncode, r.stdout, r.stderr)
    assert r.stderr.splitlines()[0] == "pc_missing_func: asm_two (0x80010100, 40 bytes asm)"
    m = re.search(r"bounds (\S+) (\S+) stub (\S+) stop (\S+) caller (\S+)", r.stdout)
    assert m, r.stdout
    start, end, stub, stop, caller = (int(x, 16) for x in m.groups())
    assert start < end
    assert start <= stub < end
    assert start <= stop < end
    assert not (start <= caller < end)
    frames = [int(line.split()[1], 16) for line in r.stderr.splitlines()
              if line.startswith("  from: 0x") and len(line.split()) >= 2]
    assert frames, r.stderr
    assert all(not (start <= a < end) for a in frames), r.stderr
    assert any(caller <= a < caller + 0x400 for a in frames), (hex(caller), [hex(a) for a in frames])

    # A strong definition in the program wins over the archive's weak stub, in either archive order.
    for order in (0, 1):
        strong_exe = tmp_path / f"strong_fixture_{order}"
        inputs = [str(strong_obj), str(tmp_path / "libstubs.a")] if order == 0 else [str(tmp_path / "libstubs.a"), str(strong_obj)]
        r = run([CLANG, "-Wl,-dead_strip", *inputs, "-o", str(strong_exe)])
        assert r.returncode == 0, r.stderr
        assert "warning:" not in r.stderr, r.stderr
        r = run([str(strong_exe)])
        assert r.returncode == 0, (r.stdout, r.stderr)
        assert r.stdout == "strong 42\n"


ENTRY_FIXTURE = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "entryalias.h"

void pc_hook_stale_tail_entry(const char *file, const char *name) {
    printf("stop %s %s\n", strrchr(file, '/') + 1, name);
    exit(42);
}

void tail_fn(int zero, int kind, int count, void *pos);
int face_entry(int *p, int n);

int owner_fn(int *p, int n) {
    int i, sum = 0;

    for (i = 0; i < n; i++) {
        sum += p[i] * 3;
    }
    return sum;
}

static int target_calls;
int face_body(int *p, int n) {
    target_calls++;
    return owner_fn(p, n) + 1000;
}
PS1_ENTRY_ALIAS(tail_fn, owner_fn, 8, 12, STOP);
PS1_ENTRY_ALIAS(face_entry, owner_fn, 28, 192, FORWARD(face_body));

int main(int argc, char **argv) {
    int v[3] = {1, 2, 3};
    int got = face_entry(v, 3);
    void *volatile entry = (void *)face_entry;
    void *volatile body = (void *)face_body;

    (void)argv;
    printf("forward %d calls %d same %d\n", got, target_calls, entry == body);
    fflush(stdout);
    if (argc > 1) {
        tail_fn(0, 5, 1, v);
        printf("returned\n");
    }
    return 0;
}
'''


def test_entryalias_macho_fallback(tmp_path):
    if CLANG is None:
        pytest.skip("no clang")
    src = tmp_path / "entryalias_mac.c"
    src.write_text(ENTRY_FIXTURE)
    exe = tmp_path / "entryalias_mac"
    r = run([CLANG, *DARWIN_FLAGS, "-Wl,-dead_strip", str(src), "-o", str(exe)])
    assert r.returncode == 0, r.stderr
    assert r.stderr == ""
    r = run([str(exe)])
    assert r.returncode == 0, (r.stdout, r.stderr)
    assert r.stdout == "forward 1018 calls 1 same 1\n"
    r = run([str(exe), "stop"])
    assert r.returncode == 42, (r.stdout, r.stderr)
    lines = r.stdout.splitlines()
    assert lines[-1] == "stop entryalias_mac.c tail_fn"
    assert "returned" not in r.stdout
