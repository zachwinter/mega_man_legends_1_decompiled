# Legal and hygiene rules

This project rebuilds Mega Man Legends' code from scratch as C. It must never contain or distribute the
game itself. These rules apply to every commit, human- or AI-written.

## Never in git
- Game bytes of any kind: disc images, extracted files, executables, overlays, textures, models, audio,
  video, RAM/VRAM dumps, emulator save states and memory cards.
- Generated assembly (`asm/`) or anything produced by splitting the game's binaries.
- Sony Psy-Q SDK files (headers, libraries, objects). Our `include/psyq/*.h` are written from public
  documentation (e.g. psx-spx) and observed usage.
- BIOS images, retail (e.g. the user's `Scph7001.bin` in the ignored `bin/pcsx-redux/`) or OpenBIOS.
- Leaked Capcom material of any kind. Names from the leftover source excerpts published by TCRF may be used
  for naming only (cite them in `docs/naming.md`); never paste them.
- Code, configs or scripts from `ChrisNonyminus/mml1`: it has no license. It may be used as a reference for
  facts (addresses, formats) only.
- Signing identities, certificates, private keys, provisioning profiles and packaged device builds (`.p12`,
  `.cer`, `.p8`, `.mobileprovision`, `.provisionprofile`, `.ipa`, `.xcarchive`): the device workflow reads the
  user's own profile/identity from the Mac and writes signed artifacts under ignored `build/`; none are committed
  (`.gitignore` and `tools/check_hygiene.py` refuse those extensions and paths inside `.xcarchive` bundles).
- iOS app icon/launch assets: generated at bundle build time from the project's own `pc_desktop_icon_pixels`
  (`src/pc/sdl/app_identity.c`); no game art or third-party art is embedded or committed (original project work
  under the MIT license).
- `lab313ru/psx_psyq_signatures` (used by `tools/psyq_sigs.py`/`tools/psyq_detect.py`, docs/PLAN.md 1.4
  item 2): it has no license either (no `LICENSE`/`COPYING` file, no license text in its README, GitHub
  reports `license: null`). Same rule as `ChrisNonyminus/mml1`: kept only as a pinned download in `bin/`
  (sha256-verified via `tools/tools.lock`, gitignored, never committed), used for facts only -- the
  committed outputs (`config/symbols.us.*.psyq.txt`, `docs/psyq.md`) hold only names, addresses, sizes,
  counts and SDK version labels derived from it, never its signature byte data.

## How it is enforced
- `.gitignore` excludes `disks/ extract/ asm/ assets/ build/ expected/ bin/ .venv/` and game file types.
- `.githooks/pre-commit` and `.githooks/pre-push` run `tools/check_hygiene.py`, which rejects game-data
  paths and extensions, binaries (exceptions by exact path: `docs/images/banner.jpg`, the README banner, original
  fan art and not game data; user 2026-11-28; and its full-size PNG master `docs/images/banner-full.png`, user 2026-11-30, allowed up to 3 MiB; the PC build embeds it into `pc_game` as the launcher banner, generated under `build/`, no second copy), files over 512 KB (`docs/naming-log.md`, a growing hand-written log: 4 MB), assembly outside `tools/`/`tests/`, PlayStation
  executable headers, and large numeric data dumps in C files. Enable the hooks with
  `git config core.hooksPath .githooks` (done by `make setup`).
- In `--pre-push` the content rules (the list above) check every blob each pushed commit added or changed, so game data in
  an old commit is still refused; the layout rules (task hard logs in `docs/hard/`, the old single `docs/naming.md` /
  `docs/naming-log.md` past 512 KB) check only the tree of each pushed tip, so commits from before a layout rule existed
  still push. Historical blobs of the two naming files keep their pre-split allowance of 4 MiB (m7-pushhyg1).
- Local lane and session files (`.team/`, `handoffs/`, `HANDOFF.md`) are gitignored and never tracked, even force-added or as a submodule (gitlink): a layout
  rule refuses them (pre-commit, `--all`, each pushed tip; m7-pubaudit1).
- Never bypass the hooks with `--no-verify`. If a rule is wrong, fix the rule.

Task hard logs live in `docs/hard/hard-m7-*.md`. Hygiene rejects the old top-level location and prints the `git mv` fix.

## Third-party tools
Tools are pinned git submodules (`tools/`) or downloads verified by sha256 (`tools/tools.lock` → `bin/`),
never copied into the repo.

| Component | License and use | Release notice |
| --- | --- | --- |
| Dear ImGui v1.93.0 (`tools/imgui`, `c1aaac65e896a45f81f47a4d68f9959e0f86c859`) | MIT. Core and SDL3/SDL_Renderer3 backends for the PC launcher. | Ship `build/pc/LICENSE.imgui.txt` with `pc_game`. The build copies `tools/imgui/LICENSE.txt`, and `make release-check` checks the copy byte for byte.|
| AMD FidelityFX Super Resolution 1 (FSR 1) EASU/RCAS algorithm | MIT. Our own MSL port in `src/pc/gpu/metal/upscaler.metal` (provisional macOS Metal presenter only); no AMD source/header file is fetched, copied or committed. | `tools/pc/notices.py --platform macos` reproduces AMD's copyright and MIT permission notice in `THIRD_PARTY_NOTICES.txt`; the same notice is in `upscaler.metal`. |

No third-party PS1 SDK reimplementation (e.g. psyz, whose PC library compiles its own decompilation of Sony's Psy-Q
libraries) is used: not as a submodule, not partially, not as reference material to read (user decision, 2026-10-01). Our
platform layer (`src/pc/`) is written from public hardware documentation (psx-spx) and from behaviour observed by running
the game in PCSX-Redux as a black box. PCSX-Redux source is GPL and is neither copied nor read for implementation. SDL3
(zlib) is fetched pinned by sha256, never committed. CHD input uses libchdr (BSD-3-Clause), pinned as
`tools/libchdr` at release v0.3.0 (`93d8c239ff0d4e8d7722985992649fce12d2463b`), built statically with
its bundled codecs; its `LICENSE.txt` and the bundled dependency license notices remain in the submodule. Library code from the game binary
stays assembly and is never compiled into the PC build. The CHD track layout in `src/pc/cd/cd_image.c` follows MAME's
`src/lib/util/cdrom.cpp` (BSD-3-Clause), read for the format only; no code copied.

BIOS images (retail or OpenBIOS) are a black box like the Psy-Q libraries: their behaviour is observed through PCSX-Redux
and psx-spx, and an image is never read, disassembled or copied (user decision, 2026-10-04). Only results may be recorded:
return values, timings, addresses, and the identity Redux prints for the BIOS it loaded. Record: on 2026-10-04, while
checking that `0xBFC03D60` is a return address, 12 bytes of `Scph7001.bin` (offsets `0x3D58-0x3D63`) were read once;
nothing from them was kept or used, and `docs/pc-port.md` states the conclusion only as "most likely the retail BIOS's".

## Publishing
The project adopted the [MIT license](../LICENSE) on 2026-11-28. It covers this project’s own work, including the platform layer, tools, documentation and the decompiled C as written here. It grants no rights to the original game, game data or third-party components. Third-party components retain their own terms, listed in the [release audit](release-audit-1.0.md).

The repo is local-only for now. Run `tools/check_hygiene.py --all` before publishing.

Portable function-test jobs stage only the hash-verified `pc_functest` binary built from the repository's C, which holds no game data; disc-derived files are never staged (user ruling, 2026-12-02).

The user made one separate exception at 14:0x on 2026-12-02: a portable permuter
job may send **one named function's** target assembly/object and the expected
objects built from that function to the user's MJS farm. This kind stages only
that function's `target.s`/`target.o`, its C and the pinned tool closure, with
hashes and one-function boundary checks. The user's later ruling of
2026-12-02 15:3x permits code, disassembly/assembly, expected objects, compilers,
built code and verdicts to leave home, including whole-unit code-only snapshots.
Only the disc image, its audio and its graphics must stay home; jobs that read
those resources also stay home. Neither ruling permits generated assembly or
game bytes in git or a release.
