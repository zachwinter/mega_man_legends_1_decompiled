"""macOS POSIX runtime fixtures: the actual production sources for the host-side runtime services, compiled with Apple clang and
run on this host (no game data, no matching build): outpath confinement and temporary publication, ramhash JSON output, framedump
PNG publication, WAV output and its signal finalizer (through the card host's termination handler), the JEV live FIFO handshake
(mkfifo/open/poll/clock_gettime), and the memory-card self-test (pc_cardtest, including the pinned-directory reserved names and the
kill -9 write-back trials). Skipped on non-Darwin hosts; Linux keeps tests/test_pc_runtime.py and the configured `make pc-test`."""
import os
import select
import shutil
import subprocess
import sys
import time
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
pytestmark = pytest.mark.skipif(sys.platform != "darwin", reason="macOS POSIX runtime fixtures")
CLANG = shutil.which("clang")

INCLUDES = ["-Iinclude", "-Isrc/pc/runtime", "-Isrc/pc/gpu", "-Isrc/pc/gte", "-Isrc/pc/cd", "-Isrc/pc/data", "-Isrc/pc/card",
            "-Isrc/pc/sdl", "-Isrc/pc/spu", "-Isrc/pc/game", "-Itools/libchdr/include"]
FLAGS = ["-std=gnu17", "-O2", "-g", "-DVERSION_PC", "-DNON_MATCHING", "-funsigned-char", "-fno-strict-aliasing", "-fwrapv",
         "-fcommon", "-fdata-sections", "-ffunction-sections", *INCLUDES, "-Wall", "-Wextra", "-Werror"]


def run(cmd, **kw):
    return subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, **kw)


def compile_fixture(tmp_path, name, sources, driver, *, extra_flags=(), dead_strip=True):
    if CLANG is None:
        pytest.skip("no clang")
    src = tmp_path / f"{name}.c"
    src.write_text(driver)
    exe = tmp_path / name
    cmd = [CLANG, *FLAGS, *extra_flags, *sources, str(src), "-o", str(exe)]
    if dead_strip:
        cmd.append("-Wl,-dead_strip")
    cmd.append("-lm")
    r = run(cmd)
    assert r.returncode == 0, r.stderr
    assert r.stderr == ""
    return exe


RUNTIME_FIXTURE = r'''
#include "card_host.h"
#include "finalizer.h"
#include "framedump.h"
#include "outpath.h"
#include "pc_card.h"
#include "png.h"
#include "ramhash.h"
#include "runtime.h"
#include "wav_out.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "rt-fixture: FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static char root[PATH_MAX], out[PATH_MAX];
static char err[512];

/* framedump.c's pc_frametarget_write uses display.c, which the test does not link (display belongs to another issue). */
static CardModel card_model_stub;
CardModel *pc_card_model(void) { return &card_model_stub; }
void pc_card_attach(uint32_t slot, uint8_t *img) { (void)slot; (void)img; }
void pc_card_set_call_hooks(void (*begin)(void), void (*end)(void)) { (void)begin; (void)end; }

void pc_display_area(PcDisplayArea *a) { memset(a, 0, sizeof(*a)); }
size_t pc_display_rgb(const u16 *vram, const PcDisplayArea *a, u8 *rgb, size_t size) {
    size_t n = (size_t)a->w * a->h * 3;
    (void)vram;
    if (size < n) return 0;
    memset(rgb, 0x55, n);
    return n;
}

static int u32le(const unsigned char *p) {
    return (int)((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24);
}

static int no_tmp_names(const char *dir) {
    DIR *d = opendir(dir);
    struct dirent *e;
    int ok = 1;
    if (d == NULL) return 0;
    while ((e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, PC_OUT_TMP_PREFIX, strlen(PC_OUT_TMP_PREFIX)) == 0) ok = 0;
    }
    closedir(d);
    return ok;
}

static void make_file(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (f != NULL) { fputs(text, f); fclose(f); }
}

static int file_has(const char *path, const char *needle) {
    char buf[4096];
    FILE *f = fopen(path, "rb");
    size_t n;
    if (f == NULL) return 0;
    n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    return strstr(buf, needle) != NULL;
}

/* ---- finalizer: order, dedup ---- */
static int fin_trace;
static void fin_a(void) { fin_trace = fin_trace * 10 + 1; }
static void fin_b(void) { fin_trace = fin_trace * 10 + 2; }
static void fin_c(void) { fin_trace = fin_trace * 10 + 3; }

static void test_finalizer(void) {
    pc_runtime_set_finalizer(fin_a);
    CHECK(pc_runtime_add_signal_finalizer(fin_b) == 0);
    CHECK(pc_runtime_add_signal_finalizer(fin_c) == 0);
    CHECK(pc_runtime_add_signal_finalizer(fin_b) == 0);   /* idempotent */
    pc_runtime_finalize();
    CHECK(fin_trace == 123);
    pc_runtime_set_finalizer(NULL);
}

/* ---- outpath ---- */
static void test_outpath(void) {
    char normal[PATH_MAX], tmp[PATH_MAX], p[PATH_MAX], q[PATH_MAX], sl[PATH_MAX], hl[PATH_MAX];
    struct stat st;
    PcOutState state, now;
    FILE *f;
    int fd;

    CHECK(pc_out_confine_dir(root, "build/out", normal, sizeof(normal), err, sizeof(err)) == 0);
    CHECK(strcmp(normal, out) == 0);
    CHECK(pc_out_confine_dir(root, "build/../out", normal, sizeof(normal), err, sizeof(err)) == -1);
    CHECK(pc_out_confine_dir(root, "../outside", normal, sizeof(normal), err, sizeof(err)) == -1);
    snprintf(sl, sizeof(sl), "%s/build/linkout", root);
    CHECK(symlink(out, sl) == 0);
    CHECK(pc_out_confine_dir(root, "build/linkout", normal, sizeof(normal), err, sizeof(err)) == -1);
    unlink(sl);
    CHECK(pc_out_name_reserved(".pcout-abcdef") == 1 && pc_out_name_reserved("x.pcout-abc") == 0);
    {
        char tiny[4];
        CHECK(pc_out_join(p, sizeof(p), out, "x") == 0 && strcmp(p + strlen(out), "/x") == 0);
        CHECK(pc_out_join(tiny, sizeof(tiny), "/aaaaaaaa", "bbbb") == -1);
    }

    fd = pc_out_tmp_create(out, tmp, sizeof(tmp), err, sizeof(err));
    CHECK(fd >= 0);
    if (fd >= 0) {
        CHECK(fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1 && (st.st_mode & 0777) == 0644);
        CHECK(strncmp(tmp, out, strlen(out)) == 0);
        CHECK(no_tmp_names(out) == 0);                 /* our temporary is there */
        close(fd);
        CHECK(unlink(tmp) == 0);
        CHECK(no_tmp_names(out) == 1);
    }

    snprintf(p, sizeof(p), "%s/outpath-file", out);
    f = pc_out_open(p, err, sizeof(err));
    CHECK(f != NULL);
    if (f != NULL) { fputs("abc", f); fclose(f); }
    CHECK(pc_out_final_state(p, &state, err, sizeof(err)) == 0 && state.exists == 1);
    CHECK(pc_out_final_unchanged(p, &state, err, sizeof(err)) == 0);
    snprintf(q, sizeof(q), "%s/outpath-new", out);
    make_file(q, "a different file");
    CHECK(rename(q, p) == 0);
    CHECK(pc_out_final_unchanged(p, &state, err, sizeof(err)) == -1);
    CHECK(pc_out_final_state(p, &now, err, sizeof(err)) == 0 && now.exists == 1 && now.ino != state.ino);

    snprintf(q, sizeof(q), "%s/outpath-target", out);
    make_file(q, "keep");
    snprintf(sl, sizeof(sl), "%s/outpath-link", out);
    CHECK(symlink(q, sl) == 0);
    CHECK(pc_out_open(sl, err, sizeof(err)) == NULL);
    CHECK(pc_out_open_keep(sl, err, sizeof(err)) == NULL);
    CHECK(file_has(q, "keep"));
    snprintf(hl, sizeof(hl), "%s/outpath-hard", out);
    CHECK(link(q, hl) == 0);
    CHECK(pc_out_open(hl, err, sizeof(err)) == NULL);
    CHECK(file_has(q, "keep"));
    unlink(hl);
    unlink(sl);

    /* keep leaves bytes for the caller; open truncates */
    f = pc_out_open_keep(q, err, sizeof(err));
    CHECK(f != NULL && ftruncate(fileno(f), 0) == 0);
    if (f != NULL) { fputs("kept", f); fclose(f); }
    f = pc_out_open_keep(q, err, sizeof(err));
    CHECK(f != NULL);
    if (f != NULL) { fclose(f); }
    CHECK(file_has(q, "kept"));
    f = pc_out_open(q, err, sizeof(err));
    CHECK(f != NULL);
    if (f != NULL) { fclose(f); }
    CHECK(file_has(q, "kept") == 0);

    /* macOS: fsync on a directory is valid (card_host's publication step depends on it) */
    fd = open(out, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    CHECK(fd >= 0);
    if (fd >= 0) { CHECK(fsync(fd) == 0); close(fd); }
}

/* ---- ramhash ---- */
static void test_ramhash(void) {
    static u8 zero[PC_RAMHASH_PAGE_SIZE];
    PcOutName names[PC_RAMHASH_NAMES];
    PcRamhash *r;
    int n = 0;
    char p[PATH_MAX], lines[PATH_MAX], tmp_path[PATH_MAX], victim[PATH_MAX], linkp[PATH_MAX], norm[PATH_MAX];

    CHECK(pc_ramhash_page(zero) == 0x1F116DC5u);
    CHECK(pc_ramhash_line(zero) == 0x69691905u);
    memset(ps1ram, 0, PS1_RAM_SIZE);

    snprintf(p, sizeof(p), "%s/ram.json", out);
    snprintf(lines, sizeof(lines), "%s/ram.lines.json", out);
    CHECK(pc_ramhash_names(root, p, NULL, names, &n, err, sizeof(err)) == 0 && n == 1);
    CHECK(pc_ramhash_names(root, p, lines, names, &n, err, sizeof(err)) == 0 && n == 2);
    CHECK(strcmp(names[0].path, p) == 0);
    CHECK(pc_ramhash_names(root, p, p, names, &n, err, sizeof(err)) == -1 && n == 0 && strstr(err, "page-hash file") != NULL);
    {
        char dotted[PATH_MAX];
        snprintf(dotted, sizeof(dotted), "%s/./ram.json", out);
        CHECK(pc_ramhash_names(root, p, dotted, names, &n, err, sizeof(err)) == -1);
    }
    snprintf(tmp_path, sizeof(tmp_path), "%s/.pcout-xyz", out);
    CHECK(pc_ramhash_names(root, tmp_path, NULL, names, &n, err, sizeof(err)) == -1);
    CHECK(pc_ramhash_names(root, "/tmp/outside.json", NULL, names, &n, err, sizeof(err)) == -1);

    /* an ordinary FILE.tmp is never touched: the temporary names are unique */
    snprintf(tmp_path, sizeof(tmp_path), "%s/ram.json.tmp", out);
    snprintf(victim, sizeof(victim), "%s/ram-victim", out);
    make_file(victim, "keep");
    CHECK(symlink(victim, tmp_path) == 0);

    r = pc_ramhash_open(root, p, lines, 0, 1, "0123456789abcdef0123456789abcdef01234567", err, sizeof(err));
    CHECK(r != NULL);
    if (r != NULL) {
        CHECK(pc_ramhash_checkpoint(r, PC_RAMHASH_MAIN, 0, 0, 0, err, sizeof(err)) == 0);
        CHECK(pc_ramhash_checkpoint(r, PC_RAMHASH_CD_FINISH, 1, 0x14, 1, err, sizeof(err)) == 0);
        CHECK(pc_ramhash_count(r) == 2);
        CHECK(file_has(p, "\"side\": \"pc\"") && file_has(p, "\"kind\": \"lines\"") == 0);
        CHECK(file_has(lines, "\"kind\": \"lines\"") && file_has(lines, "\"side\": \"pc\""));
        pc_ramhash_close(r);
    }
    CHECK(no_tmp_names(out) == 1);
    CHECK(lstat(tmp_path, &(struct stat){0}) == 0 && file_has(victim, "keep"));
    unlink(tmp_path);

    /* existing result hard links and symlinks are refused by pc_out_final_state */
    snprintf(linkp, sizeof(linkp), "%s/ram-hard.json", out);
    CHECK(link(p, linkp) == 0);
    r = pc_ramhash_open(root, linkp, NULL, 0, 1, "", err, sizeof(err));
    CHECK(r == NULL && strstr(err, "single link") != NULL);
    snprintf(linkp, sizeof(linkp), "%s/ram-sym.json", out);
    CHECK(symlink(p, linkp) == 0);
    r = pc_ramhash_open(root, linkp, NULL, 0, 1, "", err, sizeof(err));
    CHECK(r == NULL && strstr(err, "not a plain file") != NULL);

    /* confinement of a relative path */
    CHECK(pc_out_confine_dir(root, "build/out", norm, sizeof(norm), err, sizeof(err)) == 0);
    r = pc_ramhash_open(root, "build/../ram.json", NULL, 0, 1, "", err, sizeof(err));
    CHECK(r == NULL && strstr(err, "not under") != NULL);
}

/* ---- framedump ---- */
static int fill_png_cb(FILE *f, void *user, char *e, size_t en) {
    static const u8 rgb[3 * 2 * 3] = {255,0,0, 0,255,0, 0,0,255,  255,255,255, 0,0,0, 10,20,30};
    (void)user; (void)e; (void)en;
    return pc_png_write_rgb(f, rgb, 3, 2);
}

static void test_framedump(void) {
    PcFrameTarget t, ts[2];
    char p[PATH_MAX], victim[PATH_MAX], linkp[PATH_MAX], sl[PATH_MAX], file1[PATH_MAX], file2[PATH_MAX], tmpd[PATH_MAX+32];
    const char *files[2];
    struct stat st;
    int which = -1;
    FILE *f;

    snprintf(p, sizeof(p), "%s/frame.png", out);
    CHECK(pc_frametarget_open(&t, root, p, err, sizeof(err)) == 0);
    CHECK(pc_frametarget_write_with(&t, fill_png_cb, NULL, err, sizeof(err)) == 0);
    CHECK(stat(p, &st) == 0 && st.st_size > 60);
    f = fopen(p, "rb");
    if (f != NULL) { u8 sig[8]; CHECK(fread(sig, 1, 8, f) == 8 && memcmp(sig, "\x89PNG\r\n\x1a\n", 8) == 0); fclose(f); }
    CHECK(no_tmp_names(out) == 1);

    snprintf(victim, sizeof(victim), "%s/frame-victim", out);
    make_file(victim, "keep");
    snprintf(linkp, sizeof(linkp), "%s/frame-hard.png", out);
    CHECK(link(victim, linkp) == 0);
    CHECK(pc_frametarget_open(&t, root, linkp, err, sizeof(err)) == -1);
    snprintf(linkp, sizeof(linkp), "%s/frame-sym.png", out);
    CHECK(symlink(victim, linkp) == 0);
    CHECK(pc_frametarget_open(&t, root, linkp, err, sizeof(err)) == -1);
    CHECK(file_has(victim, "keep"));

    snprintf(sl, sizeof(sl), "%s/frame-linkdir", out);
    CHECK(symlink(out, sl) == 0);
    snprintf(tmpd, sizeof(tmpd), "build/out/frame-linkdir/x.png");
    CHECK(pc_frametarget_open(&t, root, tmpd, err, sizeof(err)) == -1);
    unlink(sl);

    CHECK(pc_frametarget_open(&t, root, "/tmp/outside.png", err, sizeof(err)) == -1);
    snprintf(tmpd, sizeof(tmpd), "%s/.pcout-reserved.png", out);
    CHECK(pc_frametarget_open(&t, root, tmpd, err, sizeof(err)) == -1);

    /* two spellings of one file are one destination */
    snprintf(file1, sizeof(file1), "%s/dup.png", out);
    snprintf(file2, sizeof(file2), "%s/./dup.png", out);
    files[0] = file1; files[1] = file2;
    CHECK(pc_frametargets_check(ts, 2, root, files, NULL, 0, &which, err, sizeof(err)) == -1 && which == 1);

    /* the destination is replaced by a symlink after the check: refused at publication, target untouched, no temp left */
    snprintf(p, sizeof(p), "%s/frame-changed.png", out);
    CHECK(pc_frametarget_open(&t, root, p, err, sizeof(err)) == 0);
    CHECK(symlink(victim, p) == 0);
    CHECK(pc_frametarget_write_with(&t, fill_png_cb, NULL, err, sizeof(err)) == -1);
    CHECK(file_has(victim, "keep") && no_tmp_names(out) == 1);
    unlink(p);

    snprintf(tmpd, sizeof(tmpd), "%s/build/../dup.png", root);
    CHECK(pc_frametarget_open(&t, root, tmpd, err, sizeof(err)) == -1);
}

/* ---- wav ---- */
static int wav_child_mode;
static void wav_sig_hook(int phase) {
    if ((wav_child_mode == 0 && phase == PC_WAV_TEST_BEFORE_APPEND) ||
        (wav_child_mode == 1 && phase == PC_WAV_TEST_AFTER_PUBLISH)) {
        raise(SIGTERM);
    }
}

static int wav_signal_child(const char *file, int mode) {
    PcWavOut *w;
    static s16 lr[2 * 3000];
    sigset_t set;

    signal(SIGTERM, SIG_DFL);
    sigemptyset(&set);
    sigaddset(&set, SIGTERM);
    sigprocmask(SIG_UNBLOCK, &set, NULL);
    pc_cardhost_install();
    w = pc_wav_open(root, file, err, sizeof(err));
    if (w == NULL) return 3;
    pc_wav_set_report(w, NULL);
    if (pc_wav_arm_signal(w) != 0) return 4;
    if (pc_wav_write(w, lr, 3000) != 3000u) return 5;
    wav_child_mode = mode;
    pc_wav_test_set_hook(w, wav_sig_hook);
    pc_wav_write(w, lr, 2000);
    return 6;
}

static int run_wav_signal(const char *file, int mode, int *status) {
    pid_t pid;
    *status = 0;
    fflush(stdout);
    fflush(stderr);
    pid = fork();
    if (pid == 0) _exit(wav_signal_child(file, mode) == 0 ? 0 : 3);
    if (pid < 0) return -1;
    if (waitpid(pid, status, 0) != pid) return -1;
    return 0;
}

static void test_wav(void) {
    PcWavOut *w;
    s16 lr[2 * 1000];
    char p[PATH_MAX], errp[PATH_MAX], linkp[PATH_MAX], victim[PATH_MAX], hdr[PC_WAV_HEADER_BYTES];
    struct stat st;
    FILE *f;
    int i, status = 0;
    unsigned char head[44];

    memset(lr, 0, sizeof(lr));
    for (i = 0; i < 2 * 1000; i++) lr[i] = (s16)(i * 13 - 5000);
    snprintf(p, sizeof(p), "%s/test.wav", out);
    w = pc_wav_open(root, p, err, sizeof(err));
    CHECK(w != NULL);
    if (w != NULL) {
        CHECK(pc_wav_write(w, lr, 100) == 100u);
        CHECK(pc_wav_close(w) == 0);
    }
    CHECK(stat(p, &st) == 0 && st.st_size == 44 + 400);
    f = fopen(p, "rb");
    CHECK(f != NULL);
    if (f != NULL) {
        CHECK(fread(head, 1, 44, f) == 44);
        fclose(f);
        CHECK(memcmp(head, "RIFF", 4) == 0 && memcmp(head + 8, "WAVE", 4) == 0 && u32le(head + 4) == 36 + 400 && u32le(head + 40) == 400);
    }
    CHECK(pc_wav_resolve(root, p, &(PcOutName){0}, err, sizeof(err)) == 0);
    snprintf(errp, sizeof(errp), "/tmp/outside.wav");
    CHECK(pc_wav_open(root, errp, err, sizeof(err)) == NULL);
    CHECK(pc_wav_open(root, "build/../x.wav", err, sizeof(err)) == NULL);
    CHECK(pc_wav_open(root, "build/out/.pcout-a.wav", err, sizeof(err)) == NULL);
    snprintf(linkp, sizeof(linkp), "%s/link.wav", out);
    CHECK(symlink(p, linkp) == 0);
    CHECK(pc_wav_open(root, linkp, err, sizeof(err)) == NULL);
    snprintf(victim, sizeof(victim), "%s/victim.wav", out);
    make_file(victim, "keep");
    snprintf(linkp, sizeof(linkp), "%s/hard.wav", out);
    CHECK(link(victim, linkp) == 0);
    CHECK(pc_wav_open(root, linkp, err, sizeof(err)) == NULL);
    CHECK(file_has(victim, "keep"));

    /* a write error stops the WAV and keeps the committed frames */
    snprintf(p, sizeof(p), "%s/error.wav", out);
    w = pc_wav_open(root, p, err, sizeof(err));
    CHECK(w != NULL);
    if (w != NULL) {
        pc_wav_set_report(w, NULL);
        pc_wav_test_fail_after(w, 100);
        CHECK(pc_wav_write(w, lr, 20) == 20u);
        CHECK(pc_wav_write(w, lr, 20) == 0u);
        CHECK(pc_wav_stopped(w) == 2 && pc_wav_messages(w) == 1u && pc_wav_data_bytes(w) == 80u);
        CHECK(pc_wav_close(w) == -1);
        CHECK(stat(p, &st) == 0 && st.st_size == 44 + 80);
    }

    /* the size limit */
    snprintf(p, sizeof(p), "%s/limit.wav", out);
    w = pc_wav_open(root, p, err, sizeof(err));
    CHECK(w != NULL);
    if (w != NULL) {
        pc_wav_set_report(w, NULL);
        pc_wav_test_set_limit(w, 4002u);
        CHECK(pc_wav_write(w, lr, 600) == 600u && pc_wav_write(w, lr, 600) == 400u);
        CHECK(pc_wav_stopped(w) == 1 && pc_wav_messages(w) == 1u && pc_wav_data_bytes(w) == 4000u);
        CHECK(pc_wav_close(w) == 0);
    }

    /* the signal finalizer runs from the card host's termination handler and updates the header (before and after append) */
    for (i = 0; i < 2; i++) {
        const char *name = i == 0 ? "build/out/sig_before.wav" : "build/out/sig_after.wav";
        unsigned want = i == 0 ? 12000u : (12000u + 1024u * 4u);
        snprintf(p, sizeof(p), "%s/sig_%s.wav", out, i == 0 ? "before" : "after");
        CHECK(run_wav_signal(name, i, &status) == 0);
        CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM);
        f = fopen(p, "rb");
        CHECK(f != NULL);
        if (f != NULL) {
            CHECK(fread(hdr, 1, 44, f) == 44);
            fclose(f);
            CHECK((unsigned)u32le((const unsigned char *)hdr + 40) == want);
            CHECK(stat(p, &st) == 0 && (unsigned long long)st.st_size >= 44ull + want);
        }
        CHECK(no_tmp_names(out) == 1);
    }
}

int main(int argc, char **argv) {
    char b[PATH_MAX], resolved[PATH_MAX];
    if (argc != 2) return 2;
    snprintf(root, sizeof(root), "%s", realpath(argv[1], resolved) != NULL ? resolved : argv[1]);
    snprintf(b, sizeof(b), "%s/build", root);
    mkdir(b, 0755);
    snprintf(out, sizeof(out), "%s/build/out", root);
    mkdir(out, 0755);
    test_finalizer();
    test_outpath();
    test_ramhash();
    test_framedump();
    test_wav();
    if (failures) {
        fprintf(stderr, "rt-fixture: FAIL (%d of %d checks)\n", failures, checks);
        return 1;
    }
    printf("rt-fixture: PASS (%d checks)\n", checks);
    return 0;
}
'''

RUNTIME_SOURCES = [
    "src/pc/runtime/outpath.c", "src/pc/runtime/ramhash.c", "src/pc/runtime/wav_out.c", "src/pc/runtime/finalizer.c",
    "src/pc/runtime/ps1ram.c", "tools/pc/arena_macho.S",
    "src/pc/card/card_host.c", "src/pc/card/card_path.c", "src/pc/card/mcd.c",
    "src/pc/gpu/framedump.c", "src/pc/gpu/png.c", "src/pc/cd/sha1.c",
]


def test_posix_runtime_services_fixture(tmp_path):
    root = tmp_path / "root"
    root.mkdir()
    exe = compile_fixture(tmp_path, "rt-fixture", RUNTIME_SOURCES, RUNTIME_FIXTURE)
    r = run([str(exe), str(root)], timeout=120)
    assert r.returncode == 0, (r.stdout, r.stderr)
    assert "rt-fixture: PASS" in r.stdout
    assert r.stderr == ""
    assert not list((root / "build" / "out").glob(".pcout-*"))


JEV_FIXTURE = r'''
#include "jev_link.h"
#include "mojislot.h"
#include "pad.h"
#include "runtime.h"
#include "taskrec.h"
#include "startscr.h"
#include "scene.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

s8 Game_stage;
s8 Stage_choice_group_by_stage[256];
s32 Stage_choice_words[4 * 0x80];
u8 D_800B56AC[0x20];
s16 D_800C1B6C;
u16 D_800C1B6E;
s8 D_800C1B62[0x20];
u8 Game_pending_chapter[0x20];
MojiSlot Moji_work[5];
u8 Hud_work[6 * 0x24];
u8 D_8009F108[16 * 0x3C0];
u32 D_800987E8;
u8 D_800C3580[4 * 0x5A4];
u8 D_8009CF88[32 * 0x10C];
u8 Pool_child_effect_records[16 * 0x10C];
u32 D_800987CC, Pool_child_effect_in_use;
u32 D_80098B20;
s32 Nearobj_target[16];
u8 D_800B51B0[2 * 0x5F4];
u8 D_800B5320[0x20];
s8 D_800C1B10[0x210];
s8 D_800C1B61[0x20];
s8 D_800C1B76[0x20], D_800C1B77[0x20], D_800C1B8C[0x20], D_800C1B8D[0x20];
TaskRec D_80098AA8;
s32 Game_zenny[16];
u8 Moji_scenario_short_list[0x20];

s32 Sce_flag_test(u32 n) { (void)n; return 0; }
u32 psyq_rand_calls(void) { return 0; }

u16 pc_pad_button_from_name(const char *name, size_t len) {
    return len == 5 && memcmp(name, "CROSS", 5) == 0 ? PC_PAD_CROSS : 0;
}
int pc_pad_script_add_pass(u32 pass, u16 mask, u32 hold, char *err, size_t err_size) {
    (void)pass; (void)mask; (void)hold; (void)err; (void)err_size;
    return 0;
}
PcPadSource pc_pad_set_source(PcPadSource source) { (void)source; return NULL; }

int main(int argc, char **argv) {
    PcJevOptions o;
    char err[512];
    u32 p;

    if (argc != 4) return 2;
    pc_jev_options_init(&o);
    o.log = "build/out/jev.log";
    o.state_fifo = argv[2];
    o.action_fifo = argv[3];
    o.from = 0;
    o.step = 1;
    o.wait_s = 5;
    if (pc_jev_start(&o, argv[1], err, sizeof(err)) != 0) {
        fprintf(stderr, "start: %s\n", err);
        return 3;
    }
    for (p = 0; p < 3; p++) {
        PcPassEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.pass = p;
        pc_jev_top(&ev);
    }
    return 0;
}
'''

JEV_SOURCES = ["src/pc/game/jev_link.c", "src/pc/runtime/outpath.c", "src/pc/runtime/ps1ram.c",
               "src/pc/runtime/finalizer.c", "tools/pc/arena_macho.S"]


def _read_fifo_line(fd, buf, timeout=5.0):
    deadline = time.monotonic() + timeout
    while b"\n" not in buf:
        left = deadline - time.monotonic()
        if left <= 0:
            raise TimeoutError(buf)
        r, _, _ = select.select([fd], [], [], left)
        if not r:
            continue
        chunk = os.read(fd, 4096)
        if not chunk:
            raise EOFError(buf)
        buf += chunk
    line, _, buf = buf.partition(b"\n")
    return line.decode(), buf


def test_jev_live_fifo_handshake(tmp_path):
    root = tmp_path / "root"
    (root / "build" / "out").mkdir(parents=True)
    state, action = tmp_path / "state.fifo", tmp_path / "action.fifo"
    os.mkfifo(state, 0o600)
    os.mkfifo(action, 0o600)
    exe = compile_fixture(tmp_path, "jev-fixture", JEV_SOURCES, JEV_FIXTURE)
    sfd = os.open(state, os.O_RDONLY | os.O_NONBLOCK)
    afd = os.open(action, os.O_RDWR)
    proc = subprocess.Popen([str(exe), str(root), str(state), str(action)], cwd=ROOT,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    buf = b""
    try:
        line, buf = _read_fifo_line(sfd, buf)
        assert line.startswith("S pass=0 cd=0 stage=0 ") and " flag1a=0 " in line
        os.write(afd, b"A CROSS 5\n")
        line, buf = _read_fifo_line(sfd, buf)
        assert line.startswith("S pass=1 cd=0 stage=0 ")
        os.write(afd, b"Q done\n")
        out, err = proc.communicate(timeout=5)
        assert proc.returncode == 0, (out, err)
        assert out.strip() == "pc_game: jev: ended at pass 1: player quit: done"
        assert err == ""
    finally:
        os.close(sfd)
        os.close(afd)
        if proc.poll() is None:
            proc.kill()
            proc.wait()
    lines = (root / "build" / "out" / "jev.log").read_text().splitlines()
    assert lines[0] == "jev 1 mode=live backend=pc"
    assert len([l for l in lines if l.startswith("S ")]) == 2
    assert "act pass=0 buttons=CROSS hold=5" in lines
    assert lines[-1].startswith("end pass=1 errors=0 midpass=0 reason=player_quit:_done ")


CARDTEST_STUB = r'''
#include "cd_drive.h"
#include <stdint.h>
static uint64_t now;
static PcCdTimeHook hook;
void pc_cd_advance(u32 ticks) { now += ticks; }
uint64_t pc_cd_now(void) { return now; }
PcCdTimeHook pc_cd_set_time_hook(PcCdTimeHook h) { PcCdTimeHook old = hook; hook = h; return old; }
'''

CARDTEST_SOURCES = [
    "src/pc/card/card_host.c", "src/pc/card/card_path.c", "src/pc/card/card_model.c", "src/pc/card/mcd.c",
    "src/pc/runtime/clock.c", "src/pc/runtime/coro.c", "src/pc/runtime/cpu_time.c", "src/pc/runtime/finalizer.c",
    "src/pc/runtime/missing.c", "src/pc/runtime/outpath.c", "src/pc/runtime/pad.c", "src/pc/runtime/pc_log.c", "src/pc/runtime/ps1ram.c",
    "src/pc/runtime/r4.c", "src/pc/runtime/sound_clock.c", "tools/pc/arena_macho.S",
    "src/pc/psyq/libapi.c", "src/pc/psyq/libcard.c", "src/pc/psyq/libetc.c", "src/pc/psyq/libkernel.c",
    "src/pc/cardtest/cardtest.c", "src/pc/cardtest/host_test.c", "src/pc/cardtest/model_test.c",
    "src/pc/cardtest/image.c", "src/pc/cardtest/replay.c",
]


def test_pc_cardtest_darwin_build_and_run(tmp_path):
    root = tmp_path / "cardroot"
    exe = compile_fixture(tmp_path, "pc_cardtest", CARDTEST_SOURCES, CARDTEST_STUB,
                          extra_flags=[f'-DPC_REPO_ROOT="{root}"'], dead_strip=False)
    r = run([str(exe)], timeout=120)
    assert r.returncode == 0, (r.stdout, r.stderr)
    assert "pc-cardtest: PASS" in r.stdout and "host side)" in r.stdout
    assert "FAIL" not in r.stdout + r.stderr
    assert all(line.startswith("pc-cardtest: note:") for line in r.stderr.splitlines()), r.stderr
