# ap-nes-maze-engine

A generic, data-driven NES maze engine (C, [llvm-mos](https://llvm-mos.org), MMC3) for
AP-ready ROMs. The engine is built once into `engine.nes` with fixed, empty holes; a
converter elsewhere writes a world's packed bytes (APMZ v1) into the data slot and its
64-byte AP header into the header slot. Converting a world needs no C compiler.

Status: **v0.1, the S2 skeleton.** Walls, N/S/E/W and WAIT, rule gates (in-ROM bytecode
interpreter, or host gate bits), the spec §6.1 boot/attach handshake and ARRIVE. Item
pickup, location checks, the item ring, EXIT_PENDING/PARK/STAY, the vanilla fallback, the
HUD and art are stubbed (`layout.json` → `features_stubbed`).

## Files

| Path | What |
|---|---|
| `layout.json` | The single definition of the image holes (data slot, header slot), the mailbox offsets, the harness-inventory block and the debug mirror. |
| `tools/gen-layout.mjs` | `layout.json` → `build/layout.h` (C) + `build/layout.ld` (linker). |
| `tools/gen-chr.mjs` | Placeholder CHR: one flat tile per cell kind (floor, wall, gate; the player is a sprite). |
| `tools/emit-layout.mjs` | `build/engine.layout.json` = `layout.json` + the measured build (file offsets, PRG use, SHA-256). Checks the holes are empty and where the layout says. |
| `src/engine.c` | The engine. Its step, gate check and interpreter are transcribed from the executable spec (below); every difference is marked `DIFFERS:`. |
| `link/engine.ld` | 32 KiB MMC3 PRG: bank 0 = data slot ($8000), bank 1 unused, $C000 = header slot, $C040–$FFFF = code. |
| `harness/diff.mjs` | The differential: jsnes runs the ROM, the oracle's `packedStepper.js` runs the same bytes; the debug mirror must equal it after every step. |
| `scripts/check.sh` | The gate, identical locally and in CI. |
| `scripts/fetch-oracle.sh` | The oracle files at `oracle.pin`. |
| `scripts/install-llvm-mos.sh`, `toolchain.env` | The pinned llvm-mos release and its checksum. |
| `tools/make-release.mjs`, `release/README.md` | The release tree (below) from a finished build. |
| `licenses/llvm-mos-sdk-LICENSE` | The llvm-mos SDK's LICENSE at the pinned version (sha256 `39ea21bd…2e50`): the licences of the runtime linked into `engine.nes`. |

## The `release` branch

CI's `release` job (push to `main` only, after the build and the differential passed) commits
`engine.nes`, `engine.layout.json`, `release.json` (source commit, toolchain pin, each file's
size and sha256), `LICENSE` and `licenses/` to the orphan `release` branch: built files only,
one commit per `main` commit, append-only (never force-pushed). Consumers track that branch as
a submodule (Archipelago-CC: `frontend/modules/nesRom/engine/`). No GitHub Release, no Pages.

## The oracle

The engine's executable spec is `frontend/modules/nesRom/packedStepper.js` (+ `packWorld.js`,
`ruleBytecode.js`, `apHeader.js`) in Archipelago-CC, at the one commit in `oracle.pin`
(the shared submodule comes at the gitlink that commit records).

## Build and check

```
scripts/install-llvm-mos.sh ~/CC/tools/llvm-mos     # once
npm ci
make LLVM_MOS=~/CC/tools/llvm-mos/llvm-mos
scripts/fetch-oracle.sh .oracle --local /path/to/Archipelago-CC   # or without --local: from GitHub
scripts/check.sh .oracle
```

## Licences

MIT (this repository). llvm-mos and its SDK: Apache-2.0 with LLVM exceptions; the SDK's
runtime (crt0, neslib) is linked into `engine.nes`, and the SDK's LICENSE (which also carries the
cc65 and MIT notices for those libraries) ships in `licenses/` and on the release branch. jsnes (dev dependency, the harness
only): Apache-2.0.
