# Mega Man Legends decompilation. See README.md and docs/PLAN.md.

VERSION  ?= us
VENV_PYTHON ?= $(firstword $(wildcard $(HOME)/.pyenv/versions/3.14.3/bin/python3) python3)
PYTHON   := .venv/bin/python
DISK_DIR := disks/$(VERSION)
CHD      := $(DISK_DIR)/MEGAMAN_LEGENDS.chd
BIN      := $(DISK_DIR)/MML.bin
CUE      := $(DISK_DIR)/MML.cue
EXTRACT  := extract/$(VERSION)
# ninja jobs: the units are small (cc1/as/ld), but the machine has frozen under -j24 builds before
JOBS     ?= 8
# shifted build (docs/shift.md, "Running a shifted build"): its own tree, pads from SEED (default 1) or given as PADS
SHIFT_DIR ?= build/$(VERSION)-shift
SHIFT_DEFAULT_SEED := 1
# non-matching build (docs/shift.md, "Non-matching build"): its own tree; SEED / PADS are optional and add pads on top
NONMATCHING_DIR ?= build/$(VERSION)-nonmatching
# host OS: Darwin selects the macOS PC build path (clang, Mach-O flags, no Linux-only functest/desktop steps)
HOST_OS := $(shell uname -s)
# macOS architecture (issue #24): arm64 (default), x86_64 or universal (arm64 + x86_64). MAC_ARCHS accepts the list spelling
# (`arm64 x86_64`, `arm64;x86_64` or `universal`). Each architecture uses its own build tree so slices never mix objects.
MAC_ARCH ?= arm64
MAC_ARCHS ?= $(MAC_ARCH)
MAC_SPEC := $(strip $(subst ;, ,$(MAC_ARCHS)))
ifeq ($(MAC_SPEC),arm64)
mac_arch := arm64
MAC_BUILD_DIR ?= build/pc
else ifeq ($(MAC_SPEC),x86_64)
mac_arch := x86_64
MAC_BUILD_DIR ?= build/pc-x86_64
else ifeq ($(MAC_SPEC),universal)
mac_arch := universal
MAC_BUILD_DIR ?= build/pc-universal
else ifneq ($(filter $(MAC_SPEC),arm64 x86_64 x86_64 arm64),)
mac_arch := universal
MAC_BUILD_DIR ?= build/pc-universal
else
$(error MAC_ARCH/MAC_ARCHS must be arm64, x86_64 or universal (got '$(MAC_ARCHS)'))
endif

.DEFAULT_GOAL := all

# Keep farm target names for MJS; refuse before any build starts.
ifneq ($(strip $(filter %-farm,$(MAKECMDGOALS)) $(if $(filter release-check,$(MAKECMDGOALS)),$(filter --farm,$(RELEASE_ARGS)))),)
ifneq ($(shell $(PYTHON) tools/farm_gate.py >/dev/null; echo $$?),0)
$(error farm target refused (MML_FARM=1 is required))
endif
endif
.PHONY: all configure disc check expected report progress progress-record clean help setup maspsx-patch tools tools-census extract verify hygiene mergetests-range redux smoke release-check pc-check pc mac mac-universal mac-app mac-test mac-smoke pc-game pc-ramhash pc-frame pc-test pc-test-quick pc-test-farm pc-test-quick-farm pc-vram pc-gte pc-cd pc-xa pc-data pc-gtelib pc-libsnd pc-sndcensus pc-libcard pc-card-image pc-gtemat pc-san pc-san-test pc-san-test-farm shift shift-check nonmatching nonmatching-check

help:
	@echo "make           configure.py (extracts overlay payloads, unpacks the archives, runs splat if needed, writes"
	@echo "               build.ninja) + ninja -j$(JOBS): build/$(VERSION)/{SLUS_006.03,ROCK_NEO.EXE}, the 44 overlay payloads"
	@echo "               build/$(VERSION)/ovl/*.bin and the 205 archives build/$(VERSION)/disc/CDDATA/DAT/*.BIN"
	@echo "make disc      build, then write the 2 EXEs + 205 archives into a copy of $(BIN): build/$(VERSION)/MML.{bin,cue}"
	@echo "               (EDC/ECC regenerated; ~10 s, writes ~0.5 GB, so it is not part of plain make)"
	@echo "make check     make disc, then sha1sum -c config/check.$(VERSION).sha1 and the rebuilt image's BIN + track 1 SHA-1"
	@echo "               against config/disc.$(VERSION).yaml (byte-identical rebuild; prints failures only), plus the -G tripwire:"
	@echo "               main's C compiled at -G64 too must not differ from -G32 (tools/gprobe.py), and the shift census (tools/absrefs.py):"
	@echo "               no more unrelocated addresses / fixed-address symbols than config/shift_acknowledged.$(VERSION).yaml lists"
	@echo "make shift     build a shifted tree (main moved by pads: SEED=N, default $(SHIFT_DEFAULT_SEED), or PADS=RO,TEXT,DATA,SDATA,BSS, not both;"
	@echo "               MODE=object (default for a seed: a pad before every input statement of main's link script, per object and section)"
	@echo "               or MODE=section (default for PADS: a pad before each of the five sections)) in SHIFT_DIR=$(SHIFT_DIR): configure.py"
	@echo "               --build-dir + ninja; the default build is untouched. ~0.5 GB with its disc"
	@echo "make shift-check  make shift, then (stopping at the first failure): the count assertion (what the fixups patched = the tree's census"
	@echo "               = config/shift_acknowledged.$(VERSION).yaml), the tree's disc, and tools/smoke.py on it. make exits 2 on any failure; the last"
	@echo "               line names the step and its status (smoke: setup error = exit 2, failure = exit 1)"
	@echo "make nonmatching  build a tree whose main is compiled with -DNON_MATCHING (every FUNCTIONAL function is C) in NONMATCHING_DIR=$(NONMATCHING_DIR):"
	@echo "               the layout comes from the code sizes that change (tools/shift.py ld --nonmatching), on top of SEED=N / PADS=... if given"
	@echo "               (per-object pads only: MODE=section is refused); LOGO and the overlays are built as the matching build does"
	@echo "make nonmatching-check  make nonmatching, then the three steps of shift-check (count assertion with the overlay and EXE size checks,"
	@echo "               disc, smoke); same exit codes and one summary line"
	@echo "make expected  build the objdiff targets: expected/$(VERSION)/**.o (original code per C file) + objdiff.json"
	@echo "make report    objdiff-cli progress report over objdiff.json -> build/$(VERSION)/report.json"
	@echo "make progress  functions and bytes per category and tier (ASM / FUNCTIONAL / MATCHING / FAKEMATCH); prints only"
	@echo "make progress-record  the same, and appends a dated row to docs/progress.csv"
	@echo "make clean     remove build/$(VERSION), expected/, build.ninja and the ninja logs (keeps asm/)"
	@echo "make setup     git hooks, submodules (+ maspsx patches), Python venv with pinned tools"
	@echo "make maspsx-patch  apply tools/maspsx-patches/*.patch to the maspsx submodule (idempotent)"
	@echo "make tools     download pinned compilers/objdiff into bin/, build dumpsxiso/mkpsxiso"
	@echo "make extract   CHD -> BIN/CUE, verify hashes, extract the disc's files into $(EXTRACT)/disc"
	@echo "make verify    re-check the disc image and extracted files"
	@echo "make hygiene   check every tracked file against docs/legal.md"
	@echo "make smoke     make disc, then boot build/$(VERSION)/MML.cue headless in PCSX-Redux (interpreter) and check it reaches the title,"
	@echo "               the New Game menu and the first stage, then stays alive 450 frames with no CPU exception (tools/smoke.py,"
	@echo "               redux/boot_smoke.lua; ~1-2 min, needs make redux; not part of make check; see docs/emulator.md)"
	@echo "make pc-check  host gcc -m64 -DVERSION_PC syntax check of every PC-built C file (not LOGO) with -Werror on int<->pointer casts,"
	@echo "               plus the PC lint (PS1 address literals, OT-mask literals, pointer-bearing externs; tools/pc/pc_check.py,"
	@echo "               config/pc_lint_acknowledged.yaml), then the whole-tree prototype check of the game units (tools/xdeclcheck.py"
	@echo "               --all --no-pc, about 4 s, known sites in config/xdecl_allow.txt), then the signidx report (tools/pc/signidx.py: u32 index with a signed term) and the nullslot report (tools/pc/nullslot.py: PS1_P follow with no null test); needs a built tree; not part of make or make check"
	@echo "make pc        the native PC build in build/pc/ (needs make and make tools first): configure_pc.py writes build/pc/build.ninja, then ninja"
	@echo "               under nice -j$(PC_JOBS) builds SDL3 (static, first time only; minutes), the PC objects and archives, the data-symbol"
	@echo "               linker input and the test programs build/pc/pc_selftest, build/pc/pc_gputest, build/pc/pc_gpusoft, build/pc/pc_gtetest, build/pc/pc_cdtest, build/pc/pc_xatest and build/pc/pc_xaplay, and the game program build/pc/pc_game (links the closure: stubs for the asm functions); not part of make, make check, make tools or ci_local.sh"
	@echo "make mac       the macOS (Darwin) PC build: configure_pc.py selects Apple clang/clang++ and Mach-O flags, then ninja (no Linux-only"
	@echo "               functest_mjs.py --prepare-checkout, pc_functest or XDG desktop entry; Linux/Windows output is unchanged)"
	@echo "               MAC_ARCH=arm64 (default) | x86_64 | universal (MAC_ARCHS='arm64 x86_64' is the same as universal); build trees"
	@echo "               build/pc (arm64), build/pc-x86_64, build/pc-universal (per-slice arm64/x86_64 sub-trees lipo'd together)"
	@echo "make mac-universal  the universal arm64+x86_64 macOS build (build/pc-universal/pc_game, release/pc_game and signed .app bundle)"
	@echo "make mac-app   the macOS .app bundle (build/pc/Mega Man Legends.app; MAC_ARCH=universal -> build/pc-universal/Mega Man Legends.app):"
	@echo "               tools/pc/macos_app.py copies the release pc_game when present else pc_game, writes Info.plist and AppIcon.icns from"
	@echo "               the project's icon generator, validates the requested slice architecture, and ad-hoc signs it when codesign is"
	@echo "               available (MAC_APP_VERSION, MAC_APP_ARGS pass --version/options; macOS only)"
	@echo "make mac-test  the macOS runtime/unit test group: pytest over the Darwin build/runtime/unit suites (Mach-O arena, ucontext"
	@echo "               runtime, POSIX services and pc_cardtest, SDL3 runtime, launcher, metadata, app bundle/dist, runner); no disc or"
	@echo "               PS1 artifacts; tests needing optional tools skip; MAC_TEST_ARGS='...' passes pytest options; macOS only)"
	@echo "make mac-smoke  headless boot smoke on macOS with a built build/pc/pc_game and your own disc via tools/pc/mac_smoke.py -> game_run.py:"
	@echo "               DISC=PATH (CUE/BIN or CHD; also MML_DISC), PRESS=\"MOMENT BUTTON[,HOLD]\", PRESS_FILE=FILE, FRAMES=N, TIMEOUT=S, TRACE=1,"
	@echo "               DUMP=\"...\", LOG=FILE, MAC_SMOKE_ARGS='...'; outputs under build/; needs make mac first; macOS only)"
	@echo "make ios-sim / ios-device   the iOS arm64 build (issue #25; iOS 16+, static SDL3/libchdr/ImGui, Metal presenter): configure_pc.py"
	@echo "               --platform ios --ios-sdk iphonesimulator|iphoneos --build-dir build/ios-sim|build/ios-device, then ninja -j\$$PC_JOBS;"
	@echo "               MAC_METADATA-like snapshot via IOS_METADATA (default config/ps1_metadata.us.json); macOS/Xcode only)"
	@echo "make ios-app / ios-device-app   the iOS .app bundle (build/ios-sim/Mega Man Legends.app or build/ios-device/...):"
	@echo "               tools/pc/ios_app.py writes Info.plist/PkgInfo, copies pc_game and the .metallibs, generates the original"
	@echo "               app icon/launch assets/Assets.car, validates the arm64 Mach-O/icon/metallibs, and ad-hoc signs when"
	@echo "               codesign is available (IOS_APP_VERSION, IOS_APP_ARGS pass --version/options; macOS only)"
	@echo "make ios-device-signed / ios-device-ipa / ios-device-check   device signing with YOUR Apple team/profile (never committed):"
	@echo "               tools/pc/ios_device.py sign --identity IOS_SIGN_IDENTITY --profile IOS_PROFILE|IOS_PROFILE_UUID [IOS_TEAM]"
	@echo "               [IOS_BUNDLE_ID] -> build/ios-device/signed/ (IOS_IPA also packages an .ipa); ios-device-check validates"
	@echo "               the unsigned bundle; make ios-device-install installs a signed app on IOS_DEVICE_UDID via devicectl"
	@echo "make ios-device-checklist / ios-check-sim / ios-check-device   repeatable validation checklist + bounded perf/log runner:"
	@echo "               tools/pc/ios_device_check.py ([IOS_SIM_UDID], [IOS_DEVICE_UDID], [DISC=...], IOS_CHECK_ARGS='...'; data under build/)"
	@echo "make dist-windows   the Windows release zip (DIST_VERSION=... overrides)"
	@echo "make dist-linux     the Linux release archive build/dist/mml-pc-<version>-linux-x86_64.tar.gz (DIST_VERSION=... overrides)"
	@echo "make dist-macos     the macOS release zip build/dist/mml-pc-<version>-macos-arm64.zip (MAC_ARCH=universal ->"
	@echo "               -macos-universal.zip; macOS only; DIST_VERSION=... and DIST_MACOS_ARGS='--sign-identity ID'/'--no-sign' override)"
	@echo "make dist-macos-universal  make dist-macos MAC_ARCH=universal (universal arm64+x86_64 zip)"
	@echo "make release-check replay documented release milestones headless (RELEASE_ARGS='--farm' for one farm job)"
	@echo "make pc-game   build build/pc/pc_game and run it under a timeout on the disc image (tools/pc/game_run.py: it loads ROCK_NEO.EXE from disks/us/MML.cue);"
	@echo "               prints where it stopped (a pc_missing_func/pc_missing_lib stub; any other end is a failure; no image: skipped, exit 2);"
	@echo "               DUMP=\"300 600\" also writes the display area at those vblanks as build/pc/frames/vblank<N>.png (PNG, game output: stays under build/);"
	@echo "               pc_game --window (by hand, never automated) opens the SDL3 window: docs/pc-port.md, \"Video\""
	@echo "               needs make, make tools and make extract first; not part of make, make check or ci_local.sh"
	@echo "make pc-frame     pc_game --dump-at moments compared with Redux's display area at the same game moment (tools/pc/redux_frame.py, needs make redux)"
	@echo "make pc-launcher-demo  build the SDL3/ImGui launcher demo; make pc-launcher-test runs its headless smoke test"
	@echo "make install-desktop   install the launcher's desktop entry and icon in ~/.local/share (Linux only; make uninstall-desktop removes them)"
	@echo "make pc-ramhash  pc_game --ramhash build/pc/ramhash/pc.json compared with build/pc/ramhash/redux.json (tools/pc/redux_ramhash.py, needs make redux)"
	@echo "               over the checkpoints both reached (tools/pc/ramhash_run.py); not part of make, make check or ci_local.sh"
	@echo "make pc-test-farm / pc-san-test-farm / pc-test-quick-farm: RETIRED; use *-mjs for committed HEAD or local targets"
	@echo "make pc-test-mjs / pc-test-quick-mjs / pc-san-test-mjs  clean committed HEAD on MJS"
	@echo "make pc-test-quick  make pc, the same runtime programs as pc-test, then only the changed and the fast functions of pc_functest (~1 min"
	@echo "               instead of ~7; the last functest line names what was skipped); iterate with this, run make pc-test before a merge"
	@echo "make pc-test   make pc, then run the self-test (address translation, arena, generated symbols, SDL3 headless), the GPU test"
	@echo "               (link macros, ClearOTag/ClearOTagR/DrawOTag, the OT walker) and the software-GPU test (GP0/GP1, rasterizer, VRAM,"
	@echo "               an OT scene; prints its VRAM checksum), the GTE test (hand-derived register and command cases) and the CD test (a synthetic disc"
	@echo "               image: cue parser, drive model, XA routing, ISO 9660; no game data), the XA decoder test (hand-derived sound groups, the CdMix matrix, the path through the"
	@echo "               CD layer), the SDL3 XA player on SDL's dummy audio driver, the clock-and-pad test (virtual vsync clock, VSync, pad buffers; synthetic"
	@echo "               image) and the SDL3 pad-input test (M6 exit test 5: key events and a virtual gamepad, dummy video driver); one summary line each"
	@echo "make pc-cd     M6 exit test 3: ROCK_NEO.EXE read by LBA from disks/us/MML.cue (and build/us/MML.cue) through the CD HLE, SHA-1 checked,"
	@echo "               text loaded into ps1ram, two main data symbols read through syms.ld (tools/pc/cd_check.py; needs make extract and make;"
	@echo "               not part of make, make check, make pc-test or ci_local.sh)"
	@echo "make pc-xa     M6 exit test 4: every (file, channel) of XA1812E.XA decoded through the CD layer equals the Python reference sample for sample, on"
	@echo "               disks/us/MML.cue (and build/us/MML.cue); WAVs under build/pc/xa/ (tools/pc/xa_check.py; needs make extract and make;"
	@echo "               not part of make, make check, make pc-test or ci_local.sh)"
	@echo "make pc-data   M6 exit test 6: archives of CDDATA/DAT read from disks/us/MML.cue (and build/us/MML.cue) through the CD HLE, their chunks loaded into"
	@echo "               ps1ram, the C walks (PS1_P) equal tools/pc/datawalk.py line for line, one stage archive plus --all (tools/pc/data_check.py; needs"
	@echo "               make extract and make; not part of make, make check, make pc-test or ci_local.sh)"
	@echo "make pc-gtelib  rsin and rcos with ROCK_NEO.EXE's text in ps1ram on 36,876 inputs against a reference read from the extracted EXE's table (tools/pc/gtelib_check.py;"
	@echo "               needs make extract and make; not part of make, make check, make pc-test)"
	@echo "make pc-libsnd  the libsnd/libspu stubs' returns against the original library's recorded ones (tools/pc/libsnd_check.py; needs the probe's file"
	@echo "               build/pc/libsnd/libsnd.json from tools/pc/redux_libsnd.py; not part of make, make check, make pc-test)"
	@echo "make pc-sndcensus  every VAB and SEP of the extracted disc through the native libsnd (D9 S16: tools/sound_census.py --join, then"
	@echo "               pc_sndtest --census; figures under build/pc/sndcensus/; needs make extract; not part of make, make check, make pc-test)"
	@echo "make pc-libcard  the memory-card HLE's returns, end vectors and waits against the retained Redux captures of tools/pc/redux_libcard.py, step by step,"
	@echo "               with the acknowledged differences of config/pc_libcard_acknowledged.yaml (tools/pc/libcard_check.py; needs make and the captures in"
	@echo "               build/pc/libcard and build/pc/libcard-old; builds only pc_cardtest; not part of make, make check, make pc-test)"
	@echo "make pc-card-image  the memory-card images across Redux's BIOS and the HLE, both directions, with six negative controls (tools/pc/card_image_check.py;"
	@echo "               needs make and the captures xout/xin/xinbadsum/xinbadsize in build/pc/libcard; never runs Redux; not part of make, make check, make pc-test)"
	@echo "make pc-gtemat  the libgte matrix and light HLEs against the original library in Redux, per function (tools/pc/gtemat_check.py; needs make, make extract,"
	@echo "               make redux; not part of make, make check, make pc-test)"
	@echo "make pc-san   the PC build with ASan+UBSan in build/pc-san/ (configure_pc.py --sanitize; every test and check program, SDL3 shared with build/pc and not"
	@echo "               instrumented; nice -j$(PC_JOBS)); not part of make, make check or ci_local.sh's default"
	@echo "make pc-san-test  make pc-san, then tools/pc/san_test.py: 12 negative controls (11 the sanitizers must stop, none must pass), every make pc-test program, the GTE replay"
	@echo "               (equal to the normal build's), the pc-cd/pc-xa/pc-data programs and the sanitized pc_game (scripted path) on the disc image and on the CHD when present; ~410 s (pc_functest runs one function per process, PC_JOBS at once); last line pc-san: PASS/FAIL"
	@echo "make redux     build PCSX-Redux + OpenBIOS from source into bin/ (30-60 min, needs apt"
	@echo "               packages; tools/build_redux.sh, pins in tools/redux.lock; see docs/emulator.md)"

all: configure
	ninja -j$(JOBS)

configure:
	$(PYTHON) configure.py --version $(VERSION)

disc: all
	ninja -j$(JOBS) disc

# objdiff targets: the original code of each C file as an object (tools/expected.py), expected/ + objdiff.json
expected: configure
	ninja -j$(JOBS) expected

# objdiff's progress report over objdiff.json (build/us/report.json); base = the current build
report: all expected
	bin/objdiff-cli report generate -p . -f json-pretty -o build/$(VERSION)/report.json

# tier (ASM/FUNCTIONAL/MATCHING/FAKEMATCH) counts per category (tools/progress.py); progress-record also appends
# a dated row to docs/progress.csv
progress: expected
	$(PYTHON) tools/progress.py --version $(VERSION)

progress-record: expected
	$(PYTHON) tools/progress.py --version $(VERSION) --write

# --quiet: only the files that differ are named ("<path>: FAILED"); a pass is one summary line each.
# The image check hashes the rebuilt BIN and its first track_sectors sectors; a mismatch names the
# differing sectors and the files holding them. The -G tripwire (tools/gprobe.py) compiles main's C files a second time
# at -G64 and fails on any function or data symbol that differs from the -G32 object, until it is acknowledged
# in config/compilers.yaml (docs/compiler.md, "-G for the main EXE"). The shift tripwire (tools/absrefs.py) fails when a
# reference that would not follow a shift of main (a numeric address in code or data, a symbol with a fixed address)
# is more numerous than config/shift_acknowledged.<version>.yaml lists (docs/shift.md).
check: disc
	@rc=0; \
	sha1sum -c --quiet config/check.$(VERSION).sha1 \
		&& echo "make check: all $$(grep -c . config/check.$(VERSION).sha1) files byte-identical (EXEs, payloads, archives)" || rc=1; \
	$(PYTHON) tools/disc/verify.py --version $(VERSION) --bin build/$(VERSION)/MML.bin --quiet || rc=1; \
	if out=$$(ninja -j$(JOBS) gprobe 2>&1); then $(PYTHON) tools/gprobe.py --version $(VERSION) --summary || rc=1; \
	else echo "$$out"; rc=1; fi; \
	$(PYTHON) tools/absrefs.py --version $(VERSION) --check --summary || rc=1; \
	$(PYTHON) tools/pc/functest_names.py || rc=1; \
	$(PYTHON) tools/dataclash.py --version $(VERSION) || rc=1; \
	$(PYTHON) tools/dualentry.py --version $(VERSION) --quiet || rc=1; \
	if ! head=$$(git rev-parse --verify -q HEAD 2>/dev/null); then echo "make check: no CHECK line (no git HEAD)"; \
	elif ! st=$$(git status --porcelain --untracked-files=no 2>/dev/null); then echo "make check: no CHECK line (git status failed)"; \
	elif [ -n "$$st" ]; then echo "make check: no CHECK line (tracked tree dirty)"; \
	else echo "CHECK HEAD $$head exit $$rc"; fi; \
	exit $$rc

# SHIFT_CHECK_ARGS: extra options for `tools/shift.py check`, for tests only (e.g. --ack FILE, a copy of the acknowledged list)
SHIFT_CHECK_ARGS ?=
# SEED and PADS are mutually exclusive; the options for configure.py, evaluated only by the shift targets
# MODE: `object` (a pad before every input statement of main's link script: the default for a seed) or `section` (a pad before each
# of the five sections: the default for PADS, whose five numbers are then the sections' pads; with MODE=object PADS pads each
# section's first input)
shift_mode = $(if $(filter-out object section,$(or $(MODE),$(if $(PADS),section,object))),$(error MODE must be object or section),$(or $(MODE),$(if $(PADS),section,object)))
shift_opt = $(if $(PADS),$(if $(SEED),$(error SEED and PADS are mutually exclusive: give one),--shift-pads '$(PADS)'),--shift-seed $(or $(SEED),$(SHIFT_DEFAULT_SEED))) --shift-mode $(shift_mode)
shift_desc = $(if $(PADS),pads $(PADS),seed $(or $(SEED),$(SHIFT_DEFAULT_SEED))) ($(shift_mode) mode)

# another seed in the same SHIFT_DIR rebuilds what depends on the pads (the shift_ld edge's command changes, so ninja reruns
# it and everything downstream: lists, objects' links, census, fixups, payloads); nothing else is rebuilt
shift:
	$(PYTHON) configure.py --version $(VERSION) --build-dir $(SHIFT_DIR) $(shift_opt)
	ninja -f $(SHIFT_DIR)/build.ninja -j$(JOBS)

# the three steps of shift-check; overridable so a test can stand in for them (a stub that exits 1 or 2), never in real use
SHIFT_CHECK_CMD ?= $(PYTHON) tools/shift.py check --version $(VERSION) --build-dir $(SHIFT_DIR) $(SHIFT_CHECK_ARGS)
SHIFT_DISC_CMD  ?= ninja -f $(SHIFT_DIR)/build.ninja -j$(JOBS) disc
SHIFT_SMOKE_CMD ?= $(PYTHON) tools/smoke.py --cue $(SHIFT_DIR)/MML.cue --elf $(SHIFT_DIR)/main.elf

# each step: capture its status first, print the FAIL line naming the step and that status, and leave with it (GNU make itself
# exits 2 on any failed recipe, so the last line is what tells the steps apart; smoke.py exits 2 for a setup error, 1 for a failure)
shift-check: shift
	@$(SHIFT_CHECK_CMD); rc=$$?; \
	if [ $$rc -ne 0 ]; then echo "make shift-check: $(shift_desc): FAIL (count assertion, exit $$rc)"; exit $$rc; fi
	@$(SHIFT_DISC_CMD); rc=$$?; \
	if [ $$rc -ne 0 ]; then echo "make shift-check: $(shift_desc): FAIL (disc, exit $$rc)"; exit $$rc; fi
	@$(SHIFT_SMOKE_CMD); rc=$$?; \
	if [ $$rc -eq 2 ]; then echo "make shift-check: $(shift_desc): FAIL (smoke setup error, exit 2)"; exit 2; \
	elif [ $$rc -ne 0 ]; then echo "make shift-check: $(shift_desc): FAIL (smoke, exit $$rc)"; exit $$rc; fi
	@echo "make shift-check: $(shift_desc): PASS (count assertion, disc, smoke)"

# the non-matching tree: --nonmatching with the per-object pads of SEED / PADS when one is given (none: zero pads)
nm_mode = $(if $(filter-out object,$(MODE)),$(if $(MODE),$(error MODE=$(MODE): a non-matching build is laid out per input; only MODE=object applies),),)
nm_opt = $(nm_mode)--nonmatching $(if $(PADS),$(if $(SEED),$(error SEED and PADS are mutually exclusive: give one),--shift-pads '$(PADS)' --shift-mode object),$(if $(SEED),--shift-seed $(SEED) --shift-mode object))
nm_desc = non-matching$(if $(PADS), + pads $(PADS),$(if $(SEED), + seed $(SEED)))

nonmatching:
	$(PYTHON) configure.py --version $(VERSION) --build-dir $(NONMATCHING_DIR) $(nm_opt)
	ninja -f $(NONMATCHING_DIR)/build.ninja -j$(JOBS)

NONMATCHING_CHECK_CMD ?= $(PYTHON) tools/shift.py check --version $(VERSION) --build-dir $(NONMATCHING_DIR) $(SHIFT_CHECK_ARGS)
NONMATCHING_DISC_CMD  ?= ninja -f $(NONMATCHING_DIR)/build.ninja -j$(JOBS) disc
NONMATCHING_SMOKE_CMD ?= $(PYTHON) tools/smoke.py --cue $(NONMATCHING_DIR)/MML.cue --elf $(NONMATCHING_DIR)/main.elf

nonmatching-check: nonmatching
	@$(NONMATCHING_CHECK_CMD); rc=$$?; \
	if [ $$rc -ne 0 ]; then echo "make nonmatching-check: $(nm_desc): FAIL (count assertion, exit $$rc)"; exit $$rc; fi
	@$(NONMATCHING_DISC_CMD); rc=$$?; \
	if [ $$rc -ne 0 ]; then echo "make nonmatching-check: $(nm_desc): FAIL (disc, exit $$rc)"; exit $$rc; fi
	@$(NONMATCHING_SMOKE_CMD); rc=$$?; \
	if [ $$rc -eq 2 ]; then echo "make nonmatching-check: $(nm_desc): FAIL (smoke setup error, exit 2)"; exit 2; \
	elif [ $$rc -ne 0 ]; then echo "make nonmatching-check: $(nm_desc): FAIL (smoke, exit $$rc)"; exit $$rc; fi
	@echo "make nonmatching-check: $(nm_desc): PASS (count assertion, disc, smoke)"

clean:
	rm -rf build/$(VERSION) expected build.ninja objdiff.json .ninja_log .ninja_deps

setup:
	git config core.hooksPath .githooks
	tools/maspsx-patch.sh revert
	git submodule update --init --recursive
	tools/maspsx-patch.sh apply
	$(VENV_PYTHON) -m venv .venv
	$(PYTHON) -m pip install -q --upgrade pip
	$(PYTHON) -m pip install -q -r requirements.txt

maspsx-patch:
	tools/maspsx-patch.sh apply

tools:
	python3 tools/fetch.py
	cmake -S tools/mkpsxiso -B bin/.build/mkpsxiso -DCMAKE_BUILD_TYPE=Release > /dev/null
	nice -n 19 cmake --build bin/.build/mkpsxiso --parallel 8 > /dev/null
	cp bin/.build/mkpsxiso/dumpsxiso bin/.build/mkpsxiso/mkpsxiso bin/

tools-census: tools
	python3 tools/fetch.py --census

extract: $(BIN)
	$(PYTHON) tools/disc/verify.py --version $(VERSION)
	bin/dumpsxiso -q -l -x $(EXTRACT)/disc -s $(EXTRACT)/disc.xml $(CUE)
	$(PYTHON) tools/disc/verify.py --version $(VERSION) --files

$(BIN): $(CHD)
	chdman extractcd -i $(CHD) -o $(CUE) -ob $(BIN)

verify:
	$(PYTHON) tools/disc/verify.py --version $(VERSION) --files

# the pytest selection mergetip.sh makes at the merge, run on this tree for the range BASE..HEAD (docs/commands.md, "make mergetests-range";
# m7-harden8 r1, t303: a lane farm test does not run it). Committed changes only (git diff --cached BASE); the stored test times come from
# the main checkout's .team/orch/pytest-times.tsv (MT_TIMES overrides), without them only the changed test files would run.
# BASE compare (m7-mergebase1, user ruling 2026-12-14): it passes when the tip adds no failure over BASE (the same selection run at BASE
# in the same job; docs/mergetests-known-failures.md); MT_STRICT=1 fails on any failing selected test, as before
MT_TIMES ?= $(firstword $(wildcard .team/orch/pytest-times.tsv $(shell git worktree list --porcelain 2>/dev/null | sed -n '1s/^worktree //p')/.team/orch/pytest-times.tsv))
mergetests-range:
	@test -n "$(BASE)" || { echo "usage: make mergetests-range BASE=<rev> [MT_ARGS=--dry-run] [MT_STRICT=1]"; exit 2; }
	nice $(PYTHON) tools/orch/mergetests.py --base $(BASE) $(if $(MT_TIMES),--times $(MT_TIMES)) $(if $(MT_STRICT),,--base-compare --known docs/mergetests-known-failures.md) $(MT_ARGS) < /dev/null

# python3 supports hand-run make hygiene before make setup has created the venv.
hygiene:
	@if [ -x $(PYTHON) ]; then $(PYTHON) tools/devicelint.py --split-includes; else echo "make hygiene: no $(PYTHON), split-includes skipped"; fi
	@if [ -x $(PYTHON) ]; then $(PYTHON) tools/check_hygiene.py --all; else python3 tools/check_hygiene.py --all; fi
	@if [ -x $(PYTHON) ]; then $(PYTHON) tools/claimslint.py; else python3 tools/claimslint.py; fi
	@if [ -x $(PYTHON) ]; then $(PYTHON) tools/fakematch.py --check; else echo "make hygiene: no $(PYTHON), tools/fakematch.py --check skipped"; fi
	@if [ -x $(PYTHON) ]; then $(PYTHON) tools/mml_temp.py run pytest $(PYTHON) -m pytest tests/test_ramhash_mask.py -q; else echo "make hygiene: no $(PYTHON), tests/test_ramhash_mask.py skipped"; fi
	@if [ -x $(PYTHON) ]; then $(PYTHON) tools/pc/chain_table.py --check; else echo "make hygiene: no $(PYTHON), tools/pc/chain_table.py --check skipped"; fi
	@if [ -x $(PYTHON) ]; then $(PYTHON) tools/pc/untested_functional.py --check; else echo "make hygiene: no $(PYTHON), tools/pc/untested_functional.py --check skipped"; fi
	@if [ -x $(PYTHON) ]; then $(PYTHON) tools/callsitelint.py; else python3 tools/callsitelint.py; fi

# the PC side must compile and keep the portability rules (tools/pc/pc_check.py), and every function declaration of the game
# units must agree with the function's real signature on x86-64 (tools/xdeclcheck.py --all --no-pc; the known sites, each
# with its reason, in config/xdecl_allow.txt); not part of make check
pc-check:
	$(PYTHON) tools/pc/windows_lint.py
	$(PYTHON) tools/pc/pc_check.py
	$(PYTHON) tools/xdeclcheck.py --all --no-pc --allow config/xdecl_allow.txt
	$(PYTHON) tools/pc/signidx.py
	$(PYTHON) tools/pc/nullslot.py

# the native build (docs/pc-port.md): never part of make, make check, make tools or tools/ci_local.sh. SDL3 is built by it,
# niced and with at most 16 jobs (16 since 2026-10-22, the new 16-core CPU, one job per physical core; 12 from 2026-10-09 when the RAM became 62 GiB; a big parallel build froze the old 31 GiB machine; the cap is
# fixed on purpose, and tools/pc/jobs.py, which the Python tools read, must agree: tests/test_configure_pc.py checks it).
# `make PC_JOBS=N` lowers it and is CLAMPED to 1..PC_JOBS_MAX: above the cap becomes the cap, 0, empty, several words or a
# non-number become 1 (never unlimited, never above 16). The clamped value is the one definition every -j$(PC_JOBS) line uses
# (`override` on the cap and on every helper too, so no command-line or `make -e` environment value can bypass it) and is exported, so the SDL3 build, which runs inside
# ninja, gets the same N.
override PC_JOBS_MAX := 16
override _pc_jobs_valid := 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16
override _pc_strip0 = $(if $(filter 0%,$(1)),$(call _pc_strip0,$(patsubst 0%,%,$(1))),$(1))
override _pc_nodigits = $(subst 0,,$(subst 1,,$(subst 2,,$(subst 3,,$(subst 4,,$(subst 5,,$(subst 6,,$(subst 7,,$(subst 8,,$(subst 9,,$(1)))))))))))
override _pc_jobs_in := $(call _pc_strip0,$(strip $(PC_JOBS)))
ifeq ($(origin PC_JOBS),undefined)
override PC_JOBS := $(PC_JOBS_MAX)
else ifneq ($(word 2,$(_pc_jobs_in)),)
override PC_JOBS := 1
else ifeq ($(_pc_jobs_in),)
override PC_JOBS := 1
else ifneq ($(strip $(call _pc_nodigits,$(_pc_jobs_in))),)
override PC_JOBS := 1
else ifneq ($(filter $(_pc_jobs_in),$(_pc_jobs_valid)),)
override PC_JOBS := $(_pc_jobs_in)
else
override PC_JOBS := $(PC_JOBS_MAX)
endif
export PC_JOBS
# The MJS checkout preparation is Linux-only; on Darwin `make pc` and `make mac` only configure (Darwin branch) and build.
ifeq ($(HOST_OS),Darwin)
PC_PREPARE =
else
PC_PREPARE = $(PYTHON) tools/pc/functest_mjs.py --prepare-checkout
endif
pc:
ifneq ($(strip $(PC_PREPARE)),)
	$(PC_PREPARE)
endif
	$(PYTHON) tools/pc/configure_pc.py
	nice -n 19 ninja -f build/pc/build.ninja -j$(PC_JOBS)

# macOS PC build: use the committed metadata snapshot when present (no Linux matching tree needed), otherwise fall back to
# configure_pc.py's default matching-tree ELF path.
MAC_METADATA ?= config/ps1_metadata.us.json
mac:
	$(PYTHON) tools/pc/configure_pc.py --arch $(mac_arch) --build-dir $(MAC_BUILD_DIR) $(if $(wildcard $(MAC_METADATA)),--metadata $(MAC_METADATA))
	nice -n 19 ninja -f $(MAC_BUILD_DIR)/build.ninja -j$(PC_JOBS)

.PHONY: dist-macos
# The macOS .app bundle (issue #14): Contents/MacOS/pc_game, Contents/Info.plist, Contents/Resources/AppIcon.icns,
# Contents/PkgInfo under build/pc/Mega Man Legends.app. The tool prefers the release program when present, uses the project's
# own desktop icon drawing, and ad-hoc signs the bundle when codesign is installed; no game data here. Release packaging,
# third-party notices and the README are `make dist-macos` (tools/pc/dist.py --platform macos, issue #15).
# The macOS runtime/unit test group (issue #13): Darwin build/runtime unit tests plus direct clang fixtures and pc_cardtest,
# none needing a disc, PS1 build artifacts or game data; optional tools (SDL3 pkg-config, clang++) skip inside the tests.
MAC_TEST_TESTS ?= tests/test_pc_build_macos.py tests/test_pc_macho_arena.py tests/test_pc_runtime_macos.py \
	 tests/test_pc_posix_macos.py tests/test_pc_sdl_macos.py tests/test_pc_launcher_macos.py \
	 tests/test_pc_macos_app.py tests/test_pc_macos_dist.py tests/test_pc_metadata.py tests/test_pc_metadata_wiring.py \
	 tests/test_configure_pc.py tests/test_chd_input.py tests/test_pc_macos_entrypoints.py \
	 tests/test_pc_presenter.py tests/test_pc_metal_macos.py \
	 tests/test_pc_gpu_front.py tests/test_pc_gpu_metal.py tests/test_pc_gte_vertices.py \
	 tests/test_pc_temporal.py tests/test_pc_flicker.py tests/test_pc_cap_policy.py tests/test_pc_log.py tests/test_pc_ios.py \
	 tests/test_pc_ios_device.py tests/test_pc_ios_check.py tests/test_pc_motion.py tests/test_pc_settings.py
IOS_METADATA ?= config/ps1_metadata.us.json
IOS_APP_VERSION ?=
IOS_APP_ARGS ?=
IOS_DEVICE_APP ?= build/ios-device/Mega Man Legends.app
IOS_SIGNED_DIR ?= build/ios-device/signed
IOS_SIGNED_APP ?= $(IOS_SIGNED_DIR)/Mega Man Legends.app
IOS_IPA ?= build/ios-device/Mega Man Legends.ipa
IOS_SIGN_IDENTITY ?=
IOS_TEAM ?=
IOS_PROFILE ?=
IOS_PROFILE_UUID ?=
IOS_BUNDLE_ID ?=
IOS_DEVICE_UDID ?=
IOS_SIM_UDID ?=
DISC ?=
IOS_CHECK_ARGS ?=
IOS_DEVICE_SIGN_ARGS ?=
IOS_INSTALL_ARGS ?=
.PHONY: ios-sim ios-device ios-app ios-device-app ios-device-signed ios-device-ipa ios-device-check \
	ios-device-signed-check ios-device-install ios-device-checklist ios-check-sim ios-check-device
ifeq ($(HOST_OS),Darwin)
mac-app: mac
	$(PYTHON) tools/pc/macos_app.py --arch $(mac_arch) --build-dir $(MAC_BUILD_DIR) --out $(MAC_BUILD_DIR) $(if $(MAC_APP_VERSION),--version '$(MAC_APP_VERSION)') $(MAC_APP_ARGS)
# Universal arm64+x86_64 build: an isolated per-architecture slice build then lipo; also builds and signs the universal .app.
mac-universal:
	$(PYTHON) tools/pc/configure_pc.py --arch universal --build-dir build/pc-universal $(if $(wildcard $(MAC_METADATA)),--metadata $(MAC_METADATA))
	nice -n 19 ninja -f build/pc-universal/build.ninja -j$(PC_JOBS)
	$(PYTHON) tools/pc/macos_app.py --arch universal --build-dir build/pc-universal --out build/pc-universal $(if $(MAC_APP_VERSION),--version '$(MAC_APP_VERSION)') $(MAC_APP_ARGS)
# The macOS release zip (issue #15): build the release program, the .app bundle via tools/pc/macos_app.py, third-party
# notices from the Mach-O link map (tools/pc/notices.py --platform macos), LICENSE and README-FIRST.txt, all checked and packed
# deterministically by tools/pc/dist.py. Developer ID signing/notarization is the release owner's; no keys here.
dist-macos: mac
	$(PYTHON) tools/pc/dist.py --platform macos --arch $(mac_arch) $(if $(DIST_VERSION),--version $(DIST_VERSION)) $(DIST_MACOS_ARGS)
# Convenience alias: the universal arm64+x86_64 macOS release zip (make dist-macos MAC_ARCH=universal).
dist-macos-universal: mac-universal
	$(PYTHON) tools/pc/dist.py --platform macos --arch universal $(if $(DIST_VERSION),--version $(DIST_VERSION)) $(DIST_MACOS_ARGS)
# macOS test and smoke entry points (issue #13): see docs/commands.md, "macOS support".
mac-test:
	$(PYTHON) -m pytest -q $(MAC_TEST_TESTS) $(MAC_TEST_ARGS)
# Headless boot smoke: preflight the user's CUE/BIN/CHD and the built pc_game, then run game_run.py; no build, no game data.
mac-smoke:
	$(PYTHON) tools/pc/mac_smoke.py $(if $(filter-out build/pc,$(MAC_BUILD_DIR)),--program '$(MAC_BUILD_DIR)/pc_game') $(if $(DISC),--disc '$(DISC)') $(if $(PRESS),--press $(PRESS)) $(if $(PRESS_FILE),--press-file '$(PRESS_FILE)') $(if $(FRAMES),--frames $(FRAMES)) $(if $(TIMEOUT),--timeout $(TIMEOUT)) $(if $(LOG),--log '$(LOG)') $(if $(TRACE),--trace-state) $(if $(DUMP),--dump $(DUMP)) $(MAC_SMOKE_ARGS)
# iOS (issue #25): simulator and device arm64 builds in build/ios-sim and build/ios-device, then the .app bundle.
ios-sim:
	$(PYTHON) tools/pc/configure_pc.py --platform ios --ios-sdk iphonesimulator --build-dir build/ios-sim $(if $(wildcard $(IOS_METADATA)),--metadata $(IOS_METADATA))
	nice -n 19 ninja -f build/ios-sim/build.ninja -j$(PC_JOBS)
ios-device:
	$(PYTHON) tools/pc/configure_pc.py --platform ios --ios-sdk iphoneos --build-dir build/ios-device $(if $(wildcard $(IOS_METADATA)),--metadata $(IOS_METADATA))
	nice -n 19 ninja -f build/ios-device/build.ninja -j$(PC_JOBS)
ios-app: ios-sim
	$(PYTHON) tools/pc/ios_app.py --platform simulator --build-dir build/ios-sim $(if $(IOS_APP_VERSION),--version '$(IOS_APP_VERSION)') $(IOS_APP_ARGS)
ios-device-app: ios-device
	$(PYTHON) tools/pc/ios_app.py --platform device --build-dir build/ios-device $(if $(IOS_APP_VERSION),--version '$(IOS_APP_VERSION)') $(IOS_APP_ARGS)
ios-device-signed: ios-device-app
	@test -n "$(IOS_SIGN_IDENTITY)" || (echo "ios-device-signed: set IOS_SIGN_IDENTITY='Apple Development: Name (TEAMID)'" >&2; exit 2)
	@test -n "$(IOS_PROFILE)$(IOS_PROFILE_UUID)" || (echo "ios-device-signed: set IOS_PROFILE=/path/to.mobileprovision or IOS_PROFILE_UUID=UUID" >&2; exit 2)
	$(PYTHON) tools/pc/ios_device.py sign --app '$(IOS_DEVICE_APP)' --out '$(IOS_SIGNED_DIR)' \
		--identity '$(IOS_SIGN_IDENTITY)' $(if $(IOS_PROFILE),--profile '$(IOS_PROFILE)') \
		$(if $(IOS_PROFILE_UUID),--profile-uuid '$(IOS_PROFILE_UUID)') $(if $(IOS_TEAM),--team '$(IOS_TEAM)') \
		$(if $(IOS_BUNDLE_ID),--bundle-id '$(IOS_BUNDLE_ID)') $(IOS_DEVICE_SIGN_ARGS)
ios-device-ipa: ios-device-signed
	$(PYTHON) tools/pc/ios_device.py ipa '$(IOS_SIGNED_APP)' --out '$(IOS_IPA)'
ios-device-check: ios-device-app
	$(PYTHON) tools/pc/ios_app.py --check '$(IOS_DEVICE_APP)'
ios-device-signed-check:
	$(PYTHON) tools/pc/ios_device.py check '$(IOS_SIGNED_APP)'
ios-device-install: ios-device-signed-check
	@test -n "$(IOS_DEVICE_UDID)" || (echo "ios-device-install: set IOS_DEVICE_UDID=<devicectl UDID or device name>" >&2; exit 2)
	$(PYTHON) tools/pc/ios_device.py install --device '$(IOS_DEVICE_UDID)' --app '$(IOS_SIGNED_APP)' $(IOS_INSTALL_ARGS)
ios-device-checklist:
	$(PYTHON) tools/pc/ios_device_check.py list
ios-check-sim:
	@test -n "$(IOS_SIM_UDID)" || (echo "ios-check-sim: set IOS_SIM_UDID=<Simulator UDID>" >&2; exit 2)
	$(PYTHON) tools/pc/ios_device_check.py run --simulator '$(IOS_SIM_UDID)' $(if $(DISC),--disc '$(DISC)') $(IOS_CHECK_ARGS)
ios-check-device:
	@test -n "$(IOS_DEVICE_UDID)" || (echo "ios-check-device: set IOS_DEVICE_UDID=<devicectl UDID or device name>" >&2; exit 2)
	$(PYTHON) tools/pc/ios_device_check.py run --device '$(IOS_DEVICE_UDID)' --app '$(IOS_SIGNED_APP)' $(IOS_CHECK_ARGS)
else
mac-app:
	@echo "mac-app: macOS-only (builds Mega Man Legends.app)" >&2; exit 2
mac-universal:
	@echo "mac-universal: macOS-only (builds the universal arm64+x86_64 Mega Man Legends.app)" >&2; exit 2
dist-macos:
	@echo "dist-macos: macOS-only (packages Mega Man Legends.app)" >&2; exit 2
dist-macos-universal:
	@echo "dist-macos-universal: macOS-only (packages the universal Mega Man Legends.app)" >&2; exit 2
mac-test:
	@echo "mac-test: macOS-only (runs the Darwin runtime/unit test group; use make pc-test on Linux)" >&2; exit 2
mac-smoke:
	@echo "mac-smoke: macOS-only (headless boot smoke with a built pc_game on macOS)" >&2; exit 2
ios-sim ios-device ios-app ios-device-app ios-device-signed ios-device-ipa ios-device-check \
ios-device-signed-check ios-device-install ios-device-checklist ios-check-sim ios-check-device:
	@echo "ios-*: macOS-only (iOS Simulator/device builds need Xcode on macOS)" >&2; exit 2
endif

# The Windows build from Linux (m7-wincfg1; docs/pc-windows.md, "Building"): MinGW-w64, standalone (no `make pc` needed; `make` and
# `make tools` are). WIN_DIR: the folder on the Windows PC (default C:\MML1\mml): `make win` builds for it (PC_REPO_ROOT),
# `make win-run` copies to it. `make win-check` cross-compiles only (no PC); `make win-run` needs the PC and `make pc` (the Linux log).
.PHONY: win win-check win-run
win:
	MML_WIN_DIR='$(WIN_DIR)' tools/pc/win/win_check.sh --build
win-check:
	MML_WIN_DIR='$(WIN_DIR)' tools/pc/win/win_check.sh
win-run: win
	$(PYTHON) tools/pc/win/run_remote.py --no-build --tests --game $(if $(WIN_DIR),--dir '$(WIN_DIR)')

# The desktop entry and icons (GNOME's dock name and icon for the launcher) into the user's own
# ~/.local/share (XDG_DATA_HOME): the user runs it once; the build itself installs nothing.
.PHONY: install-desktop uninstall-desktop
ifeq ($(HOST_OS),Darwin)
install-desktop uninstall-desktop:
	@echo "install-desktop: Linux-only (macOS has no XDG desktop entry)" >&2; exit 2
else
install-desktop: pc
	$(PYTHON) tools/pc/install_desktop.py

uninstall-desktop:
	$(PYTHON) tools/pc/install_desktop.py --uninstall
endif

.PHONY: pc-launcher-demo pc-launcher-test
pc-launcher-demo:
	$(PYTHON) tools/pc/configure_pc.py
	nice -n 19 ninja -f build/pc/build.ninja -j$(PC_JOBS) build/pc/pc_launcher_demo

pc-launcher-test: pc-launcher-demo
	$(PYTHON) tools/mml_temp.py run --timeout 30 pc build/pc/pc_launcher_demo --test
	$(PYTHON) tools/pc/configure_pc.py --sanitize
	nice -n 19 ninja -f build/pc-san/build.ninja -j$(PC_JOBS) build/pc-san/pc_launcher_demo
	$(PYTHON) tools/mml_temp.py run --timeout 30 pc build/pc-san/pc_launcher_demo --test
	cmp tools/imgui/LICENSE.txt build/pc/LICENSE.imgui.txt

# The release archive (docs/release-audit-1.0.md, "Release procedure"): build/dist/mml-pc-<version>-linux-x86_64.tar.gz with
# pc_game (the release program build/pc/release/pc_game: no PC_REPO_ROOT, no debug sections; dist.py refuses it, or any member,
# holding the checkout's root or the builder's home directory; m7-relpath1), THIRD_PARTY_NOTICES.txt (tools/pc/notices.py, from the link map), LICENSE and README-FIRST.txt, nothing else;
# DIST_VERSION=1.0 overrides the version (default: the v*-linux tag on HEAD, else dev-<sha>). Needs `make tools` (the pinned licence texts).
.PHONY: dist-linux
dist-linux: pc
	$(PYTHON) tools/pc/dist.py $(if $(DIST_VERSION),--version $(DIST_VERSION))

.PHONY: dist-windows
dist-windows: win
	$(PYTHON) tools/pc/dist.py --platform windows $(if $(DIST_VERSION),--version $(DIST_VERSION))

# The launcher tests and packaged notice gate the release milestone replay.
release-check: pc-launcher-test
	$(PYTHON) tools/pc/release_check.py $(RELEASE_ARGS)

# the game program (docs/pc-port.md, "Closure"): builds build/pc/pc_game (it links the static SDL3, so the SDL3 build comes first, minutes the first time, though SDL video is initialised only with --window) and runs it under a timeout; while main is mostly asm it ends at
# a closure stub, `pc_missing_func: <name> ...` or `pc_missing_lib: <name> ...`, which is printed (any other end is a failure); never part of make or make check
# DUMP="300 600": also write the display area at those vblanks as build/pc/frames/vblank<N>.png (tools/pc/game_run.py --dump)
# PRESS="cd:9+400 START": a scripted pad press at a game moment (game_run.py --press; docs/pc-port.md, "Scripted input"); TRACE=1: --trace-state;
# FRAMES=N: the frame bound (game_run.py --frames; a scripted run with none gets the bound that reaches its press, see "Scripted input")
pc-game:
	$(PYTHON) tools/pc/configure_pc.py
	nice -n 19 ninja -f build/pc/build.ninja -j$(PC_JOBS) build/pc/pc_game
	$(PYTHON) tools/pc/game_run.py $(if $(DUMP),--dump $(DUMP)) $(if $(PRESS),--press $(PRESS)) $(if $(TRACE),--trace-state) $(if $(FRAMES),--frames $(FRAMES))

# the boot-rung RAM comparison's PC side (docs/pc-port.md, "Boot-rung RAM comparison"): pc_game --ramhash build/pc/ramhash/pc.json, compared
# with build/pc/ramhash/redux.json (tools/pc/redux_ramhash.py writes it; needs make redux) over the checkpoints both reached
pc-ramhash:
	$(PYTHON) tools/pc/configure_pc.py
	nice -n 19 ninja -f build/pc/build.ninja -j$(PC_JOBS) build/pc/pc_game
	$(PYTHON) tools/pc/ramhash_run.py

# the same-moment frame comparison (docs/pc-port.md, "Same-moment frames"): tools/pc/redux_frame.py (Redux, no input; needs make redux and make disc)
# writes build/pc/frame/redux.json when absent or older than config/pc_frame_moments.yaml (REDUX=1 forces it), then pc_game --dump-at is run
# and compared (tools/pc/frame_run.py); a moment the PC does not reach yet is PENDING. A moment with `card:` runs from a card the PC makes
# (tools/pc/frame_card.py, cached under build/pc/frame/cards/); `redux_frame.py --current` asks for a new reference when that card changed
pc-frame:
	$(PYTHON) tools/pc/configure_pc.py
	nice -n 19 ninja -f build/pc/build.ninja -j$(PC_JOBS) build/pc/pc_game
	@if [ -n "$(REDUX)" ] || [ ! -f build/pc/frame/redux.json ] || [ config/pc_frame_moments.yaml -nt build/pc/frame/redux.json ] || [ redux/frame_probe.lua -nt build/pc/frame/redux.json ] || ! $(PYTHON) tools/pc/redux_frame.py --current; then $(PYTHON) tools/pc/redux_frame.py || exit $$?; fi
	$(PYTHON) tools/pc/frame_run.py

# the runtime programs of pc-test and pc-test-quick (one list, so the quick tier never runs fewer suites than the full run)
define PC_RUNTIME_TESTS
	build/pc/pc_selftest
	build/pc/pc_gputest
	build/pc/pc_gpusoft
	build/pc/pc_gtetest
	build/pc/pc_cdtest
	build/pc/pc_xatest
	build/pc/pc_xaplay --dummy $$(cat build/pc/xatest-work/play.args)
	build/pc/pc_padtest
	build/pc/pc_padinput
	build/pc/pc_datatest
	build/pc/pc_libgtetest
	build/pc/pc_threadtest
	$(PYTHON) tools/mml_temp.py run pc build/pc/pc_sndtest
	build/pc/pc_sputest
	build/pc/pc_videotest
	$(PYTHON) tools/mml_temp.py run --timeout 30 pc build/pc/pc_launcher_demo --test
endef

# An existing MJS tip/CI job uses the explicit in-job backend. Scheduler
# clients run on the submitting host; jobs never submit or wait for children.
pc-test: pc
	$(PC_RUNTIME_TESTS)
	nice -n 19 $(PYTHON) tools/pc/functest_farm.py $(if $(MJS_NODE)$(MJS_JOB_ID),--local) -j $(PC_JOBS)
	build/pc/pc_cardtest

# the quick tier (docs/commands.md, "make pc-test-quick"): the same runtime programs, then only part of pc_functest's functions (the changed ones and the
# fast ones; the last line says how many were skipped). Not a substitute for pc-test before a merge or a commit that touches PC code or tests.
pc-test-quick: pc
	$(PC_RUNTIME_TESTS)
	nice -n 19 $(PYTHON) tools/pc/functest_farm.py $(if $(MJS_NODE)$(MJS_JOB_ID),--local) -j $(PC_JOBS) --quick
	build/pc/pc_cardtest

# the function tests on the compute farm (docs/commands.md, "make pc-test-farm"): the same runtime programs and pc_cardtest here, pc_functest's functions in
# jobs through MJS (tools/pc/functest_farm.py, the same verdict rules). --local-in-window is a legacy, inert flag.
# Dirty, MJS-unavailable or custom-binary host submissions stop with NO VERDICT / exit 2; report the MJS gap.
pc-test-farm: pc
	$(PC_RUNTIME_TESTS)
	nice -n 19 $(PYTHON) tools/pc/functest_farm.py $(if $(MJS_NODE)$(MJS_JOB_ID),--local) --local-in-window
	build/pc/pc_cardtest

# --local-in-window remains legacy and inert; dirty / MJS-unavailable / custom-binary host cases stop with NO VERDICT / exit 2.
# the quick tier on the farm (docs/commands.md, "make pc-test-quick-farm"): pc-test-quick's selection (functest_select.py), its functions in farm jobs
pc-test-quick-farm: pc
	$(PC_RUNTIME_TESTS)
	nice -n 19 $(PYTHON) tools/pc/functest_farm.py $(if $(MJS_NODE)$(MJS_JOB_ID),--local) --quick --local-in-window
	build/pc/pc_cardtest

# the ASan+UBSan tree (docs/pc-port.md, "Sanitizers"): every PC object and link instrumented, SDL3 shared with build/pc; never part of make,
# make check or tools/ci_local.sh's default run (its --pc step runs pc-san-test)
pc-san:
	$(PYTHON) tools/pc/configure_pc.py --sanitize
	nice -n 19 ninja -f build/pc-san/build.ninja -j$(PC_JOBS)

pc-san-test: pc-san
	$(PYTHON) tools/pc/san_test.py --functest-jobs $(PC_JOBS)

# --functest-local-in-window is legacy and inert; dirty / MJS-unavailable / custom-binary host cases stop with NO VERDICT / exit 2.
# pc-san-test with pc_functest's functions on the compute farm (the rest, the negative controls and the disc checks included, runs here)
pc-san-test-farm: pc-san
	$(PYTHON) tools/pc/san_test.py --functest-farm --functest-local-in-window

# the software GPU's VRAM against PCSX-Redux's, scene by scene (docs/pc-redux.md, "Comparing with PCSX-Redux"): needs make redux;
# builds only the scene exporter (no SDL3); never part of make, make check, make pc-test or tools/ci_local.sh
pc-vram:
	$(PYTHON) tools/pc/configure_pc.py
	nice -n 19 ninja -f build/pc/build.ninja -j$(PC_JOBS) build/pc/pc_gpusoft
	$(PYTHON) tools/pc/redux_vram.py

# the PC GTE against PCSX-Redux's, vector by vector (docs/pc-port.md, "GTE", "Measured against PCSX-Redux"): needs make redux; the runner
# itself rebuilds pc_gtetest (no SDL3; nice, -j16) before judging; never part of make, make check, make pc-test or tools/ci_local.sh
pc-gte:
	$(PYTHON) tools/pc/configure_pc.py
	$(PYTHON) tools/pc/redux_gte.py

# M6 exit test 3: ROCK_NEO.EXE read by LBA from the disc image through the CD HLE, SHA-1 checked, text loaded into ps1ram, two main data
# symbols read through syms.ld (docs/pc-port.md, "CD layer"): needs make extract and make (and make disc for the second image); builds
# only pc_cdcheck (no SDL3); never part of make, make check, make pc-test or tools/ci_local.sh
pc-cd:
	$(PYTHON) tools/pc/configure_pc.py
	$(PYTHON) tools/pc/cd_check.py

# M6 exit test 4: every (file, channel) of XA1812E.XA decoded through the CD layer by the C decoder equals tools/pc/xa_ref.py's PCM, sample for
# sample, on disks/us/MML.cue (and build/us/MML.cue), plus a WAV per stream under build/pc/xa/ for the listen (docs/pc-port.md, "CD layer", "XA"):
# needs make extract and make; builds only pc_xacheck (no SDL3); never part of make, make check, make pc-test or tools/ci_local.sh
pc-xa:
	$(PYTHON) tools/pc/configure_pc.py
	$(PYTHON) tools/pc/xa_check.py

# M6 exit test 6: the chunk loader and the C walks over IDX/EBD (and the other five) against tools/pc/datawalk.py on the disc image (docs/pc-data-model.md,
# "Data model", "The C walk"): needs make extract; builds only pc_datacheck (no SDL3); never part of make, make check, make pc-test or tools/ci_local.sh
pc-data:
	$(PYTHON) tools/pc/configure_pc.py
	$(PYTHON) tools/pc/data_check.py

# the library's real sine/cosine table (docs/pc-port.md, "libgte set-up and libsys"): rsin and rcos on 36,876 inputs, with ROCK_NEO.EXE's text in ps1ram,
# against a reference read from the extracted EXE's table at run time; needs make extract and make; builds only pc_libgtetest (no SDL3); never
# part of make, make check, make pc-test
pc-gtelib:
	$(PYTHON) tools/pc/configure_pc.py
	$(PYTHON) tools/pc/gtelib_check.py

# the libsnd/libspu stubs against the original library's recorded returns (docs/pc-port.md, "libsnd/libspu stubs"): replays the game's calls from
# build/pc/libsnd/libsnd.json (tools/pc/redux_libsnd.py writes it; needs make redux) through pc_sndtest --replay, then the bank replay (D9 S12,
# information only: the real sequencer on the extracted disc's VABs and score against the recorded key masks; skipped with a reason when they
# cannot be rebuilt); then D9 S21's R5 (tools/pc/libsnd_bgm.py: build/pc/libsnd-bgm/libsnd.json replayed, and the live pc_game run of
# config/pc_r5_bgm.press against it when make pc built pc_game; a SKIP without the recording); builds only pc_sndtest (no SDL3); never part
# of make, make check, make pc-test
pc-libsnd:
	$(PYTHON) tools/pc/configure_pc.py
	$(PYTHON) tools/pc/libsnd_check.py
	$(PYTHON) tools/pc/libsnd_bgm.py

# D9 S16, the census (docs/sound-d9-plan.md, S16): every VAB and SEP occurrence of the extracted disc through the native libsnd; the join list
# (tools/sound_census.py --join: extents, counts, names) into pc_sndtest --census, which reads the archives under extract/ and writes figures only
# to build/pc/sndcensus/census.txt; needs make extract; builds only pc_sndtest (no SDL3); never part of make, make check, make pc-test
pc-sndcensus:
	$(PYTHON) tools/pc/configure_pc.py
	nice -n 19 ninja -f build/pc/build.ninja -j$(PC_JOBS) build/pc/pc_sndtest
	@mkdir -p build/pc/sndcensus
	$(PYTHON) tools/sound_census.py --join > build/pc/sndcensus/join.txt
	build/pc/pc_sndtest --census build/pc/sndcensus/join.txt extract/us/disc/CDDATA/DAT build/pc/sndcensus/census.txt

# the memory-card HLE against the retained Redux captures (docs/pc-card.md, "Memory card", "T5: replay check"): every variant's plan played through
# pc_cardtest --libcard-replay, judged against the logs with the acknowledged list; builds only pc_cardtest (no SDL3); never part of make, make check, make pc-test
pc-libcard:
	$(PYTHON) tools/pc/configure_pc.py
	$(PYTHON) tools/pc/libcard_check.py

# the memory-card images across Redux's BIOS and the HLE, both directions, with negative controls (docs/pc-card.md, "T6: images across"): the cards of
# the retained Redux captures xout/xin/xinbadsum/xinbadsize through pc_cardtest --card-image and tools/pc/mcd_ref.py; never runs Redux; never part of make,
# make check, make pc-test
pc-card-image:
	$(PYTHON) tools/pc/configure_pc.py
	$(PYTHON) tools/pc/card_image_check.py

pc-gtemat:
	$(PYTHON) tools/pc/configure_pc.py
	$(PYTHON) tools/pc/gtemat_check.py

redux:
	tools/build_redux.sh

# boot smoke test (tools/smoke.py): the rebuilt image must boot to the first stage in PCSX-Redux. Too slow for make check.
smoke: disc
	$(PYTHON) tools/smoke.py --cue build/$(VERSION)/MML.cue --elf build/$(VERSION)/main.elf

# MJS builds and tests only the clean committed HEAD; no local build prerequisite.
.PHONY: pc-test-mjs pc-test-quick-mjs pc-san-test-mjs
pc-test-mjs pc-test-quick-mjs pc-san-test-mjs:
	$(PYTHON) tools/mjs/suite.py $(patsubst %-mjs,%,$@)
