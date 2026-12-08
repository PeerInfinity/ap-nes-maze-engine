# ap-nes-maze-engine — release branch

This orphan branch holds **built files only**, one commit per engine release, written by
CI (`.github/workflows/ci.yml`, job `release`) after the build and the differential passed
on `main`. The source is on the `main` branch.

| File | What |
|---|---|
| `engine.nes` | The engine image (MMC3, NES 2.0 header) with an empty data slot and an empty AP header slot. |
| `engine.layout.json` | `layout.json` + the measured build: file offsets of the two slots, the mailbox and debug-mirror offsets, `image.sha256`. A converter writes a world into `engine.nes` at these offsets. |
| `release.json` | The source commit, the toolchain pin, and each file's size and sha256. |
| `LICENSE`, `licenses/llvm-mos-sdk-LICENSE` | This engine's licence; the linked SDK runtime's licences (below). |

Consumers track this branch as a submodule (Archipelago-CC: `frontend/modules/nesRom/engine/`).
History is append-only: a release commit is never rewritten, so every pinned gitlink stays
reachable.

## Licences

MIT (`LICENSE`). `engine.nes` links the llvm-mos SDK's runtime (crt0, the nes-mmc3 target
libraries, neslib). Their licences are in `licenses/llvm-mos-sdk-LICENSE`, the SDK's own
LICENSE at the pinned version (`release.json` → `toolchain`): Apache-2.0 WITH LLVM-exception,
with the cc65 (zlib-style) and MIT (neslib/nesdoug) notices it lists for binary use.
