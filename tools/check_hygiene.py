#!/usr/bin/env python3
"""Keep game data, assembly and SDK files out of git (see docs/legal.md).

Usage:
  check_hygiene.py --staged     pre-commit: check the staged index
  check_hygiene.py --pre-push   pre-push: read "<lref> <lsha> <rref> <rsha>" lines on stdin
  check_hygiene.py --all        check every tracked file at HEAD

Two kinds of rule. The content rules (game-data dirs and extensions, asm, PS-X EXE header, binary, hex-literal
count, size) check every blob: in --pre-push every blob each pushed commit added or changed, so game data in a
historical commit is still refused. The layout rules (task hard logs under docs/hard/, the single naming files'
size now that their exception is gone, no tracked lane/session files or gitlinks at or under .team/, handoffs/ or HANDOFF.md) are about where files live today: --staged and --all apply them to every
file, --pre-push only to the tree of each pushed tip, never to historical commits (m7-pushhyg1). A historical blob
of docs/naming.md / docs/naming-log.md keeps the allowance it had before m7-namesplit1 (4 MiB each).

Uses only the standard library so it runs before the project venv exists.
"""
import argparse
import re
import subprocess
import sys
from pathlib import PurePosixPath

FORBIDDEN_DIRS = ("disks/", "extract/", "asm/", "assets/", "build/", "expected/", "bin/", ".venv/")
FORBIDDEN_EXTS = {
    ".chd", ".bin", ".cue", ".iso", ".img", ".exe", ".xa", ".str", ".tim", ".vab", ".sep",
    ".mcd", ".mcr", ".srm", ".gme", ".vmp", ".psv", ".sstate", ".state", ".dump", ".elf", ".o", ".a",
    ".mobileprovision", ".provisionprofile", ".p12", ".pfx", ".cer", ".p8", ".ipa", ".xcarchive",
}
FORBIDDEN_ARTIFACT_DIR_EXTS = {".xcarchive"}  # bundle folders whose contents must never be tracked
ASM_EXTS = {".s"}
ASM_ALLOWED_PREFIXES = ("tools/", "tests/")
BINARY_ALLOWED_EXTS = set()  # nothing yet; add deliberately, never for game-derived files
# Exact paths whose binary content is allowed (user 2026-11-28: the README banner, original fan art, not game data;
# user 2026-11-30: its full-size PNG master). Path by path, never by extension: a blanket .jpg/.png allowance would let
# extracted textures through.
BINARY_ALLOWED_PATHS = {"docs/images/banner.jpg", "docs/images/banner-full.png"}
MAX_BYTES = 512 * 1024
# Hand-written logs that only ever grow; still text-checked below, just allowed past MAX_BYTES.
# docs/naming.md and docs/naming-log.md are split per unit since m7-namesplit1 (docs/naming/, docs/naming-log/): no exception, so a
# merge that brought the old 3.3 MB single file back is refused here
# docs/claims.md keeps its 2 MiB while lane tips still hold the pre-archive table (m7-claimsarch1 moved its rows to the archive,
# append-only, which grows); drop it once every open lane has merged the move
# docs/commands.md is the growing hand-written command reference; it passed 512 KB on mml1-2.0, so allow 1 MiB
# config/ps1_metadata.us.json is the generated no-game-bytes symbol/address/size/tier snapshot (tools/pc/ps1_metadata.py)
MAX_BYTES_BY_PATH = {"docs/claims.md": 2 * 1024 * 1024, "docs/claims-archive.md": 4 * 1024 * 1024,
                     "docs/pc-playthrough.md": 2 * 1024 * 1024, "docs/commands.md": 1 * 1024 * 1024,
                     "config/ps1_metadata.us.json": 2 * 1024 * 1024,
                     "docs/images/banner-full.png": 3 * 1024 * 1024}  # the banner's PNG master (user 2026-11-30): 2.3 MiB
# Historical blobs only (--pre-push, commits before the tip): the single naming files' allowance before m7-namesplit1
# (329b255a2f removed `"docs/naming-log.md": 4 * 1024 * 1024, "docs/naming.md": 4 * 1024 * 1024`)
HISTORICAL_MAX_BYTES_BY_PATH = {**MAX_BYTES_BY_PATH, "docs/naming.md": 4 * 1024 * 1024,
                                "docs/naming-log.md": 4 * 1024 * 1024}
PSX_EXE_MAGIC = b"PS-X EXE\0"  # real headers are NUL-padded; plain text mentions are not
HEX_LITERAL = re.compile(rb"\b0x[0-9A-Fa-f]+\b")
MAX_HEX_LITERALS = 1024  # per C/H file, unless the file is marked DATA-OK
DATA_OK_MARKER = b"DATA-OK"
GITLINK_MODE = "160000"
# Local, gitignored lane and session files (CLAUDE.md "Sessions", docs/team.md): never tracked, even when force-added
# (m7-pubaudit1: two .team/ files slipped in with 6a65057b26). A layout rule: historical commits stay pushable.
LOCAL_ONLY_DIRS = (".team", "handoffs")
LOCAL_ONLY_FILES = ("HANDOFF.md",)
ZERO_SHA = "0" * 40


def git(*args, stdin=None):
    return subprocess.run(["git", *args], input=stdin, capture_output=True, check=True).stdout


def parse_raw_z(out):
    """Parse `git diff --raw -z --no-abbrev` output into (mode, sha, path) for added/changed files."""
    entries = []
    fields = out.split(b"\0")
    i = 0
    while i < len(fields) and fields[i]:
        meta = fields[i].decode().lstrip(":").split()
        status = meta[4]
        if status[0] in "RC":  # renames/copies carry source and destination paths
            path = fields[i + 2].decode()
            i += 3
        else:
            path = fields[i + 1].decode()
            i += 2
        if status[0] in "ACMRT":
            entries.append((meta[1], meta[3], path))
    return entries


def staged_entries():
    return parse_raw_z(git("diff", "--cached", "--raw", "-z", "--no-abbrev", "--diff-filter=ACMRT"))


def tree_entries(rev="HEAD"):
    entries = []
    for rec in git("ls-tree", "-r", "-z", rev).split(b"\0"):
        if rec:
            meta, path = rec.decode().split("\t", 1)
            mode, _type, sha = meta.split()
            entries.append((mode, sha, path))
    return entries


def push_lines(lines):
    """The (lsha, rsha) pairs of a pre-push stdin, skipping malformed lines and branch deletions."""
    pairs = []
    for line in lines:
        parts = line.split()
        if len(parts) != 4 or parts[1] == ZERO_SHA:
            continue
        pairs.append((parts[1], parts[3]))
    return pairs


def push_entries(pairs):
    """Every blob each pushed commit added or changed (content rules)."""
    entries = {}
    for lsha, rsha in pairs:
        if rsha == ZERO_SHA:
            revs = git("rev-list", lsha, "--not", "--remotes")
        else:
            revs = git("rev-list", f"{rsha}..{lsha}")
        for commit in revs.decode().split():
            out = git("diff-tree", "-r", "-m", "--root", "--no-commit-id", "--raw", "-z", "--no-abbrev", commit)
            for mode, sha, path in parse_raw_z(out):
                entries[(sha, path)] = (mode, sha, path)
    return list(entries.values())


def check_layout(mode, sha, path, sizes=True):
    """Layout rules: where a file lives and, with `sizes`, whether a file whose exception ended (the single naming
    files) is past MAX_BYTES today. --staged/--all pass sizes=False: check_entry's current limits refuse it already."""
    problems = []
    # Path rules first: they apply to gitlinks (mode 160000) too, so a submodule at .team, .team/x, handoffs[/x] or
    # HANDOFF.md is refused like a file (m7-pubaudit1fix1); only the size rule below needs a blob.
    parts = PurePosixPath(path).parts
    if parts[0] in LOCAL_ONLY_DIRS or path in LOCAL_ONLY_FILES:
        problems.append(f"is a local lane/session file (gitignored, never tracked); fix: git rm --cached {path}")
    if PurePosixPath(path).parent == PurePosixPath("docs") and PurePosixPath(path).match("hard-m7-*.md"):
        problems.append(f"hard logs belong in docs/hard/; fix: git mv {path} docs/hard/")
    if mode == GITLINK_MODE:
        return problems  # submodule pointer: no blob to size
    if sizes and path in HISTORICAL_MAX_BYTES_BY_PATH and path not in MAX_BYTES_BY_PATH:
        size = int(git("cat-file", "-s", sha))
        if size > MAX_BYTES:
            problems.append(f"is too large ({size} bytes > {MAX_BYTES}; its exception ended with the naming split)")
    return problems


def check_entry(mode, sha, path, limits=None):
    """Content rules; `limits` is the per-path size table (MAX_BYTES_BY_PATH unless a historical blob)."""
    problems = []
    if mode == GITLINK_MODE:
        return problems  # submodule pointer, no content here
    ext = PurePosixPath(path).suffix.lower()
    if path.startswith(FORBIDDEN_DIRS):
        problems.append("lives in a directory reserved for game data or generated files")
    if ext in FORBIDDEN_EXTS:
        problems.append(f"has a forbidden extension ({ext})")
    for part in PurePosixPath(path).parts:
        if PurePosixPath(part).suffix.lower() in FORBIDDEN_ARTIFACT_DIR_EXTS:
            problems.append(f"is inside a forbidden artifact folder ({part})")
            break
    if ext in ASM_EXTS and not path.startswith(ASM_ALLOWED_PREFIXES):
        problems.append("is assembly outside tools/ or tests/ (game asm must stay generated)")
    size = int(git("cat-file", "-s", sha))
    limit = (MAX_BYTES_BY_PATH if limits is None else limits).get(path, MAX_BYTES)
    if size > limit:
        problems.append(f"is too large ({size} bytes > {limit})")
        return problems
    data = git("cat-file", "blob", sha)
    if PSX_EXE_MAGIC in data:
        problems.append("contains a PlayStation executable header (PS-X EXE)")
    if b"\0" in data[:8192] and ext not in BINARY_ALLOWED_EXTS and path not in BINARY_ALLOWED_PATHS:
        problems.append("is a binary file")
    if ext in (".c", ".h") and DATA_OK_MARKER not in data:
        count = len(HEX_LITERAL.findall(data))
        if count > MAX_HEX_LITERALS:
            problems.append(f"has {count} hex literals (possible data dump); mark with DATA-OK if intended")
    return problems


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--staged", action="store_true")
    mode.add_argument("--pre-push", action="store_true")
    mode.add_argument("--all", action="store_true")
    args = ap.parse_args()

    if args.pre_push:
        pairs = push_lines(sys.stdin.read().splitlines())
        tips = {}
        for lsha, _rsha in pairs:
            for mode_, sha, path in tree_entries(lsha):
                tips[(sha, path)] = (mode_, sha, path)
        # content rules on every pushed blob (historical size table); layout rules (current sizes) on the tips' trees
        failures = [(path, p) for mode_, sha, path in push_entries(pairs)
                    for p in check_entry(mode_, sha, path, HISTORICAL_MAX_BYTES_BY_PATH)]
        failures += [(path, p) for mode_, sha, path in tips.values() for p in check_layout(mode_, sha, path)]
    else:
        entries = staged_entries() if args.staged else tree_entries()
        failures = [(path, p) for mode_, sha, path in entries
                    for p in check_layout(mode_, sha, path, sizes=False) + check_entry(mode_, sha, path)]
    if failures:
        print("check_hygiene: refusing, these files look like game data or generated output:", file=sys.stderr)
        for path, problem in failures:
            print(f"  {path}: {problem}", file=sys.stderr)
        print("See docs/legal.md. If this is a false positive, fix the rule in tools/check_hygiene.py.",
              file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
