# ap-nes-maze-engine

A generic, data-driven NES maze engine (C, [llvm-mos](https://llvm-mos.org), MMC3) for
AP-ready ROMs. The engine is built once into `engine.nes` with fixed, empty holes; a
converter elsewhere writes a world's packed bytes (APMZ v8) into the data slot and its
64-byte AP header into the header slot. Converting a world needs no C compiler.

Status: **v0.17 (S23).** Walls, N/S/E/W and WAIT, rule gates (in-ROM bytecode interpreter,
or host gate bits), the spec §6.1 boot/attach handshake, location checks (`loc_checked` /
`loc_known`, §6.4), the item ring (§6.3), exits (EXIT_TAKEN, EXIT_PENDING and the host's
ARRIVE / PARK / STAY, §6.2), the vanilla fallback (§8: no host → start at the start
entrance, grant each location's own item, follow the built-in exit table) and the goal flag
(the data's goal item held).

**v0.3 (S3c): the art.** There is no CHR-ROM: the board has 8 KiB of CHR-RAM, and at boot the
engine copies the data's CHR tiles into it and loads the data's 32 palette bytes (APMZ v2,
written by Archipelago-CC's `nesRom/chr.js`). Each cell is one 16×16 metatile (4 tile indices
and a sub-palette per look), aligned so a cell is one attribute quadrant: wall, a gate's look
(a door is drawn over an exit), exit, the room's entrance cell, else floor. The player and each
unchecked location are 2×2 sprites. A data slot of another format version keeps the red error
screen (`engine_error` BAD_FORMAT_VERSION); a v2 header with bad art fields gives BAD_ART.

**v0.4 (S3d): opened doors and the HUD.** A gate with a look is drawn only while it is closed;
an open one shows the cell beneath it (exit, entrance or floor: the maze's cleared door has no
look of its own). When a gate opens or closes (an item from the ring or a vanilla grant, other
host gate bits, another gate mode) its cell is rewritten in the next vblank through neslib's
update buffer, with rendering on (no blank frame); entering a room draws it as it is. The HUD
(`layout.json` → `hud`) is a strip of sprites below the room: one look per item id held (the
data's item looks), in item id order, no count, the first `slots` of them, where slots =
min(rows × per_row, 15 − the most location sprites in one room), computed at boot (debug
mirror `hud_slots`). The room's gate answers are cached between frames and its location
sprites read once per room, so the frame fits (measured with an idle counter in a scratch
build: procgen_topdown/AP_1's 11-location room went from ≈90 idle iterations at v0.3 to ≈175).
Facing and persist are stubbed (`layout.json` → `features_stubbed`). v0.1 (S2) was the
skeleton; v0.2 (S3b) added the AP features.

**v0.5 (S4b): a burst of items no longer overruns the frame.** The ring is applied one slot a frame
(each frame is the safe point of spec §6.3; marked `DIFFERS:` in `src/engine.c`), and an opened or
closed gate's cell is repainted one a frame (`VRAM_UPD_CELLS` 1). With every item of a reconnect
applied in one frame, procgen_topdown/AP_1's busiest room ran a main-loop iteration of ≈143 % of a
frame, and a 1-frame press on that frame was lost (≈102 % already at v0.4). At v0.5 its worst
iteration is ≈93 % with no press lost (a jsnes fetch hook: cycles from `ppu_wait_nmi`'s return to its
next entry, room draws excluded). A burst of N items now takes N frames to apply; the host side of
§6.3 is unchanged.

**v0.6 (S6): the pause menu.** The HUD strip below the room is gone. Start opens a full-screen menu
(only while PLAYING, or VANILLA in a room) and closes it: one look per item id held, in item id order, no
count (`layout.json` → `menu`, 7 a row). It is a flag (debug mirror `menu_open`, where `hud_slots` was), not
a rom_state, so the protocol and the step are unchanged. An item's look is a sprite look: the menu draws it as
background with the data's sprite palettes loaded as the background palettes (a sprite's colour 0 and the
backdrop are the same byte), so it needs no data of its own. While it is open the d-pad and A do nothing, the
ring still applies (a kind newly held appears, one slot a frame through the vblank buffer), and ARRIVE / PARK
close it first and then run as before. Closing draws the room again.

**v0.8 (S8, APMZ v4): blocks, sinks and buttons** (⚖ the maintainer 2026-12-14 31a25dc5). Walking into a walk
block pushes it one cell; a struck block moves when a use's footprint covers it (the way the player faces); a block
pushed onto a sink cell is gone. A button derives its token (an id above `item_count` in the inventory, never an AP
item) while the player or a block stands on it, or, a latch, from its first press for the rest of the visit; a gate
whose rule names a token is evaluated by the ROM in both gate modes (the data's token-gate bitset). All of it lasts
one visit: ARRIVE lays the room again. Looks: a block, a struck block, a button up and down (the data's four block
looks); a sunk block leaves the cell's own look. A push's cells are redrawn one a frame, and a press made meanwhile
is held and applied once, on the first frame after the last cell (debug mirror `push_hold`). The per-visit state
lives in PRG-RAM (`layout.json` → `state`, with the door redraw's tables, moved out of internal RAM), and the debug
mirror reports `blocks` and `latched`. Code that does not fit the fixed 16 KiB is in PRG bank 1 ($A000), mapped once
at boot and never switched (`BANK1` in `src/engine.c`). The worst case measured (a 15 × 14 room with 16 blocks, three
buttons and a latch) has 24 % of a frame free.

**v0.9 (S9, APMZ v5): shared level worlds, entry gates, doors, latch events** (⚖ the maintainer 2026-12-14
bc3ffd02, 31a25dc5, 2400afbb; planner rulings 2026-12-14 Q1–Q5). The regions of one Seedling level share one room:
the data's shared-world table gives each room its world, and each world its members and an owner map (a byte a
cell). A move onto a cell another member owns is a CROSSING: with a host the ROM raises CROSS_TAKEN (event 2, arg =
the region) and waits in EXIT_PENDING; ARRIVE(0) adopts the region (nothing else changes: one world, one visit),
then checks the location the step landed on and raises the exit it landed on, if any; STAY goes back to the
from-cell and checks nothing, and (0.11.0) the block the step pushed is back, the player faces as before and the step is not counted: a refused
crossing is no step. 0.12.0 (⚖ the maintainer 2026-12-16 691fd225): neither is a refused EXIT: STAY undoes the same things and clears
exactly the `loc_checked` bits its step set (not one set before, not one in `loc_known`), then moves `loc_seq`; after an accepted
crossing in the same step the region stays the new one (⚖ the maintainer 2026-12-17 452d67bc). `loc_seq` is written after the
event of the exit the step landed on, so a host that reads in the middle of a long frame never sees those bits announced alone.
A host must hold them until it has answered the exit. The frame that carries STAY out counts as a step's: a press on it, an item and
a scroll wait for the next. VANILLA crosses itself. A press made while the host answers is held and applied once
(debug mirror `held_press`; `pending_cross` = the region in flight). An ENTRY overlay entry (kind 5) refuses a move
or a block push onto its cell in the moves its mask names, unless its gate is open (gate 0: never). A latch's
event item (the button record's 4th byte), carried, keeps the button down on every visit and is never recorded. A
room's gate entries are indexed once (`state`: gate_ent / dist_g) and each distinct gate is evaluated once
a pass: a Seedling room carries one gate on many cells, and evaluating it per cell overran the frame on a grant
(L57: 95 gate entries, 4 gates); the debug mirror's gate bits are kept at evaluation, not rebuilt every frame.

**v0.10 (S10, APMZ v6): scrolling, the look table, 64 KiB** (⚖ the maintainer 2026-12-15 92620a11, 721b08af). A room
bigger than one screen is shown through a 15 x 14 cell view (the TV crop) that keeps the player centred and stops
at the room's edges. Nametables A|B are a ring of 32 x 15 cells; 17 columns x 15 rows are loaded. A step that moves
the view slides it 16 px over 4 frames and streams the new column or row in two halves during the first two, through
the vblank update buffer. Meanwhile a press is held and applied once after (`push_hold`'s path), and the item ring
waits. A room 15 wide or 14 tall goes through the same rule; a smaller one rests at tile (2, 2).
`state` holds one look per cell (4,096 at most): written once at the room load, kept current by the cell and gate
redraws, read by the room draw and the stream. The whole load runs with the screen off: 4-8 frames in the Seedling
levels measured, where v0.9 took up to 25. The frame that takes a step draws nothing else: the camera's first move and the redraws come
a frame later. A gate change is scanned 24 runs a frame and repainted one visible cell a frame.
Data v6: u16 cells, the overlay as runs of equal entries along a row, the metatile table by column. The debug mirror's
`blocks` moved to 0x174 (16 x u16). PRG is 64 KiB: the cold code (data check, menu, room draw) is in bank 2, mapped
over bank 1 at $A000 for the call; banks 3-5 are empty; the header slot's PRG offset is 0xC000.
The converter sets the size limit (1,200 cells, 64 a side; from 0.16.0 3,480); the engine's tables end at 4,096 cells, 255 runs.

**v0.11 (S11, APMZ v7): opened obstacles** (⚖ the maintainer 2026-12-16 248d671d, 1b6adaa2, c62a4131). A step reports
what it opened as a location check that has no cell: a rock it broke, a latching button it latched, a key-side lock (the
player stood on the lock's stand cell with its key), the obstacle it stepped onto. The host collects that event and sends
its item back through the ring, which keeps the obstacle open on later visits; with no host the ROM gives itself the item
(header 0x42). A key-side lock stays open for the visit through a token; its bit follows the buttons' in the debug
mirror's `latched`. What a crossing step opened is told after ARRIVE(0); after STAY it opened and latched nothing.
An item waits out the frame that took a step (with a scroll, at most 5 frames), and an item that has waited goes before
the next step: a press on that frame is held and applied on the next (⚖ the maintainer 2026-12-16 9b9100a7, 59d4df8d). A
step that opens several locks in a room with many blocks and gates can still overrun its frame, and a one-frame press can
then be missed; no item or opening is.

**v0.13 (S15, APMZ v7 still): arrow traps** (⚖ the maintainer 2026-12-20 2817a95a). A LANE overlay entry (kind 7) names the
token of the room's trap group and whether the group is armed while the token is held or while it is not (one group a
room). The last test of a step, on the stance after it: a move that would end on an armed lane cell is refused, and so is
a use that moved a block while the player stands on one (the blocks are put back). Nothing flies and nothing hurts.
TURN, WAIT, a use that moves no block and an ARRIVE are never refused by a lane. A lane's cells are drawn once, with dots
of one colour: that colour is dark while the lanes are silent and red while they are armed, by swapping the background
palettes (header 0x44 = the armed ones) in the same picture as the step's sprites, so no cell is redrawn however many
lanes turn. A refused step in a room with lanes counts as a step's frame: an item waits for the next one (measured).
To make room in the frame the sprite writer, the camera, the debug mirror's inventory copy and the rock search were
rewritten without changing a picture or a mirror byte (compared with 0.12.0 frame by frame over the same presses). The
fullest step measured with five lanes turning takes 94 % of a frame, without lanes 87 % (0.12.0: 94 %).

**v0.14 (S17, APMZ v7 still): pulls** (⚖ the maintainer 2026-12-20 a8132c46). A LavaTrap reels the player onto its own cell.
The data's pull table (header 0x46, a world without a pull has 0) gives a room up to 8 traps: the trap's cell, its clearance (a
gate id), the cells it grabs from (its disc), the cells it stays armed on (its range), and the moves that pass or that it
yields. A move into a disc from outside it, or while the trap is armed, ends on the trap's cell; a move that PASSES leaves the
player where they stepped and arms the trap; a WAIT in the disc of an armed trap is reeled too. A step two traps would take is
refused. Without the clearance nothing happens. Which traps are armed is per-visit state (debug mirror `pull_armed`): ARRIVE
clears it, a save state keeps it, STAY puts it back. A step's CROSSING is the one of the cell it ends on, a reel's too, so a WAIT
can cross. A PULL overlay entry (kind 8) carries only the look: dots on the disc's cells, which the armed palettes (header
0x44) turn orange while the room's traps can pull and dark while they cannot. A step in a room with pulls takes its frame: an
item waits for the next one. The pull code is in PRG bank 3, which also took the room load's world and gate index from the
fixed bank; a room load in a world without pulls runs none of it. The fullest step measured in a room with pulls takes 69 % of a frame (an item
arriving in the frame of a step); the fullest step without them, with five
lanes turning, takes 94 % (0.13.0: 0.5 % less).

**v0.15 (S20, APMZ v7 still): struck tokens** (⚖ the maintainer 2026-12-21). A button entry with flag 2 is a STRUCK button: it
stands for a rope or a light pole whose token something else reads (a trap group, another gate). It is down while its rock (the
entry's last field, a rock index instead of a check) is broken or its event item is held; it never latches, reports nothing and
has no look. A use breaks its rocks first, then pushes blocks on the state before it, then asks the lanes about the state after
both; a refused use puts the rocks, the blocks and the tokens back. A rope or pole whose token only it reads needs no button: its
rock and its gate do it. To keep a use in its frame it is one pass over
the footprint for rocks and blocks, it only adds the cells it broke, and an item that no button names skips the token pass. The
fullest step measured in a level with a rope or a pole, with no host, takes 89 % of a frame (0.14.0: over one frame).

**v0.16 (S22, APMZ v7 still): starting items, and faster strikes in big rooms** (⚖ the maintainer 2026-12-23). The data may
carry the items the player starts with: header byte 0x33 says how many, and that many item ids (one byte each, an id as often
as it is held) follow the item table. The ROM grants them once, before the first room loads, and only when no host answers at
power-on or Reset (VANILLA): a host sends them itself through the ring. A world without starting items has 0 there, as before.
An older engine would ignore the list without a word, so the feature `starting_items` and the version say who reads it.
A strike marks the cells of the rocks it broke; it now walks only the overlay runs between the room's first rock and its last,
found when the room loads.

**v0.17 (S23, APMZ v8): data banks, an art set per room, 128 KiB** (⚖ the maintainer 2026-12-23). The data slot is 11 banks
of 8 KiB, one shown at a time at $8000. Every bank starts with the same common tables at the same addresses (the header, items,
gates, bytecode, looks, art sets: all that a step reads and that is not the room's), so a step switches nothing and costs the
same as before. A room's record and all its tables lie in one bank, shown from its load to the next one. Bank 0 also holds what
only the boot or a room load reads: the entrance table, the region table (bank and address of each room's record) and the CHR.
An art set is 32 palette bytes, the 16 background ones while the room's lanes or pulls are armed, and a metatile table; a room
names its set, the pause menu has its own (header 0x35), one CHR serves all. A shared world's owner map takes 4 bits a cell up
to 15 regions, a byte a cell above. The mirror's item counts are written when a count changes, and the tokens are worked out
only when a button or a lock moved. An engine before 0.17.0 refuses the data by its format number, and this one refuses format 7.

## Files

| Path | What |
|---|---|
| `layout.json` | The single definition of the image holes (data slot, header slot), the mailbox offsets, the command/event numbers and the debug mirror. |
| `tools/gen-layout.mjs` | `layout.json` → `build/layout.h` (C) + `build/layout.ld` (linker). |
| `tools/emit-layout.mjs` | `build/engine.layout.json` = `layout.json` + the measured build (file offsets, PRG use, SHA-256). Checks the holes are empty and where the layout says. |
| `src/engine.c` | The engine. Its step, gate check, interpreter and main loop (ring, checks, exits, vanilla, goal) are transcribed from the executable spec (below); every difference is marked `DIFFERS:`. |
| `link/engine.ld` | 128 KiB MMC3 PRG (v0.17): banks 0-10 = data slot (one shown at $8000), bank 11 = code (`.prg_bank1`, $A000), bank 12 = cold code (`.prg_bank2`, mapped at $A000 for the call), bank 13 = more cold code and the pulls (`.prg_bank3`), then $C000 = header slot, $C040–$FFFF = code. No CHR-ROM (8 KiB CHR-RAM, filled from the data at boot). |
| `harness/diff.mjs` | The differential: jsnes runs the ROM, the oracle's `packedStepper.js` runs the same bytes; the debug mirror must equal it after every step. The inventory goes in through the item ring; exits raise EXIT_PENDING and are answered with ARRIVE. The fuller differential (sphere walks, random grants, PARK/STAY, vanilla) is Archipelago-CC's `scripts/nesrom/`. |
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
