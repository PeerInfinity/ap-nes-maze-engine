/*
 * ap-nes-maze-engine: a generic, data-driven NES maze player.
 *
 * The executable spec is Archipelago-CC's frontend/modules/nesRom/packedStepper.js
 * (stepPacked, gateOpen, arrive, and since S3b the engine loop: createEngine,
 * engineInput, engineCommand, engineApplyItem) and ruleBytecode.js (evalBytecode).
 * The functions below are TRANSCRIBED from them; every place the C has to differ is
 * marked "DIFFERS:" and listed in the as-builts (S2, S3b).
 *
 * The world data is APMZ v8 (packWorld.js) in the data slot: PRG banks 0 .. DATA_BANKS - 1, one of them shown at $8000 (v0.17,
 * below). Since v2 it carries
 * the art (nesRom/chr.js): the palettes, the CHR tiles (copied to CHR-RAM at boot), the
 * metatile table and the looks of the fixed cells, gates, items and locations.
 * The mailbox protocol is spec v1.0: section 6.1 (boot, restore window), 6.2 (exits:
 * EXIT_TAKEN, EXIT_PENDING, ARRIVE / PARK / STAY), 6.3 (the item ring), 6.4 (location
 * checks), 8 (the vanilla fallback) and 4's goal flag. Every address comes from
 * layout.json via build/layout.h.
 *
 * v0.4 (S3d): a door whose gate is open is drawn as what is under it (redrawn in place, through
 * the vblank update buffer, the frame its gate opens or closes), and the HUD (the held items'
 * looks in a strip of sprites below the room; removed in v0.6, the pause menu replaces it).
 *
 * v0.6 (S6): the HUD strip is gone; Start opens a pause menu that shows every held item kind (layout.json "menu").
 *
 * v0.7 (S7, APMZ v3): ITEM ACTIONS. A room with item actions gives the player a facing (the mailbox's facing byte;
 * 0xFF in a room without), TURN (B held + d-pad) and USE (A: the selected action; Select picks the next usable one):
 * a use breaks the room's rocks its footprint strikes through their cells, or that it strikes from this stance
 * (packedStepper.js usePacked). A broken rock is open and drawn as the cell beneath (the door repaint path). Facing
 * and the broken rocks are per visit: ARRIVE resets them. A refused move still turns the player (the maze's
 * facingAfterBump). A 14-cell-tall room is drawn at the usual origin with an 8 px vertical scroll (and its sprites
 * 8 px higher), so all of it shows inside the TV crop.
 *
 * v0.10 (S10, APMZ v6): SCROLLING. A room over one screen is shown through a 15 x 14 cell view that follows the player
 * (the camera section below); every cell's look is kept in a table in PRG-RAM; v0.17: PRG is 128 KiB.
 * The entries (⚖ the maintainer 2026-12-14 c99a6f27) are this room's usable actions, then Wait (always usable). A uses the
 * selected entry, Select picks the next one, and the pause menu lists them grouped with a '>' marker that the d-pad
 * moves (the selection). At a room load the selection stays if it is still an entry, else the first entry.
 *
 * v0.8 (S8, APMZ v4): BLOCKS, SINKS AND BUTTONS (packedStepper.js S8 section; the maze's `step` is the reference).
 * Walking into a walk block pushes it one cell; a struck block moves when an action that pushes it is used with it in
 * the footprint (the way the player faces). A block pushed onto a sink cell is gone for the visit. A button derives its
 * token (an id above item_count in inv[], never an AP item) while the player or a block is on it, or (a latch) once
 * latched this visit; a gate naming a token is evaluated by the ROM in both gate modes. Blocks and latches are per
 * visit: ARRIVE lays the room again. Looks (⚖ the maintainer 2026-12-14 31a25dc5 Q-S8-2): a block, a struck block, a
 * button up and down (chr.js); a sunk block leaves the cell's own look. A push's cells are redrawn one a frame, and a
 * press made meanwhile is held and applied on the first frame after the last cell (Q-S8-3, "Hold and apply").
 *
 * v0.11 (S11, APMZ v7): OPENED OBSTACLES (packedStepper.js S11 section; the maze's obstacleEventsOpened is the reference).
 * A step reports what it opened as a location check with no cell: a rock it broke, a latching button it latched, a
 * key-side lock it opened (the player stood on the lock's stand cell holding its key; open for the visit through a token)
 * and the obstacle it stepped onto. A crossing's step reports and latches only once the crossing is accepted. The host
 * collects the event and sends its item back through the ring; with no host the ROM gives itself the item.
 *
 * v0.13 (S15): ARROW TRAPS (packedStepper.js S15 section; the maze's armedTrapAt is the reference). A step that would end
 * on a lane cell while the room's trap group is armed is refused: the LAST test of a step, on the stance after it, with
 * the block it pushes where it goes. Nothing flies and nothing hurts. A lane is drawn red while armed and dark while
 * silent by its colour alone: the bg palettes are swapped (the art set's second block), no cell is redrawn.
 *
 * v0.17 (S23, APMZ v8): DATA BANKS AND ART SETS. Every data bank starts with the same common tables at the same addresses:
 * the header and all that a step reads and that is not the room's, so a step never switches. A room's record and tables lie
 * in one bank, mapped by arrive_load_b2 and shown until the next load; only that load and the boot read what bank 0 alone
 * has (entrances, regions, CHR). A room names its art set (palettes and metatiles, one CHR for all), taken when it is drawn;
 * the menu has its own, taken when it opens. Nothing but map_data and map_a000 writes the mapper after boot, and never in the NMI.
 * The debug mirror's counts are written when a count changes (set_count), and the tokens are worked out only when a button
 * or a lock moved (tokens_stale): a big world's lists took an eighth of every frame.
 *
 * STUBBED (layout.json "features_stubbed"): persist (no persist bits in the data).
 */
#include <stdint.h>
#include <neslib.h>
#include "layout.h"

/* ---- the APMZ data (dataFormat.js / packWorld.js) ---- */
extern const uint8_t data_slot[]; /* linker symbol at DATA_SLOT_ADDR (layout.ld): the data bank shown */
#define D data_slot

#define APMZ_HEADER_BYTES 64
#define REGION_ENTRY_BYTES 3 /* v8: u8 bank, u16 the room's record in it */
#define ART_SET_HEAD_BYTES 48 /* v8: 32 palette bytes, then the 16 bg ones while the lanes are armed; then the metatiles */
#define METATILE_ENTRY_BYTES 5
#define CHR_TILE_BYTES 16
#define OVERLAY_ENTRY_BYTES 8 /* u8 y, u8 x, u8 len, u8 kind, u16 arg, u16 arg2 */
#define ENTRANCE_ENTRY_BYTES 4
#define KIND_GATE 1
#define KIND_LOCATION 2
#define KIND_EXIT 3
#define KIND_ROCK 4
#define KIND_ENTRY 5 /* v5 (S9): an entry gate: arg = gate id (0 = no entry at all), arg2 = the moves it stands on (bit d) */
#define KIND_OPEN 6 /* v7 (S11): stepping onto the cell opened its obstacle: arg = the check to report */
#define KIND_LANE 7 /* v0.13 (S15): an arrow trap's lane: arg = the token, + 256 = armed while it is NOT held; arg2 = the look */
#define ROCK_HEAD_BYTES 6 /* u16 at, u8 through_mask, u8 n_stances, v7 u16 check */
#define ACTION_ENTRY_BYTES 5
#define NO_FACING 0xFF

#define OP_END 0x00
#define OP_HAS 0x01
#define OP_AND 0x02
#define OP_OR 0x03
#define OP_TRUE 0x04
#define OP_FALSE 0x05
#define MAX_STACK 16

#define GATE_MODE_ROM_RULES 0
#define GATE_MODE_HOST_GATES 1
#define COUNT_MAX 255

/* ---- RAM (PRG-RAM blocks from layout.json) ---- */
#define MB ((volatile uint8_t *)MAILBOX_ADDR)
#define DBG ((volatile uint8_t *)DBG_ADDR)

/* 0.8.0 (S8): code placed in PRG bank 1 ($A000, mapped once at boot and never switched; link/engine.ld) */
#define BANK1 __attribute__((section(".prg_bank1"), noinline))

/* 0.10.0 (S10): cold code in PRG bank 2 (the data check, the pause menu, the room draw), mapped over bank 1 at
 * $A000 for the call. Only code in the fixed bank may call it, between map_a000(2) and map_a000(1); it may call the
 * fixed bank, never bank 1. */
#define BANK2 __attribute__((section(".prg_bank2"), noinline))
/* 0.14.0 (S17): more cold code in PRG bank 3 (the room load's world and gate index), under the same rule as bank 2. */
#define BANK3 __attribute__((section(".prg_bank3"), noinline))
static void map_a000(uint8_t bank) { *(volatile uint8_t *)0x8000 = 7; *(volatile uint8_t *)0x8001 = (uint8_t)(DATA_BANKS - 1 + bank); }
/* 0.17.0 (v8): the data bank at $8000. Every bank starts with the same common tables (all a step reads that is not the room's);
 * a room lies in one bank, mapped when it loads and until the next load. Bank 0 also has what only a load reads. */
static void map_data(uint8_t bank) { *(volatile uint8_t *)0x8000 = 6; *(volatile uint8_t *)0x8001 = bank; }
static uint16_t rd16(uint16_t off) { return (uint16_t)D[off] | ((uint16_t)D[off + 1] << 8); }

/* header fields, read once at boot */
static uint16_t room_count, item_count, location_count, entrance_count, gate_count;
static uint16_t start_entrance, goal_item;
static uint16_t off_regions, off_entrances, off_gates, off_bytecode;
/* the art (v2 header 0x20..0x31) */
static uint16_t off_art, art_set_bytes, off_chr, chr_tiles, off_item_looks, off_loc_looks;
static uint16_t art_at;            /* v8: the art set in use (use_art) */
static uint8_t r_art, menu_art;    /* v8: the room's set, the pause menu's */
static uint8_t look_count, look_floor, look_wall, look_exit, look_entrance, look_player;
/* v3 (S7): the item actions */
static uint8_t action_names;     /* header 0x32: the world's distinct action ids; 0 = no item actions anywhere */
static uint8_t look_facing[4];   /* header 0x36: the player's look facing N E S W (0 = look_player) */
/* v4 (S8): blocks, sinks, buttons (header 0x3C, 0x3E) */
#define BLOCK_ENTRY_BYTES 4
#define BUTTON_ENTRY_BYTES 7
#define OPENER_ENTRY_BYTES 8 /* v7: u16 stand, u16 gate, u8 token, u8 event item, u16 check */
#define BLOCK_WALK 1
#define BUTTON_LATCH 1
#define BUTTON_STRUCK 2 /* S20: a rope or a pole: down while its rock (the entry's last field) is broken or its event item is carried */
#define MAX_ROOM_BLOCKS 16
#define MAX_ROOM_BUTTONS 32
#define NO_CELL 0xFFFF
#define NO_BLOCK 0xFF
static uint16_t off_token_gates; /* 0 = no room has one */
static uint8_t token_count;
static uint8_t look_block_walk, look_block_struck, look_button_up, look_button_down;
static uint16_t r_off_blocks, r_off_buttons, r_off_sinks;
static uint8_t r_n_blocks, r_n_buttons;
static uint16_t r_off_openers; /* v7 (S11): the room's key-side locks; lock i's latched bit is r_n_buttons + i */
static uint8_t r_n_openers;
static uint16_t off_check_items; /* header 0x42: the event item of each check an opened obstacle reports */
/* the per-visit state lives in PRG-RAM (layout.json "state"): internal RAM is nearly full */
#define ST ((uint8_t *)STATE_ADDR)
#define BLK ((uint16_t *)STATE_ADDR) /* 16 x u16 */
#define ST_LATCHED 0x20
#define OPENQ ((uint16_t *)(STATE_ADDR + 0x24)) /* v7: 8 x u16: the checks this step opened, until they are committed */
#define MAX_OPENS 8
#define ST_LATCHED_BEFORE 0x34 /* v7: 4: `latched` before the step, for a refused crossing or exit */
#define BLK_BEFORE ((uint16_t *)(STATE_ADDR + 0x140)) /* v0.13: 16 x u16: the blocks before a use a lane may refuse */
#define row_first (ST + 0x5A0)  /* 65: the first run of each row */
#define LOOKT (ST + 0x600)      /* 4096: the look of every cell */
#define DIRTY ((uint16_t *)(STATE_ADDR + 0x1600)) /* 64 x u16 */
#define broken_cells (ST + 0x1680) /* 512 */
#define attr_buf (ST + 0x1880)  /* 128: both nametables */
#define ROWOFF ((uint16_t *)(STATE_ADDR + 0x1900)) /* 64 x u16: y * width */
#define vram_upd (ST + 0x1980)  /* 128 */
static uint8_t dirty_n;      /* cells marked in ST_DIRTY */
static uint8_t push_hold;    /* 1 while a push's cells are being redrawn: a press is held (Q-S8-3) */
static uint8_t held_press, held_b;
static uint8_t item_due;     /* S11: an item waited out a step or a scroll: it goes before the next step */
static uint8_t item_first;   /* S11: this frame applied that item: a press is held for the next frame */
static uint8_t btn_down[4];  /* bit i = button i drawn down */
static uint8_t tokens_stale; /* 0.17.0: the tokens must be worked out again though no button moved: another room, a latch taken back (STAY) */
/* v0.13 (S15): the room's arrow traps: one group a room (the converter refuses more): its token (0 = no trap), 1 = armed
 * while the token is NOT held, and whether the lanes are drawn armed */
static uint8_t r_lane_token, r_lane_unless, lanes_armed;
/* 0.14.0 (S17): pulls (LavaTraps; packedStepper.js pullStep). The room record's table (v8), 0 = no pull: u8 traps, traps x PULL_ENTRY (u16 cell, u8 x, u8 y, u16 gate,
 * u16 the disc's bitset, u16 the range's bitset, u16 the special steps: u8 n, n x (u16 cell stepped onto, u8: bits 0-3 =
 * the directions that pass, 4-7 = those that yield)). The overlay entry (KIND_PULL) is the look only.
 * r_pulls, r_pull_n = the room's traps; pull_live = the first one's gate, which all of a room share (features.js refuses
 * two). Which traps are armed (bit i = trap i) is per-visit state: ST_ARMED, and as it was before the step, for STAY. */
#define PULL_ENTRY_BYTES 12
#define KIND_PULL 8
#define ST_ARMED 0x38
#define ST_ARMED_BEFORE 0x39
static uint16_t r_pulls;
static uint8_t r_pull_n, pull_live;
/* v5 (S9): the shared level world (v8: named by the room record): its member table (u16 region ids) and owner map (a member
 * index per cell, 0 = no news; r_owner_bytes), 0 = the room shares no world. A crossing in flight: the region it goes
 * to and the exit the same step landed on (raised once the crossing is answered). */
static uint16_t r_off_members, r_off_owner;
static uint8_t r_owner_bytes; /* v8: the shared world has over 15 members: its owner map is a byte a cell */
static uint16_t pending_cross, exit_after_cross, exit_after_cross_entrance;
static uint16_t loc_after_cross; /* v5: the location a crossing step landed on, checked when the crossing is answered */
static void take_exit(uint16_t exit, uint16_t entrance);
static void check_loc(uint16_t loc);
static uint8_t open_n; /* v7: the checks in OPENQ */
static uint8_t marked_n;     /* 0.12.0 (S12): OPENQ's first entries after commit_opens: the checks it set, 0 = was set already */
static uint8_t marked_any;
static uint16_t marked_loc;  /* 0.12.0: the location this step set, 0 = none (a refused exit clears both) */
static void commit_opens(void);
/* A step opened something: keep its check (a step opens a few at most: what it stands on, what it left, the rocks of one
 * use). A full queue is told at once: only a use can fill it, and a use is never a crossing. */
BANK1 static void note_open(uint16_t check) {
    if (check == 0) return;
    if (open_n == MAX_OPENS) commit_opens();
    OPENQ[open_n++] = check;
}
/* what after_step does besides the tokens: nothing (an item, STAY), latch quietly (ARRIVE), or a step's whole tail */
#define AFTER_TOKENS 0
#define AFTER_ARRIVE 1
#define AFTER_STEP 2
/* spec 5, apHeader.js mailboxLayout: fixed 64, ring, loc_checked, loc_known, persist (0 in v1 data), gates */
static uint16_t mb_off_ring, mb_off_loc_checked, mb_off_loc_known, mb_off_gates;

/* engine state: packedStepper's createEngine record (room, x, y, turn, fromX/Y, counts, ...) */
static uint16_t s_room;
static uint8_t s_x, s_y;
static uint8_t s_from_x, s_from_y;
static uint8_t s_facing = NO_FACING; /* 0 N .. 3 W, NO_FACING in a room without item actions */
static uint8_t s_broken[4];          /* bit i = the room's rock i, broken this visit */
static uint8_t sel_action;           /* the selected action's name index (pad layer), 0 = none; kept across rooms */
/* the current room's item-action record (ROOM_EXT, read at ARRIVE) */
static uint8_t r_n_actions;
static uint16_t r_off_actions, r_off_rocks;
static uint8_t r_n_rocks;
static uint32_t s_turn;
static uint8_t inv[256]; /* counts[itemId], index 0 unused */
/* 0.17.0: every write of a count goes through here, so the mirror's copy is written when a count changes and not every frame
 * (a big world's ids took 9 % of it). The mirror is odd from here to the end of the pass (mirror_update). Boot zeroes both. */
__attribute__((noinline)) static void set_count(uint8_t id, uint8_t v) {
    inv[id] = v;
    DBG[DBG_SEQ] |= 1;
    DBG[DBG_INVENTORY + id] = v;
}
static uint8_t rom_state;
static uint8_t vanilla; /* this boot is VANILLA (spec 8): no host */
static uint8_t gate_mode;
static uint8_t engine_error;
static uint8_t goal;
static uint8_t loc_seq, event_seq;
static uint16_t items_processed;
static uint16_t pending_exit;

/* reporting (debug mirror) */
static uint8_t last_input = 0xFF, last_refused;
static uint16_t n_inputs, n_refusals;
static uint16_t last_loc, last_exit, last_exit_entrance;
static uint16_t last_open; /* v7: the check of the obstacle the step entered, 0 = none */
static uint16_t last_loc_item; /* stepPacked's locItem: the location's vanilla item (overlay arg2) */
static uint8_t last_cmd, last_cmd_done;
static uint16_t n_cmds, n_loc_new, n_vanilla_grants, n_ring_unknown;
/* The pause menu (0.6.0, S6; layout.json "menu"): a FLAG inside PLAYING / VANILLA-in-a-room, not a rom_state,
 * so the protocol and the step are unchanged. menu_stale: the screen shows the menu (or nothing) but the menu is
 * closed, so the room must be drawn again before play goes on. */
static uint8_t menu_open, menu_stale, menu_dirty;

static void fail(uint8_t err) {
    if (!engine_error) engine_error = err;
}

/* ---- ruleBytecode.js evalBytecode, transcribed ---- */
static uint8_t eval_bytecode(uint16_t pc) {
    uint8_t stack[MAX_STACK];
    uint8_t sp = 0;
    stack[0] = 0; /* JS: a fresh Uint8Array, so an empty program answers stack[0] = 0 */
    for (;;) {
        const uint8_t op = D[pc];
        if (op == OP_END) break;
        if (op == OP_HAS) {
            const uint16_t item = rd16(pc + 1);
            const uint8_t need = D[pc + 3];
            /* JS: (counts[item] | 0) — an id the counts array lacks reads 0.
             * DIFFERS: the C array has 256 slots and ids above item_count + token_count read 0 (v4: a token's id
             * is item_count + token, its slot set by after_step). */
            const uint8_t have = (item != 0 && item <= (uint16_t)(item_count + token_count)) ? inv[item] : 0;
            /* DIFFERS: JS writes past a 16-slot Uint8Array silently; the C refuses (closed). */
            if (sp >= MAX_STACK) { fail(ERR_STACK); return 0; }
            stack[sp] = have >= need ? 1 : 0;
            sp += 1;
            pc += 4;
        } else if (op == OP_AND || op == OP_OR) {
            const uint8_t n = D[pc + 1];
            uint8_t r = op == OP_AND ? 1 : 0;
            for (uint8_t i = 0; i < n; i++) {
                /* DIFFERS: JS lets sp go negative (reads undefined); the C refuses (closed). */
                if (sp == 0) { fail(ERR_STACK); return 0; }
                sp -= 1;
                if (op == OP_AND) r &= stack[sp]; else r |= stack[sp];
            }
            stack[sp] = r;
            sp += 1;
            pc += 2;
        } else if (op == OP_TRUE || op == OP_FALSE) {
            if (sp >= MAX_STACK) { fail(ERR_STACK); return 0; }
            stack[sp] = op == OP_TRUE ? 1 : 0;
            sp += 1;
            pc += 1;
        } else {
            /* DIFFERS: JS throws "bad opcode"; the C records the error and answers closed. */
            fail(ERR_BAD_OPCODE);
            return 0;
        }
    }
    return stack[0] == 1;
}

/* ---- packedStepper.js gateOpen, transcribed ---- */
/* bit k of a byte, by table: the 6502 has no shift by a variable (a shift loop or a helper call each time) */
static const uint8_t BIT8[8] = { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80 };
/* v4: does the gate's rule name a token (header 0x3C's token-gate bitset)? */
static uint8_t is_token_gate(uint16_t gate_id) {
    const uint16_t g = gate_id - 1;
    return off_token_gates != 0 && (D[off_token_gates + (g >> 3)] & BIT8[(uint8_t)g & 7]) != 0;
}
static uint8_t gate_open(uint16_t gate_id) {
    /* DIFFERS: JS indexes gateOffset[] / gateBits[] with any id; the C answers an id
     * outside 1..gate_count closed. packWorld never writes one. */
    if (gate_id == 0 || gate_id > gate_count) return 0;
    /* v4: a gate naming a token is the ROM's to evaluate (the host cannot see the stance) */
    if (gate_mode == GATE_MODE_HOST_GATES && !is_token_gate(gate_id)) {
        const uint16_t i = gate_id - 1;
        return (MB[mb_off_gates + (i >> 3)] >> (i & 7)) & 1;
    }
    return eval_bytecode(off_bytecode + rd16(off_gates + (uint16_t)(gate_id - 1) * 2));
}

static uint8_t r_entrance_x, r_entrance_y; /* the room's own entrance cell */

static const int8_t DX[4] = {0, 1, 0, -1};
static const int8_t DY[4] = {-1, 0, 1, 0};

static uint8_t broken_bit(uint8_t i) { return (s_broken[i >> 3] >> (i & 7)) & 1; }

/* packedStepper.js rockBrokenAt: the cell carries a ROCK entry whose rock is broken (this visit). A cell bitset
 * (broken_cells), rebuilt in one overlay pass when a strike breaks something and cleared at ARRIVE: the door redraw
 * and the gate pass ask it for every gate, and an overlay walk per ask overran the frame (measured, S7). */
static uint16_t rock_off[32];
static uint8_t r_height, r_width;
static uint16_t r_ov, r_walls; /* the room's overlay runs (first), walls */
static uint8_t r_n_runs;
#define CELL_BIT(set, c) (((set)[(c) >> 3] & BIT8[(uint8_t)(c) & 7]) != 0)
#define rock_broken_at(cell) (r_n_rocks != 0 && CELL_BIT(broken_cells, (cell)))
static uint16_t run_at(uint8_t i) { return r_ov + (uint16_t)i * OVERLAY_ENTRY_BYTES; }
static uint16_t cell_of(uint8_t x, uint8_t y) { return ROWOFF[y] + x; }
static void clear_broken_cells(void) {
    const uint16_t nb = (uint16_t)(ROWOFF[r_height - 1] + r_width + 7) >> 3;
    for (uint16_t b = 0; b < nb; b++) broken_cells[b] = 0;
}
static uint8_t rock_first, rock_span; /* 0.16.0: the overlay runs from the room's first rock run to its last (arrive_load_b2) */
/* the broken rocks' cells into broken_cells: a use only adds to them (a rock never mends inside a visit) */
BANK1 static void add_broken_cells(void) {
    const uint8_t *e = &D[run_at(rock_first)]; /* a pointer, not run_at(i): a lane's runs are read past here too (S15, measured) */
    for (uint8_t i = rock_span; i != 0; i--, e += OVERLAY_ENTRY_BYTES) {
        if (e[3] != KIND_ROCK) continue;
        if (e[4] >= 32 || !broken_bit(e[4])) continue;
        uint16_t c = cell_of(e[1], e[0]);
        for (uint8_t k = 0; k < e[2]; k++, c++) broken_cells[c >> 3] |= BIT8[(uint8_t)c & 7];
    }
}

/* ---- v4 (S8): blocks, sinks, buttons (packedStepper.js blockAt, effective, noteLatches, blockMayEnter) ---- */
static uint8_t block_at(uint16_t cell) {
    for (uint8_t i = 0; i < r_n_blocks; i++) if (BLK[i] == cell) return i;
    return NO_BLOCK;
}
static uint8_t is_sink(uint16_t cell) { return r_off_sinks != 0 && CELL_BIT(D + r_off_sinks, cell); }
static uint8_t is_wall(uint16_t cell) { return CELL_BIT(D + r_walls, cell); }
static uint16_t button_entry(uint8_t b) { return r_off_buttons + 1 + (uint16_t)b * BUTTON_ENTRY_BYTES; }
static void mark_dirty(uint16_t cell) {
    for (uint8_t i = 0; i < dirty_n; i++) if (DIRTY[i] == cell) return;
    if (dirty_n < 64) DIRTY[dirty_n++] = cell;
}
static uint8_t gates_dirty;
static uint8_t gates_moved; /* a gate's answer may have changed since the last scan */
static uint8_t tokens_dirty; /* v4: a token changed: the token gates are evaluated again (eval_room_gates) */
static uint16_t r_player_cell; /* the room's width and the player's cell, set by after_step's caller paths */
/*
 * The maze's noteLatches, then the tokens, then the buttons whose look changed (a redraw). One pass: a button is
 * PRESSED when the player or a block is on its cell (packedStepper.js pressedNow); a latch pressed now latches; a button
 * is DOWN when pressed, or a latch latched this visit or whose event item is carried (packedStepper.js effective).
 * S20: a STRUCK button (a rope, a light pole) is down while its rock is broken or its event item is carried.
 * btn_down keeps what is drawn (cell_look reads it); a token is held while any of its buttons is down.
 * v7: then the key-side locks (packedStepper.js noteLatches): after a step that ended on, or left, the lock's stand cell.
 */
BANK1 static void after_step(uint8_t mode) {
    if (r_n_buttons == 0 && r_n_openers == 0) return;
    r_player_cell = cell_of(s_x, s_y);
    static uint8_t down[4];
    static uint8_t want[32];
    for (uint8_t i = 0; i < 4; i++) down[i] = 0;
    uint16_t e = r_off_buttons + 1;
    for (uint8_t b = 0; b < r_n_buttons; b++, e += BUTTON_ENTRY_BYTES) {
        const uint16_t cell = rd16(e);
        const uint8_t bit = BIT8[b & 7], byte = b >> 3;
        if (D[e + 3] & BUTTON_STRUCK) { /* no latch, no check: its rock keeps the one and reports the other */
            if (broken_bit(D[e + 5]) || (D[e + 4] != 0 && inv[D[e + 4]] != 0)) down[byte] |= bit;
            continue;
        }
        uint8_t pressed = cell == r_player_cell;
        if (!pressed) {
            const uint8_t lo = (uint8_t)cell, hi = (uint8_t)(cell >> 8); /* by bytes: 16 blocks a button, in the fullest frame */
            for (uint8_t i = (uint8_t)(r_n_blocks * 2); i != 0;) { i -= 2; if (ST[i] == lo && ST[i + 1] == hi) { pressed = 1; break; } }
        }
        if (pressed) {
            down[byte] |= bit;
            /* v5: a latch whose event item is carried is down already and never recorded (the maze's noteLatches) */
            if (mode != AFTER_TOKENS && (D[e + 3] & BUTTON_LATCH) && !(ST[ST_LATCHED + byte] & bit) && !(D[e + 4] != 0 && inv[D[e + 4]] != 0)) {
                ST[ST_LATCHED + byte] |= bit;
                if (mode == AFTER_STEP) note_open(rd16(e + 5));
            }
        } else if ((D[e + 3] & BUTTON_LATCH) && ((ST[ST_LATCHED + byte] & bit) || (D[e + 4] != 0 && inv[D[e + 4]] != 0))) {
            down[byte] |= bit;
        }
    }
    /* 0.17.0: the tokens follow from the buttons down and the locks latched. btn_down is what the last pass had, and a lock
     * latched below sets its token itself: nothing moved, nothing to do (a big world's tokens took 3 % of every step) */
    if (token_count != 0 && (tokens_stale || down[0] != btn_down[0] || down[1] != btn_down[1] || down[2] != btn_down[2] || down[3] != btn_down[3])) {
        tokens_stale = 0;
        for (uint8_t i = 0; i <= (token_count >> 3); i++) want[i] = 0;
        e = r_off_buttons + 1;
        for (uint8_t b = 0; b < r_n_buttons; b++, e += BUTTON_ENTRY_BYTES) {
            const uint8_t t = D[e + 2];
            if (t != 0 && (down[b >> 3] & BIT8[b & 7])) want[t >> 3] |= BIT8[t & 7];
        }
        e = r_off_openers + 1;
        for (uint8_t i = r_n_buttons; i < (uint8_t)(r_n_buttons + r_n_openers); i++, e += OPENER_ENTRY_BYTES) {
            if (ST[ST_LATCHED + (i >> 3)] & BIT8[i & 7]) want[D[e + 4] >> 3] |= BIT8[D[e + 4] & 7];
        }
        const uint8_t *held = &inv[item_count];
        for (uint8_t t = token_count; t != 0; t--) {
            const uint8_t v = (want[t >> 3] & BIT8[t & 7]) != 0;
            if (held[t] != v) { set_count((uint8_t)(item_count + t), v); tokens_dirty = 1; }
        }
    }
    e = r_off_buttons + 1;
    for (uint8_t b = 0; b < r_n_buttons; b++, e += BUTTON_ENTRY_BYTES) {
        const uint8_t byte = b >> 3, bit = BIT8[b & 7];
        if (((down[byte] ^ btn_down[byte]) & bit) == 0) continue;
        btn_down[byte] ^= bit;
        if (!(D[e + 3] & BUTTON_STRUCK)) mark_dirty(rd16(e));
    }
    if (mode != AFTER_STEP || r_n_openers == 0) return;
    const uint16_t from = cell_of(s_from_x, s_from_y);
    e = r_off_openers + 1;
    for (uint8_t i = r_n_buttons; i < (uint8_t)(r_n_buttons + r_n_openers); i++, e += OPENER_ENTRY_BYTES) {
        const uint16_t stand = rd16(e);
        if (stand != r_player_cell && stand != from) continue;
        if ((ST[ST_LATCHED + (i >> 3)] & BIT8[i & 7]) || inv[D[e + 5]] != 0) continue; /* open already */
        if (!gate_open(rd16(e + 2))) continue;
        ST[ST_LATCHED + (i >> 3)] |= BIT8[i & 7];
        const uint8_t t = (uint8_t)(item_count + D[e + 4]);
        if (!inv[t]) { set_count(t, 1); tokens_dirty = 1; }
        note_open(rd16(e + 6));
    }
}
/* a room with tokens but no buttons holds none (arrive) */
static void clear_tokens(void) {
    for (uint16_t t = 1; t <= token_count; t++) if (inv[item_count + t]) { set_count((uint8_t)(item_count + t), 0); gates_dirty = 1; }
}
/* any gate on the cell shut (not open, no broken rock opening it) */
static uint8_t cell_shut(uint8_t x, uint8_t y);
#define FOR_RUNS_AT(x, y, o) for (uint16_t o = run_at(row_first[y]), e_ = run_at(row_first[(uint8_t)((y) + 1)]); o != e_; o += OVERLAY_ENTRY_BYTES) if ((uint8_t)((x) - D[o + 1]) < D[o + 2])
__attribute__((noinline)) static uint8_t entry_on(uint8_t x, uint8_t y, uint8_t dir) {
    FOR_RUNS_AT(x, y, o) if (D[o + 3] == KIND_ENTRY && (D[o + 6] & BIT8[dir])) return 1;
    return 0;
}
__attribute__((noinline)) static uint8_t block_may_enter(int16_t x, int16_t y, uint8_t dir) {
    if (x < 0 || y < 0 || x >= r_width || y >= r_height) return 0;
    const uint16_t c = cell_of((uint8_t)x, (uint8_t)y);
    const uint8_t sink = is_sink(c);
    if (is_wall(c) && !sink) return 0;
    if (block_at(c) != NO_BLOCK) return 0;
    if (s_x == x && s_y == y) return 0;
    if (!sink && cell_shut((uint8_t)x, (uint8_t)y)) return 0;
    return !entry_on((uint8_t)x, (uint8_t)y, dir);
}
static uint8_t pushed;
static uint8_t moved_block;  /* S11: the block the last push moved, and the cell it left */
static uint16_t moved_from;
static uint8_t facing_before; /* S11: the facing before a step the host answers (a crossing, an exit) */
static void move_block(uint8_t i, uint16_t c) {
    mark_dirty(BLK[i]);
    moved_block = i;
    moved_from = BLK[i];
    if (is_sink(c)) BLK[i] = NO_CELL;
    else { BLK[i] = c; mark_dirty(c); }
    pushed = 1;
}

/* packedStepper.js laneArmed: is the lane armed with the player on cell c and the blocks where BLK has them? The latches
 * are the ones from before the step: a latch this stance presses is pressed now. */
__attribute__((noinline)) static uint8_t lane_armed(uint16_t c) {
    uint8_t held = 0;
    uint16_t e = r_off_buttons + 1;
    for (uint8_t b = 0; b < r_n_buttons; b++, e += BUTTON_ENTRY_BYTES) {
        if (D[e + 2] != r_lane_token) continue;
        const uint16_t cell = rd16(e);
        const uint8_t flags = D[e + 3];
        if (((flags & BUTTON_STRUCK) ? broken_bit(D[e + 5]) : (cell == c || block_at(cell) != NO_BLOCK))
            || ((flags & BUTTON_LATCH) && (ST[ST_LATCHED + (b >> 3)] & BIT8[b & 7]))
            || (flags != 0 && D[e + 4] != 0 && inv[D[e + 4]] != 0)) {
            held = 1;
            break;
        }
    }
    return held != r_lane_unless;
}
/* the same for where the player stands */
__attribute__((noinline)) static uint8_t in_armed_lane(void) {
    if (r_lane_token != 0) FOR_RUNS_AT(s_x, s_y, o) if (D[o + 3] == KIND_LANE) return lane_armed(cell_of(s_x, s_y));
    return 0;
}
/* the lanes as the tokens in inv[] have them now (after a step, an item, STAY) */
static void lanes_now(void) {
    if (r_pull_n != 0) { lanes_armed = pull_live; return; }
    lanes_armed = r_lane_token != 0 && (inv[item_count + r_lane_token] != 0) != r_lane_unless;
}
static void lanes_palette(void) { pal_bg(D + art_at + (lanes_armed ? 32 : 0)); }

/* the room's action k (k < r_n_actions) */
static uint16_t action_entry(uint8_t k) { return r_off_actions + (uint16_t)k * ACTION_ENTRY_BYTES; }
static uint8_t action_usable(uint8_t k) { return eval_bytecode(rd16(action_entry(k) + 1)); }

/* packedStepper.js usePacked: USE of the room's action k. Returns 1 accepted (s_broken updated), 0 refused. */
BANK1 static uint8_t use_packed(uint8_t k) {
    if (s_facing == NO_FACING || k >= r_n_actions) return 0;
    if (!action_usable(k)) return 0;
    const uint8_t *p = &D[rd16(action_entry(k) + 3)];
    for (uint8_t f = 0; f < s_facing; f++) p += 1 + (uint16_t)*p * 2;
    const uint8_t kbit = BIT8[k], dirty_before = dirty_n, n_blocks = r_n_blocks, n_rocks = r_n_rocks;
    uint8_t was_broken[4], broke = 0;
    for (uint8_t i = 0; i < 4; i++) was_broken[i] = s_broken[i];
    /* one pass over the footprint: the rocks it breaks, and the blocks it may push, the farthest along the facing first
     * (then y, then x). A push never moves a block onto a cell still to come (it goes one farther), so the blocks are
     * found before the first push; what a push may enter reads broken_cells, which is as before the use. */
    static uint8_t fb[16];
    static int8_t ff[16];
    uint8_t nc = 0;
    for (uint8_t j = *p++; j != 0; j--, p += 2) {
        const uint8_t cx = (uint8_t)(s_x + p[0]), cy = (uint8_t)(s_y + p[1]); /* off the grid on either side is over the size */
        if (cx >= r_width || cy >= r_height) continue;
        if (n_blocks != 0) {
            const uint8_t i = block_at(cell_of(cx, cy));
            if (i != NO_BLOCK && nc < 16 && (D[r_off_blocks + 1 + (uint16_t)i * BLOCK_ENTRY_BYTES + 3] & kbit)) {
                const int8_t far = s_facing == 0 ? (int8_t)-(int8_t)p[1] : s_facing == 1 ? (int8_t)p[0] : s_facing == 2 ? (int8_t)p[1] : (int8_t)-(int8_t)p[0];
                uint8_t at = nc++;
                /* equal distance: by cell, which is y then x */
                while (at > 0 && !(ff[at - 1] > far || (ff[at - 1] == far && BLK[fb[at - 1]] < BLK[i]))) { fb[at] = fb[at - 1]; ff[at] = ff[at - 1]; at--; }
                fb[at] = i; ff[at] = far;
            }
        }
        if (n_rocks == 0) continue;
        const uint8_t r0 = row_first[cy];
        const uint8_t *e = &D[run_at(r0)]; /* FOR_RUNS_AT by a pointer, the kind first (S15, measured) */
        for (uint8_t n = (uint8_t)(row_first[(uint8_t)(cy + 1)] - r0); n != 0; n--, e += OVERLAY_ENTRY_BYTES) {
            if (e[3] != KIND_ROCK || (uint8_t)(cx - e[1]) >= e[2]) continue;
            const uint8_t r = e[4];
            if (r >= n_rocks || broken_bit(r)) continue;
            const uint8_t *h = &D[rock_off[r]];
            if (h[2] & kbit) { s_broken[r >> 3] |= BIT8[r & 7]; broke = 1; note_open((uint16_t)(h[4] | ((uint16_t)h[5] << 8))); }
        }
    }
    if (nc != 0) {
        if (r_lane_token != 0) for (uint8_t i = 0; i < n_blocks; i++) BLK_BEFORE[i] = BLK[i];
        for (uint8_t j = 0; j < nc; j++) {
            const uint16_t c = BLK[fb[j]];
            uint8_t y = 0, x;
            while ((uint8_t)(y + 1) < r_height && ROWOFF[(uint8_t)(y + 1)] <= c) y++;
            x = (uint8_t)(c - ROWOFF[y]);
            const int16_t tx = (int16_t)x + DX[s_facing], ty = (int16_t)y + DY[s_facing];
            if (!block_may_enter(tx, ty, s_facing)) continue;
            move_block(fb[j], cell_of((uint8_t)tx, (uint8_t)ty));
        }
    }
    const uint16_t here = cell_of(s_x, s_y);
    for (uint8_t r = 0; r < n_rocks; r++) {
        uint16_t st = rock_off[r];
        const uint8_t ns = D[st + 3];
        if (ns == 0 || broken_bit(r)) continue;
        st += ROCK_HEAD_BYTES;
        for (uint8_t j = 0; j < ns; j++, st += 4) {
            if (rd16(st) == here && D[st + 2] == s_facing && D[st + 3] == k) { s_broken[r >> 3] |= BIT8[r & 7]; broke = 1; note_open(rd16(rock_off[r] + 4)); break; }
        }
    }
    /* a block moved off (or onto) a button may arm the lane the player stands in: the whole use is refused. After the
     * strikes: a rope this use cut silences the lane */
    if (pushed && in_armed_lane()) {
        for (uint8_t i = 0; i < r_n_blocks; i++) BLK[i] = BLK_BEFORE[i];
        for (uint8_t i = 0; i < 4; i++) s_broken[i] = was_broken[i];
        dirty_n = dirty_before;
        open_n = 0;
        return 0;
    }
    if (broke) { add_broken_cells(); gates_moved = 1; }
    return 1;
}

/* ---- packedStepper.js stepPacked, transcribed. Returns 1 accepted, 0 refused. ---- */
/* packedStepper.js pullStep: 0 = refused (two traps take the step), 1 = no reel, 2 = reeled to pull_x, pull_y */
static uint8_t pull_x, pull_y;
static const uint8_t *pe;   /* the trap's entry */
static uint16_t pq_cell;
/* is pq_cell in the bitmap the entry names at field f? */
BANK3 static uint8_t pull_has(uint8_t f) {
    const uint8_t *b = D + (uint16_t)(pe[f] | ((uint16_t)pe[(uint8_t)(f + 1)] << 8));
    return b[pq_cell >> 3] & BIT8[(uint8_t)pq_cell & 7];
}
BANK3 static uint8_t pull_gate(void) { return gate_open((uint16_t)(pe[4] | ((uint16_t)pe[5] << 8))); }
/* pass (low nibble) and yield (high) directions of the step into pq_cell */
BANK3 static uint8_t pull_dirs(void) {
    const uint8_t *q = D + (uint16_t)(pe[10] | ((uint16_t)pe[11] << 8));
    for (uint8_t n = *q++; n != 0; n--, q += 3) if (q[0] == (uint8_t)pq_cell && q[1] == (uint8_t)(pq_cell >> 8)) return q[2];
    return 0;
}
/* The traps that take the step into `to` (a WAIT: from == to): the disc holds the cell; a move into it from outside, or armed
 * already, that does not yield; a WAIT beside an armed trap whose gate is open. Two = the step is refused. One: a pass arms it, any
 * other step ends on its cell, if its gate is open. Then every trap whose range the player has left disarms. */
BANK3 static uint8_t pull_step_b3(uint16_t from, uint16_t to, uint8_t dir) {
    uint8_t armed = ST[ST_ARMED], pass = 0, res = 1, bit = 1, taker = 0;
    const uint8_t *te = 0;
    pe = D + r_pulls;
    for (uint8_t i = r_pull_n; i != 0; i--, pe += PULL_ENTRY_BYTES, bit <<= 1) {
        pq_cell = to;
        if (!pull_has(6)) continue;
        uint8_t m = 0;
        if (dir == IN_WAIT) {
            if (!(armed & bit) || (pe[2] == s_x && pe[3] == s_y) || !pull_gate()) continue;
        } else {
            m = pull_dirs();
            if (m & (uint8_t)(BIT8[dir] << 4)) continue;
            m &= BIT8[dir];
            pq_cell = from;
            if (!(armed & bit) && pull_has(6)) continue;
        }
        if (taker) return 0;
        taker = bit;
        te = pe;
        pass = m;
    }
    pq_cell = to;
    if (taker) {
        pe = te;
        if (dir == IN_WAIT || pull_gate()) {
            if (!pass) { res = 2; armed &= (uint8_t)~taker; pull_x = pe[2]; pull_y = pe[3]; pq_cell = pe[0] | ((uint16_t)pe[1] << 8); taker = 0; }
        } else taker = 0;
    }
    if (armed) {
        bit = 1;
        pe = D + r_pulls;
        for (uint8_t i = r_pull_n; i != 0; i--, pe += PULL_ENTRY_BYTES, bit <<= 1) if ((armed & bit) && !pull_has(8)) armed &= (uint8_t)~bit;
    }
    ST[ST_ARMED] = armed | taker;
    return res;
}
/* only in a room with pulls: mapping bank 3 costs the frame */
__attribute__((noinline)) static uint8_t pull_step(uint16_t to, uint8_t dir) {
    ST[ST_ARMED_BEFORE] = ST[ST_ARMED];
    map_a000(3);
    const uint8_t r = pull_step_b3(cell_of(s_x, s_y), to, dir);
    map_a000(1);
    return r;
}

static uint8_t step_packed(uint8_t input) {
    last_loc = 0;
    last_loc_item = 0;
    last_open = 0;
    open_n = 0;
    last_exit = 0;
    last_exit_entrance = 0;
    if (input == IN_WAIT) {
        if (r_pull_n != 0) {
            const uint8_t p = pull_step(cell_of(s_x, s_y), IN_WAIT);
            if (p == 0) return 0;
            if (p == 2) { s_x = pull_x; s_y = pull_y; }
        }
        s_turn += 1;
        return 1;
    }
    if (input >= IN_TURN && input < IN_TURN + 4) {
        if (s_facing == NO_FACING) return 0;
        s_facing = input - IN_TURN;
        s_turn += 1;
        return 1;
    }
    if (input >= IN_USE && input < IN_USE + 8) {
        if (!use_packed(input - IN_USE)) return 0;
        s_turn += 1;
        return 1;
    }
    if (input > 3) return 0;
    const int16_t nx = (int16_t)s_x + DX[input];
    const int16_t ny = (int16_t)s_y + DY[input];
    if (nx < 0 || ny < 0 || nx >= r_width || ny >= r_height) return 0;
    const uint16_t cell = cell_of((uint8_t)nx, (uint8_t)ny);
    if (is_wall(cell)) return 0;
    uint16_t loc = 0, loc_item = 0, exit = 0, exit_entrance = 0, open = 0;
    uint8_t lane = 0;
    FOR_RUNS_AT((uint8_t)nx, (uint8_t)ny, o) {
        const uint8_t kind = D[o + 3];
        if (kind == KIND_GATE) {
            if (!gate_open(rd16(o + 4)) && !rock_broken_at(cell)) return 0;
        } else if (kind == KIND_LOCATION) {
            loc = rd16(o + 4);
            loc_item = rd16(o + 6);
        } else if (kind == KIND_EXIT) {
            exit = rd16(o + 4);
            exit_entrance = rd16(o + 6);
        } else if (kind == KIND_LANE) {
            lane = 1;
        } else if (kind == KIND_OPEN) {
            open = rd16(o + 4);
        } else if (kind == KIND_ENTRY) {
            if ((D[o + 6] & BIT8[input]) && (rd16(o + 4) == 0 || !gate_open(rd16(o + 4)))) return 0;
        }
    }
    uint8_t reel = 1;
    if (r_pull_n != 0) { reel = pull_step(cell, input); if (reel == 0) return 0; }
    const uint8_t b = r_n_blocks ? block_at(cell) : NO_BLOCK;
    if (b != NO_BLOCK) {
        if (!(D[r_off_blocks + 1 + (uint16_t)b * BLOCK_ENTRY_BYTES + 2] & BLOCK_WALK)) return 0;
        const int16_t bx = nx + DX[input], by = ny + DY[input];
        if (bx < 0 || by < 0 || bx >= r_width || by >= r_height) return 0;
        if (!block_may_enter(bx, by, input)) return 0; /* the player is never beyond its own target */
        const uint16_t to = cell_of((uint8_t)bx, (uint8_t)by);
        if (lane) { /* with the block where the push takes it; a refused push leaves it where it was */
            const uint16_t was = BLK[b];
            BLK[b] = is_sink(to) ? NO_CELL : to;
            const uint8_t armed = lane_armed(cell);
            BLK[b] = was;
            if (armed) return 0;
        }
        move_block(b, to);
    } else if (lane && lane_armed(cell)) return 0;
    s_x = (uint8_t)nx;
    s_y = (uint8_t)ny;
    s_turn += 1;
    if (s_facing != NO_FACING) s_facing = input;
    last_loc = loc;
    last_loc_item = loc_item;
    last_open = open;
    last_exit = exit;
    last_exit_entrance = exit_entrance;
    if (reel == 2) { /* on the trap's cell, which holds nothing (features.js refuses it) */
        s_x = pull_x;
        s_y = pull_y;
        last_loc = last_loc_item = last_open = last_exit = last_exit_entrance = 0;
    }
    return 1;
}

static uint8_t cell_shut(uint8_t x, uint8_t y) {
    FOR_RUNS_AT(x, y, o) if (D[o + 3] == KIND_GATE && !gate_open(rd16(o + 4)) && !rock_broken_at(cell_of(x, y))) return 1;
    return 0;
}

static uint8_t rg_run, rg_k; /* the run being redrawn (0xFF none) and the next cell of it */

/* ---- packedStepper.js arrive, transcribed (turn is kept) ---- */
/* v0.11 (S11): the room load's tables are cold code (the screen is off): bank 2, called through arrive_load */
BANK2 static void arrive_load_b2(uint16_t entrance_id) {
    map_data(0); /* the entrance and region tables */
    const uint16_t e = off_entrances + (uint16_t)(entrance_id - 1) * ENTRANCE_ENTRY_BYTES;
    s_room = rd16(e);
    s_x = D[e + 2];
    s_y = D[e + 3];
    const uint16_t g = off_regions + (uint16_t)(s_room - 1) * REGION_ENTRY_BYTES;
    const uint16_t re = rd16(g + 1);
    map_data(D[g]); /* the room's bank, until the next load */
    r_width = D[re]; r_height = D[re + 1];
    r_entrance_x = D[re + 2]; r_entrance_y = D[re + 3];
    r_walls = rd16(re + 4);
    r_ov = rd16(re + 6) + 1;
    r_n_runs = D[r_ov - 1];
    r_art = D[re + 8];
    s_facing = D[re + 9];
    r_n_actions = D[re + 10];
    r_off_actions = rd16(re + 12);
    r_off_rocks = rd16(re + 14);
    r_off_blocks = rd16(re + 16);
    r_off_buttons = rd16(re + 18);
    r_off_sinks = rd16(re + 20);
    r_off_openers = rd16(re + 22);
    r_off_members = r_off_owner = 0;
    {
        const uint16_t o = rd16(re + 24);
        if (o != 0) { r_off_members = o + 1; r_off_owner = o + 1 + (uint16_t)D[o] * 2; r_owner_bytes = D[o] > 15; }
    }
    pending_cross = exit_after_cross = loc_after_cross = 0;
    open_n = 0;
    /* v0.14: the room's pulls, none armed */
    r_pulls = rd16(re + 26);
    r_pull_n = r_pulls ? D[r_pulls++] : 0;
    ST[ST_ARMED] = 0;
    {
        uint16_t c = 0;
        for (uint8_t y = 0; y < r_height; y++, c += r_width) ROWOFF[y] = c;
        uint8_t i = 0;
        for (uint8_t y = 0; y <= r_height; y++) { while (i < r_n_runs && D[run_at(i)] < y) i++; row_first[y] = i; }
        rg_run = 0xFF;
    }
    for (uint8_t b = 0; b < 4; b++) s_broken[b] = 0;
    r_n_rocks = r_off_rocks ? D[r_off_rocks] : 0;
    if (r_n_rocks > 32) r_n_rocks = 32; /* packWorld refuses more (MAX_ROOM_ROCKS) */
    {
        uint16_t q = r_off_rocks + 1;
        for (uint8_t r = 0; r < r_n_rocks; r++) { rock_off[r] = q; q += ROCK_HEAD_BYTES + (uint16_t)D[q + 3] * 4; }
    }
    rock_first = rock_span = 0;
    if (r_n_rocks) clear_broken_cells();
    r_lane_token = 0;
    {
        /* the room's trap group, and 0.16.0's rock runs: a strike in a big room walked all its runs (238 in the fullest: a
         * third of a frame) for its few rocks */
        const uint8_t *q = &D[r_ov];
        for (uint8_t i = 0; i < r_n_runs; i++, q += OVERLAY_ENTRY_BYTES) {
            if (q[3] == KIND_LANE) { r_lane_token = q[4]; r_lane_unless = q[5]; }
            if (q[3] != KIND_ROCK) continue;
            if (rock_span == 0) rock_first = i;
            rock_span = (uint8_t)(i - rock_first + 1);
        }
    }
    /* v4: the room's blocks where it lays them, nothing latched, nothing to redraw (draw_room draws it all) */
    r_n_openers = r_off_openers ? D[r_off_openers] : 0; /* packWorld: buttons and locks at most 32 together */
    r_n_blocks = r_off_blocks ? D[r_off_blocks] : 0;
    r_n_buttons = r_off_buttons ? D[r_off_buttons] : 0;
    if (r_n_blocks > MAX_ROOM_BLOCKS) r_n_blocks = MAX_ROOM_BLOCKS;   /* packWorld refuses more */
    if (r_n_buttons > MAX_ROOM_BUTTONS) r_n_buttons = MAX_ROOM_BUTTONS;
    for (uint8_t i = 0; i < MAX_ROOM_BLOCKS; i++) BLK[i] = i < r_n_blocks ? rd16(r_off_blocks + 1 + (uint16_t)i * BLOCK_ENTRY_BYTES) : NO_CELL;
    for (uint8_t i = 0; i < 4; i++) { ST[ST_LATCHED + i] = 0; btn_down[i] = 0; }
    tokens_stale = 1;
}
__attribute__((noinline)) static void arrive_load(uint16_t entrance_id) {
    map_a000(2);
    arrive_load_b2(entrance_id);
    map_a000(1);
}
BANK1 static void arrive(uint16_t entrance_id) {
    arrive_load(entrance_id);
    after_step(AFTER_ARRIVE); /* a latch stood on at arrival latches at once; the tokens; btn_down (its dirty marks are dropped below) */
    if (token_count != 0 && r_n_buttons == 0 && r_n_openers == 0) clear_tokens(); /* a room without either holds no token */
    dirty_n = 0;
    push_hold = 0;
    held_press = 0;
}

/* ---- mailbox helpers ---- */
static void mb_put16(uint8_t off, uint16_t v) { MB[off] = (uint8_t)v; MB[off + 1] = (uint8_t)(v >> 8); }
static uint16_t mb_get16(uint8_t off) { return (uint16_t)MB[off] | ((uint16_t)MB[off + 1] << 8); }
static void mb_put32(uint8_t off, uint32_t v) {
    MB[off] = (uint8_t)v; MB[off + 1] = (uint8_t)(v >> 8); MB[off + 2] = (uint8_t)(v >> 16); MB[off + 3] = (uint8_t)(v >> 24);
}
static void dbg_put16(uint16_t off, uint16_t v) { DBG[off] = (uint8_t)v; DBG[off + 1] = (uint8_t)(v >> 8); }

static uint16_t bit_bytes(uint16_t n) { return (n + 7) >> 3; }

/* The player's place in the mailbox (spec 4): region_id, player_x/y. */
static void mb_put_place(void) {
    mb_put16(MB_REGION_ID, s_room);
    MB[MB_PLAYER_X] = s_x;
    MB[MB_PLAYER_Y] = s_y;
    MB[MB_FACING] = s_facing; /* spec 5 0x28 (S7): 0 N .. 3 W; 0xFF in a room without item actions */
}

static void set_state(uint8_t st) {
    rom_state = st;
    MB[MB_ROM_STATE] = st;
}

/* The current room's gates (S3d), shared by the door redraw and the mirror. Re-evaluated only when an answer can have
 * changed: an item granted (gates_dirty), another room, another gate_mode, or (HOST_GATES) other
 * gate bits in the mailbox. Evaluating every gate every frame, twice, overran the frame in
 * procgen_topdown/AP_1's 11-location room and a one-frame press was missed (measured, S3d). */
static uint8_t room_gates_n; /* gate entries on the current room's overlay */
static uint16_t gates_room;
static uint8_t gates_mode;
static uint8_t gates_host[32]; /* the HOST_GATES bits the answers were computed from */
/* v5 (S9, measured): a Seedling room carries one gate on many cells (L57: 95 gate entries, 4 gates), and a grant
 * evaluated the rule once per ENTRY: 1 to 3 frames over in L3/L15/L44/L57/L58/L73/L98. Now a room's gate entries are
 * indexed once, when the room is new to the gates (gate_ent: the entry indexes;

 * dist_g: the room's distinct gates), and a pass evaluates each distinct gate once (gate_val); run_open() reads a
 * run's answer from it. gate_bits is the debug mirror's gate bits (the room's open gates by id), copied by mirror_update. All in
 * PRG-RAM (layout.json "state"). */
#define gate_seen (ST + 0x240)
#define gate_val (ST + 0x260)
#define gate_bits (ST + 0x280)
#define gate_ent (ST + 0x2A0)
#define dist_g (ST + 0x4A0)
static uint8_t room_dist_n;
BANK3 static void index_room_gates(void) {
    const uint8_t n = r_n_runs;
    const uint8_t *e = &D[r_ov];
    uint8_t ng = 0, nd = 0;
    for (uint8_t i = 0; i < 32; i++) gate_seen[i] = 0;
    for (uint8_t i = 0; i < n; i++, e += OVERLAY_ENTRY_BYTES) {
        if (e[3] != KIND_GATE) continue;
        const uint16_t id = (uint16_t)e[4] | ((uint16_t)e[5] << 8);
        if (id < 1 || id > gate_count) continue;
        const uint8_t g = (uint8_t)(id - 1), b = g >> 3, m = BIT8[g & 7];
        gate_ent[ng] = i;
        ng += 1;
        if (!(gate_seen[b] & m)) { gate_seen[b] |= m; dist_g[nd++] = g; }
    }
    room_dist_n = nd;
    room_gates_n = ng;
}
/* a gate run's answer: its gate's bit in gate_val */
static uint8_t run_open(uint16_t o) { const uint8_t g = (uint8_t)(D[o + 4] - 1); return (gate_val[g >> 3] & BIT8[g & 7]) != 0; }
/* S10 (measured): this frame took a step, most of a frame in a big room with many blocks and gates: the camera's
 * first move and the redraws wait for the next one */
static uint8_t busy;
static void eval_room_gates(void) {
    if (s_room == 0 || engine_error) { room_gates_n = 0; gates_dirty = 1; return; }
    uint8_t dirty = gates_dirty || gates_room != s_room || gates_mode != gate_mode;
    if (gate_mode == GATE_MODE_HOST_GATES) {
        const uint8_t nb = (uint8_t)bit_bytes(gate_count); /* gate_count <= 256: at most 32 */
        for (uint8_t i = 0; i < nb; i++) {
            const uint8_t b = MB[mb_off_gates + i];
            if (b != gates_host[i]) { gates_host[i] = b; dirty = 1; }
        }
    }
    if (!dirty) {
        /* v4: only the tokens changed: only the gates naming a token are evaluated again */
        if (!tokens_dirty) return;
        tokens_dirty = 0;
        uint8_t any = 0;
        for (uint8_t d = 0; d < room_dist_n; d++) {
            const uint8_t g = dist_g[d], b = g >> 3, m = BIT8[g & 7];
            if (!is_token_gate((uint16_t)g + 1)) continue;
            any = 1;
            if (gate_open((uint16_t)g + 1)) { gate_val[b] |= m; gate_bits[b] |= m; }
            else { gate_val[b] &= (uint8_t)~m; gate_bits[b] &= (uint8_t)~m; }
        }
        if (any) gates_moved = 1;
        return;
    }
    if (gates_room != s_room || room_gates_n == 0) { map_a000(3); index_room_gates(); map_a000(1); } /* the overlay is the room's: indexed once */
    gates_dirty = 0;
    tokens_dirty = 0;
    gates_room = s_room;
    gates_mode = gate_mode;
    for (uint8_t i = 0; i < 32; i++) { gate_val[i] = 0; gate_bits[i] = 0; }
    for (uint8_t d = 0; d < room_dist_n; d++) {
        const uint8_t g = dist_g[d], b = g >> 3, m = BIT8[g & 7];
        if (gate_open((uint16_t)g + 1)) { gate_val[b] |= m; gate_bits[b] |= m; }
    }
    gates_moved = 1;
    if (r_pull_n != 0) pull_live = gate_open(rd16(r_pulls + 4));
}

static uint8_t cam_left; /* px of the camera's current one-cell scroll still to go */
/* ---- the debug mirror: a seqlock, written at the end of every frame ---- */
BANK1 static void mirror_update(void) {
    DBG[DBG_SEQ] |= 1; /* odd: writing (already, when a count changed: set_count) */
    DBG[DBG_ROM_STATE] = rom_state;
    dbg_put16(DBG_ROOM, s_room);
    DBG[DBG_X] = s_x;
    DBG[DBG_Y] = s_y;
    dbg_put16(DBG_STEP, (uint16_t)s_turn);
    dbg_put16(DBG_STEP + 2, (uint16_t)(s_turn >> 16));
    DBG[DBG_LAST_INPUT] = last_input;
    DBG[DBG_LAST_REFUSED] = last_refused;
    dbg_put16(DBG_INPUTS, n_inputs);
    dbg_put16(DBG_REFUSALS, n_refusals);
    dbg_put16(DBG_LAST_LOC, last_loc);
    dbg_put16(DBG_LAST_EXIT, last_exit);
    dbg_put16(DBG_LAST_EXIT_ENTRANCE, last_exit_entrance);
    DBG[DBG_GATE_MODE] = gate_mode;
    dbg_put16(DBG_GATE_COUNT, gate_count);
    dbg_put16(DBG_ITEM_COUNT, item_count);
    for (uint8_t i = 0; i < DBG_GATE_BITS_SIZE; i++) DBG[DBG_GATE_BITS + i] = room_gates_n ? gate_bits[i] : 0;
    DBG[DBG_ROOM_GATE_N] = room_gates_n;
    DBG[DBG_ENGINE_ERROR] = engine_error;
    DBG[DBG_GOAL] = goal;
    dbg_put16(DBG_ITEMS_PROCESSED, items_processed);
    DBG[DBG_FROM_X] = s_from_x;
    DBG[DBG_FROM_Y] = s_from_y;
    dbg_put16(DBG_PENDING_EXIT, pending_exit);
    DBG[DBG_LAST_CMD] = last_cmd;
    DBG[DBG_LAST_CMD_DONE] = last_cmd_done;
    dbg_put16(DBG_CMDS, n_cmds);
    dbg_put16(DBG_LOC_NEW, n_loc_new);
    dbg_put16(DBG_VANILLA_GRANTS, n_vanilla_grants);
    dbg_put16(DBG_RING_UNKNOWN, n_ring_unknown);
    DBG[DBG_VANILLA] = vanilla;
    DBG[DBG_MENU_OPEN] = menu_open;
    DBG[DBG_FACING] = s_facing;
    DBG[DBG_SEL_ACTION] = sel_action;
    for (uint8_t b = 0; b < 4; b++) DBG[DBG_BROKEN + b] = s_broken[b];
    DBG[DBG_ROOM_ACTIONS] = r_n_actions;
    for (uint8_t i = 0; i < MAX_ROOM_BLOCKS; i++) { const uint16_t c_ = BLK[i]; dbg_put16(DBG_BLOCKS + 2 * i, c_); }
    for (uint8_t i = 0; i < 4; i++) DBG[DBG_LATCHED + i] = ST[ST_LATCHED + i];
    DBG[DBG_PUSH_HOLD] = push_hold || cam_left;
    dbg_put16(DBG_PENDING_CROSS, pending_cross);
    DBG[DBG_HELD_PRESS] = held_press;
    DBG[DBG_PULL_ARMED] = ST[ST_ARMED];
    DBG[DBG_SEQ] = DBG[DBG_SEQ] + 1; /* even: stable */
}

/* ---- display: the data's looks (chr.js). A cell is one 16x16 metatile; the room's top-left
 * cell sits at tile (ROOM_OX, ROOM_OY), so every cell is exactly one attribute quadrant. ---- */
#define ROOM_OX 2
#define ROOM_OY 2

#define TILE_BLANK 0 /* chr.js: tile 0 is always blank (colour 0 = the backdrop) */
static const uint8_t PAL_BOOT[16] = {0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F};
static const uint8_t PAL_ERR[16] = {0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06};

/* the metatile table by column (format 6): mt[k][look], k = TL TR BL BR sub-palette */
static const uint8_t *mt[5];

/* The look a cell shows, in the maze painter's order (mazeRoomRender drawWorld): a wall; else a
 * CLOSED gate with a look (a door is painted over an exit); else an exit; else the room's entrance
 * cell (its border is not drawn on an exit); else floor. A plain logic gate has look 0 and shows
 * what is under it. An OPEN gate (gate_open, as the step and the debug mirror answer it) shows what
 * is under it too (S3d): mazeRoomRender paints a cleared library door as a faint dashed outline over
 * the floor/exit and a cleared concept gate dimmed; neither has a look of its own in the data, so
 * the NES reduces both to the cell beneath. Locations are sprites (draw_sprites). */
static uint8_t cell_look(uint8_t x, uint8_t y) {
    const uint16_t cell = cell_of(x, y);
    if (is_wall(cell)) return look_wall;
    if (r_n_blocks != 0) {
        const uint8_t b = block_at(cell);
        if (b != NO_BLOCK) return (D[r_off_blocks + 1 + (uint16_t)b * BLOCK_ENTRY_BYTES + 2] & BLOCK_WALK) ? look_block_walk : look_block_struck;
    }
    for (uint8_t b = 0; b < r_n_buttons; b++) {
        if (rd16(button_entry(b)) == cell && !(D[button_entry(b) + 3] & BUTTON_STRUCK)) return (btn_down[b >> 3] & BIT8[b & 7]) ? look_button_down : look_button_up;
    }
    uint8_t exit = 0, lane = 0;
    const uint8_t last = row_first[y + 1];
    uint16_t o = run_at(row_first[y]);
    for (uint8_t i = row_first[y]; i < last; i++, o += OVERLAY_ENTRY_BYTES) {
        if ((uint8_t)(x - D[o + 1]) >= D[o + 2]) continue;
        if (D[o + 3] == KIND_GATE && D[o + 6] != 0 && !run_open(o) && !rock_broken_at(cell)) return D[o + 6];
        if (D[o + 3] == KIND_EXIT) exit = 1;
        if (D[o + 3] >= KIND_LANE) lane = D[o + 6]; /* KIND_LANE, KIND_PULL */
    }
    if (lane) return lane; /* over an exit or the entrance: the look carries what is beneath */
    if (exit) return look_exit;
    if (x == r_entrance_x && y == r_entrance_y) return look_entrance;
    return look_floor;
}

/* THE DRAW TABLE: the look of every cell, one pass over the walls and one over the runs (the same answer as cell_look) */
BANK2 static void build_looks(void) {
    const uint8_t *w = D + r_walls;
    uint8_t *t = LOOKT;
    uint16_t n = ROWOFF[r_height - 1] + r_width;
    const uint8_t lf = look_floor, lw = look_wall;
    while (n >= 8) {
        uint8_t b = *w++;
        if (b == 0xFF) { for (uint8_t i = 0; i < 8; i++) t[i] = lw; }
        else if (b == 0) { for (uint8_t i = 0; i < 8; i++) t[i] = lf; }
        else for (uint8_t i = 0; i < 8; i++) { t[i] = (b & 1) ? lw : lf; b >>= 1; }
        t += 8;
        n -= 8;
    }
    if (n) { uint8_t b = *w; for (uint8_t i = 0; i < (uint8_t)n; i++) { t[i] = (b & 1) ? lw : lf; b >>= 1; } }
    uint8_t *c = LOOKT + cell_of(r_entrance_x, r_entrance_y);
    if (*c != lw) *c = look_entrance;
    uint16_t o = r_ov;
    for (uint8_t i = 0; i < r_n_runs; i++, o += OVERLAY_ENTRY_BYTES) {
        const uint8_t kind = D[o + 3];
        if (kind != KIND_EXIT && kind < KIND_LANE) continue; /* KIND_LANE and KIND_PULL are the last two */
        const uint8_t exit = kind == KIND_EXIT, lk = exit ? look_exit : D[o + 6];
        c = LOOKT + cell_of(D[o + 1], D[o]);
        for (uint8_t k = 0; k < D[o + 2]; k++) {
            if (c[k] == lw || (exit && c[k] != lf && c[k] != look_entrance)) continue; /* a lane drawn already stays over an exit */
            c[k] = lk;
        }
    }
    for (uint8_t i = r_n_runs; i-- != 0;) { /* backwards: the first shut gate of a cell wins */
        o -= OVERLAY_ENTRY_BYTES;
        if (D[o + 3] != KIND_GATE || D[o + 6] == 0 || run_open(o)) continue;
        const uint16_t at = cell_of(D[o + 1], D[o]);
        const uint8_t len = D[o + 2], lk = D[o + 6];
        c = LOOKT + at;
        for (uint8_t k = 0; k < len; k++) if (c[k] != lw && !rock_broken_at(at + k)) c[k] = lk;
    }
    for (uint8_t b = r_n_buttons; b-- != 0;) {
        if (D[button_entry(b) + 3] & BUTTON_STRUCK) continue;
        c = LOOKT + rd16(button_entry(b));
        if (*c != lw) *c = (btn_down[b >> 3] & BIT8[b & 7]) ? look_button_down : look_button_up;
    }
    for (uint8_t b = 0; b < r_n_blocks; b++) {
        if (BLK[b] == NO_CELL) continue;
        c = LOOKT + BLK[b];
        if (*c != lw) *c = (D[r_off_blocks + 1 + (uint16_t)b * BLOCK_ENTRY_BYTES + 2] & BLOCK_WALK) ? look_block_walk : look_block_struck;
    }
}

static uint8_t prev_pad; /* the pad at the last poll: an input is a new press (an edge) */

/* The door redraw (S3d). gate_drawn[i] = whether overlay entry i (a gate with a look) of the room on
 * screen was drawn open. Each frame redraw_gates() compares it with gate_open and queues the changed
 * cells into vram_upd, which neslib's NMI writes in the next vblank (set_vram_update: rendering
 * stays on, no blank frame, no lost pad edge). VRAM_UPD_CELLS cells a frame at most (1 since 0.5.0); a cell
 * that does not fit stays different and is queued the next frame. */
#define gate_drawn (ST + 0x40) /* 0.8.0: in PRG-RAM (layout.json "state") */

/* the attribute byte (index), the quadrant's bits (mask) and the sub-palette's bits there, of the 16x16 block
 * whose top-left tile is (tx, ty): tx and ty even, so the block is exactly one quadrant */
static void attr_of(uint8_t tx, uint8_t ty, uint8_t sub, uint8_t *index, uint8_t *mask, uint8_t *bits) {
    const uint8_t shift = (uint8_t)(((ty >> 1) & 1) * 4 + ((tx >> 1) & 1) * 2);
    *index = (uint8_t)((ty >> 2) * 8 + (tx >> 2));
    *mask = (uint8_t)(3 << shift);
    *bits = (uint8_t)((sub & 3) << shift);
}

BANK2 static void room_sprites_init(void);

/* ---- the camera (S10; ⚖ the maintainer 2026-12-15: smooth follow, the player centred, stopping at the room's
 * edges). A step that moves the view slides it one cell over 4 frames, 4 px each; input is held meanwhile
 * (push_hold's path) and items wait (the main loop). The view is the TV crop: 15 x 14 cells.
 * The nametables A|B are a ring of 32 x 15 cells: room column c sits at ring column
 * (c + 1) & 31, room row r at ring row (r + 1) mod 15. Loaded: columns ring_left .. +16, rows ring_top .. +14. ---- */
#define RING_W 17
#define PPUD (*(volatile uint8_t *)0x2007)
#define CAM_SPEED 4
static int8_t cam_x, cam_y;         /* the first whole cell of the 15 x 14 view */
static int8_t ring_left, ring_top;
static uint8_t scan_k, rl_stale;
static void draw_room(void);
static uint8_t cam_dir, cam_phase;  /* the scroll under way; stream parts still to queue */
static int16_t scr_x, scr_y;        /* the linear scroll position */
static uint8_t ring_row(int8_t y) {
    /* not `while (r >= 15) r -= 15`: the compiler turns that into a library division */
    uint8_t r = (uint8_t)(y + 1);
    if (r >= 60) r -= 60;
    if (r >= 30) r -= 30;
    if (r >= 15) r -= 15;
    return r;
}
static uint8_t table_at(int8_t x, int8_t y) {
    return (x < 0 || y < 0 || x >= (int8_t)r_width || y >= (int8_t)r_height) ? 0 : LOOKT[cell_of((uint8_t)x, (uint8_t)y)];
}
static int8_t cam_goal(uint8_t at, uint8_t size, uint8_t view) {
    if (size <= view) return 0;
    int8_t g = (int8_t)at - (int8_t)(view >> 1);
    if (g < 0) g = 0;
    if (g > (int8_t)(size - view)) g = (int8_t)(size - view);
    return g;
}
static void apply_scroll(void) {
    /* a room as wide (15) or as tall (14) as the view fills it; a smaller one rests at (ROOM_OX, ROOM_OY) */
    int16_t x = r_width >= 15 ? ((int16_t)cam_x << 4) + 8 : 0;
    int16_t y = r_height >= 14 ? ((int16_t)cam_y << 4) + 8 : 0;
    if (cam_left) { /* four cases, not DX / DY times cam_left: a multiplication costs 400 cycles (S15) */
        if (cam_dir == 1) x -= cam_left; else if (cam_dir == 3) x += cam_left;
        else if (cam_dir == 2) y -= cam_left; else y += cam_left;
    }
    scr_x = x; scr_y = y;
    rl_stale = 1;
    uint16_t sy = (uint16_t)y;
    if (sy >= 960) sy -= 960;
    if (sy >= 480) sy -= 480;
    if (sy >= 240) sy -= 240;
    scroll((uint16_t)x & 511, sy);
}
static uint8_t vu_k, vu_first;
static void vu(uint8_t v) { if (vu_k == 0) vu_first = v; else vram_upd[vu_k] = v; vu_k += 1; }
static void set_attr(uint8_t rc, uint8_t rr, uint8_t look) {
    /* ring cell -> attribute byte and quadrant */
    const uint8_t ai = (uint8_t)((rc & 16 ? 64 : 0) + ((rr >> 1) << 3) + ((rc & 15) >> 1));
    const uint8_t sh = (uint8_t)(((rr & 1) << 3) | ((rc & 1) << 2)); /* quadrant * 4 */
    static const uint8_t QM[16] = { 0xFC, 0xFC, 0xFC, 0xFC, 0xF3, 0xF3, 0xF3, 0xF3, 0xCF, 0xCF, 0xCF, 0xCF, 0x3F, 0x3F, 0x3F, 0x3F };
    static const uint8_t QV[16] = { 0, 1, 2, 3, 0, 4, 8, 12, 0, 16, 32, 48, 0, 64, 128, 192 };
    const uint8_t q = look ? (uint8_t)(sh | mt[4][look]) : sh;
    attr_buf[ai] = (attr_buf[ai] & QM[q]) | QV[q];
}
/* one tile row (half) of room row y over the loaded columns, its attributes with half 0 */
BANK1 static void stream_row(int8_t y, uint8_t half, uint8_t attrs) {
    const uint8_t rr = ring_row(y);
    const uint16_t ra = ((uint16_t)(uint8_t)(rr * 2 + half)) << 5;
    vu_k = 0;
    int8_t x = ring_left;
    uint8_t left = RING_W;
    while (left) {
        const uint8_t rc = (uint8_t)(x + 1) & 31;
        uint8_t n = 16 - (rc & 15);
        if (n > left) n = left;
        const uint16_t a = (rc & 16 ? 0x2400 : 0x2000) + ra + (uint8_t)((rc & 15) * 2);
        vu((uint8_t)(a >> 8) | NT_UPD_HORZ); vu((uint8_t)a); vu((uint8_t)(n * 2));
        for (uint8_t i = 0; i < n; i++, x++) {
            const uint8_t look = table_at(x, y);
            if (look) { vu(mt[half ? 2 : 0][look]); vu(mt[half ? 3 : 1][look]); }
            else { vu(TILE_BLANK); vu(TILE_BLANK); }
            if (attrs) set_attr((uint8_t)(rc + i), rr, look);
        }
        if (attrs) {
            const uint8_t a0 = (rc & 15) >> 1, a1 = (uint8_t)((rc & 15) + n - 1) >> 1;
            const uint8_t ai = (uint8_t)((rr >> 1) << 3) + a0;
            vu((rc & 16 ? 0x27 : 0x23) | NT_UPD_HORZ); vu((uint8_t)(0xC0 + ai)); vu((uint8_t)(a1 - a0 + 1));
            for (uint8_t i = 0; i <= (uint8_t)(a1 - a0); i++) vu(attr_buf[(uint8_t)((rc & 16 ? 64 : 0) + ai + i)]);
        }
        left -= n;
    }
    vram_upd[vu_k] = NT_UPD_EOF;
    vram_upd[0] = vu_first;
}
/* one tile column (half) of room column x over the 15 ring rows; its attributes with half 1 */
BANK1 static void stream_col(int8_t x, uint8_t half) {
    const uint8_t rc = (uint8_t)(x + 1) & 31;
    const uint16_t a = (rc & 16 ? 0x2400 : 0x2000) + (uint8_t)((rc & 15) * 2 + half);
    vu_k = 0;
    vu((uint8_t)(a >> 8) | NT_UPD_VERT); vu((uint8_t)a); vu(30);
    uint8_t rr0 = ring_row(ring_top);
    int8_t y = ring_top + (int8_t)(rr0 ? 15 - rr0 : 0);
    for (uint8_t rr = 0; rr < 15; rr++) {
        if (rr == rr0) y = ring_top;
        const uint8_t look = table_at(x, y);
        if (look) { vu(mt[half][look]); vu(mt[half + 2][look]); }
        else { vu(TILE_BLANK); vu(TILE_BLANK); }
        if (half) set_attr(rc, rr, look);
        y++;
    }
    if (half) for (uint8_t i = 0; i < 8; i++) {
        const uint8_t ai = (uint8_t)((i << 3) + ((rc & 15) >> 1));
        vu(rc & 16 ? 0x27 : 0x23); vu((uint8_t)(0xC0 + ai)); vu(attr_buf[(uint8_t)((rc & 16 ? 64 : 0) + ai)]);
    }
    vram_upd[vu_k] = NT_UPD_EOF;
    vram_upd[0] = vu_first;
}
/* a frame of the camera: 1 when it used the vblank buffer. A scroll is one cell along one axis; its new row or column
 * goes in in two parts, on its first two frames. */
static uint8_t camera_tick(void) {
    if (cam_left == 0) {
        const int8_t gx = cam_goal(s_x, r_width, 15), gy = cam_goal(s_y, r_height, 14);
        if (gx == cam_x && gy == cam_y) return 0;
        cam_phase = 0;
        if (gx != cam_x) {
            if (gx > cam_x) { cam_dir = 1; cam_x++; ring_left++; } else { cam_dir = 3; cam_x--; ring_left--; }
            cam_phase = 2;
        } else {
            if (gy > cam_y) { cam_dir = 2; cam_y++; if (ring_top + 14 < cam_y + 13) { ring_top++; cam_phase = 2; } }
            else { cam_dir = 0; cam_y--; if (cam_y < ring_top) { ring_top--; cam_phase = 2; } }
        }
        cam_left = 16;
    }
    if (busy) { apply_scroll(); return 1; }
    uint8_t used = 0;
    if (cam_phase) {
        /* a row scrolling in from above shows its lower half first */
        const uint8_t first = cam_phase == 2;
        if (cam_dir & 1) stream_col(cam_dir == 1 ? (int8_t)(ring_left + RING_W - 1) : ring_left, first ? 0 : 1);
        else if (cam_dir == 2) stream_row((int8_t)(ring_top + 14), first ? 0 : 1, first);
        else stream_row(ring_top, first ? 1 : 0, first);
        cam_phase--;
        used = 1;
    }
    cam_left = cam_left > CAM_SPEED ? cam_left - CAM_SPEED : 0;
    apply_scroll();
    return used;
}

/* v8: the art set the looks are drawn with from now on: its metatiles; its palettes are the caller's to load */
BANK2 static void use_art(uint8_t set) {
    uint16_t o = off_art;
    for (; set != 0; set--) o += art_set_bytes;
    art_at = o;
    const uint8_t *m = D + o + ART_SET_HEAD_BYTES - 1; /* looks count from 1 */
    for (uint8_t k = 0; k < 5; k++, m += look_count) mt[k] = m;
}
BANK2 static void draw_room_b2(void) {
    use_art(r_art);
    pal_spr(D + art_at + 16);
    lanes_now();
    lanes_palette();
    menu_stale = 0;
    build_looks();
    cam_x = cam_goal(s_x, r_width, 15);
    cam_y = cam_goal(s_y, r_height, 14);
    cam_left = 0;
    ring_left = cam_x - 1;
    ring_top = r_height >= 14 ? cam_y : -1;
    apply_scroll();
    for (uint8_t i = 0; i < 128; i++) attr_buf[i] = 0;
    int8_t y = ring_top;
    static uint8_t lk[RING_W];
    const uint8_t rc0 = (uint8_t)(ring_left + 1) & 31;
    const uint8_t n1 = (uint8_t)(16 - (rc0 & 15)) < RING_W ? (uint8_t)(16 - (rc0 & 15)) : RING_W; /* cells before the nametable seam */
    uint8_t rr = ring_row(y);
    for (uint8_t j = 0; j < 15; j++, y++) {
        if (y < 0 || y >= (int8_t)r_height) for (uint8_t i = 0; i < RING_W; i++) lk[i] = 0;
        else {
            const uint8_t *row = LOOKT + ROWOFF[(uint8_t)y];
            int8_t x = ring_left;
            for (uint8_t i = 0; i < RING_W; i++, x++) {
                const uint8_t l = ((uint8_t)x < r_width) ? row[(uint8_t)x] : 0;
                lk[i] = l;
                if (l) set_attr((uint8_t)(rc0 + i) & 31, rr, l);
            }
        }
        for (uint8_t half = 0; half < 4; half += 2) {
            const uint16_t ra = (uint16_t)(uint8_t)(rr * 2 + (half >> 1)) << 5;
            const uint8_t *l = mt[half], *rgt = mt[half + 1];
            uint8_t i = 0;
            vram_adr((rc0 & 16 ? 0x2400 : 0x2000) + ra + (uint8_t)((rc0 & 15) * 2));
            for (; i < n1; i++) { const uint8_t k = lk[i]; if (k) { PPUD = l[k]; PPUD = rgt[k]; } else { PPUD = 0; PPUD = 0; } }
            if (i < RING_W) vram_adr((rc0 & 16 ? 0x2000 : 0x2400) + ra);
            for (; i < RING_W; i++) { const uint8_t k = lk[i]; if (k) { PPUD = l[k]; PPUD = rgt[k]; } else { PPUD = 0; PPUD = 0; } }
        }
        if (++rr == 15) rr = 0;
    }
    vram_adr(0x23C0);
    vram_write(attr_buf, 64);
    vram_adr(0x27C0);
    vram_write(attr_buf + 64, 64);
    uint16_t o = r_ov;
    for (uint8_t i = 0; i < r_n_runs; i++, o += OVERLAY_ENTRY_BYTES)
        gate_drawn[i] = D[o + 3] == KIND_GATE ? (run_open(o) || rock_broken_at(cell_of(D[o + 1], D[o]))) : 0;
    rg_run = 0xFF;
    gates_moved = 0;
    scan_k = 0xFF;
    dirty_n = 0;
    room_sprites_init();
    rl_stale = 1;
    push_hold = 0;
    held_press = 0;
    ppu_on_all();
    prev_pad = pad_poll(0);
}
__attribute__((noinline)) static void draw_room(void) {
    vram_upd[0] = NT_UPD_EOF;
    ppu_off();
    gates_dirty = 1;
    eval_room_gates(); /* maps bank 3 for the gate index, so not from bank 2 */
    map_a000(2);
    draw_room_b2();
    map_a000(1);
}

/* Queue one 16x16 block for the next vblank (neslib's update buffer): its 2 x 2 tiles at (tx, ty) and its attribute
 * quadrant. look 0 = blank (tile 0, sub-palette 0). VRAM_UPD_CELLS is 1: one block a frame, whoever asks. */
static uint8_t q_nt; /* 0 = nametable A, 1 = B */
static void queue_cell(uint8_t tx, uint8_t ty, uint8_t look) {
    uint8_t k = 0, first = NT_UPD_EOF;
#define UPD(v) do { const uint8_t v_ = (uint8_t)(v); if (k == 0) first = v_; else vram_upd[k] = v_; k += 1; } while (0)
    for (uint8_t half = 0; half < 2; half++) {
        const uint16_t a = (q_nt ? 0x2400 : 0x2000) + ((uint16_t)(uint8_t)(ty + half) << 5) + tx;
        UPD((a >> 8) | NT_UPD_HORZ);
        UPD(a);
        UPD(2);
        UPD(look ? mt[half * 2][look] : TILE_BLANK);
        UPD(look ? mt[half * 2 + 1][look] : TILE_BLANK);
    }
    uint8_t ai, am, ab;
    attr_of(tx, ty, look ? mt[4][look] : 0, &ai, &am, &ab);
    if (q_nt) ai += 64;
    attr_buf[ai] = (uint8_t)((attr_buf[ai] & (uint8_t)~am) | ab);
    const uint16_t aa = (q_nt ? 0x2400 - 64 : 0x2000) + 960 + ai;
    UPD(aa >> 8);
    UPD(aa);
    UPD(attr_buf[ai]);
#undef UPD
    /* The NMI may come at any time. vram_upd[0] has been NT_UPD_EOF since the frame began (main
     * loop), so the NMI writes nothing while the entries and their terminator go in; the first byte
     * goes in last. Applied twice (an NMI before the next frame_tick) it writes the same bytes. */
    vram_upd[k] = NT_UPD_EOF;
    vram_upd[0] = first;
}

static uint8_t show_cell(uint8_t x, uint8_t y) {
    const uint8_t lk = cell_look(x, y);
    uint8_t *t = LOOKT + cell_of(x, y);
    if (*t == lk) return 0;
    *t = lk;
    if ((uint8_t)(x - ring_left) >= RING_W || (uint8_t)(y - ring_top) >= 15) return 0;
    const uint8_t rc = (uint8_t)(x + 1) & 31;
    q_nt = rc >= 16;
    queue_cell((uint8_t)((rc & 15) * 2), (uint8_t)(ring_row((int8_t)y) * 2), lk);
    q_nt = 0;
    return 1;
}
static uint8_t redraw_cells(void) {
    while (dirty_n != 0) {
        const uint16_t cell = DIRTY[--dirty_n];
        uint8_t y = 0;
        for (uint8_t k = 32; k != 0; k >>= 1) { const uint8_t q = y + k; if (q < r_height && ROWOFF[q] <= cell) y = q; }
        if (show_cell((uint8_t)(cell - ROWOFF[y]), y)) { if (dirty_n == 0) push_hold = 0; return 1; }
    }
    push_hold = 0;
    return 0;
}
#define GATE_CELLS 2
static uint8_t scan_k; /* the gate scan's cursor: a pass over the room's gate runs starts when an answer may have changed */
static void redraw_gates(void) {
    if (gates_moved) { gates_moved = 0; scan_k = 0; }
    if (rg_run == 0xFF && scan_k >= room_gates_n) return;
    uint8_t left = GATE_CELLS; /* cells looked at a frame; the first one on screen ends the frame's work */
    for (;;) {
        if (rg_run == 0xFF) {
            uint8_t budget = 24;
            while (scan_k < room_gates_n) {
                if (budget-- == 0) return;
                const uint8_t i = gate_ent[scan_k++];
                const uint16_t o = run_at(i);
                /* a run's cells share one rock (packWorld.js overlayRuns), so its first cell answers for all */
                if ((run_open(o) || rock_broken_at(cell_of(D[o + 1], D[o]))) == gate_drawn[i]) continue;
                gate_drawn[i] = !gate_drawn[i];
                if (D[o + 6] == 0) continue;
                rg_run = i; rg_k = 0;
                break;
            }
            if (rg_run == 0xFF) return;
        }
        const uint16_t o = run_at(rg_run);
        while (rg_k < D[o + 2]) {
            const uint8_t x = D[o + 1] + rg_k++;
            if ((uint8_t)(x - ring_left) >= RING_W || (uint8_t)(D[o] - ring_top) >= 15) { show_cell(x, D[o]); if (--left == 0) return; continue; }
            show_cell(x, D[o]);
            return;
        }
        rg_run = 0xFF;
    }
}

/* One 16x16 look as four hardware sprites, TL TR BL BR. */
static void put_sprite_look(uint8_t px, uint8_t py, uint8_t look);
static void put_world_look(int16_t x, int16_t y, uint8_t look) {
    if (x <= -16 || x >= 256 || y <= -16 || y >= 232) return;
    const uint8_t attr = mt[4][look] & 3;
    if (x >= 0 && x <= 240 && y >= 0 && y < 224) { /* all four */
        put_sprite_look((uint8_t)x, (uint8_t)y, look);
        return;
    }
    for (uint8_t q = 0; q < 4; q++) {
        const int16_t qx = x + ((q & 1) ? 8 : 0), qy = y + ((q & 2) ? 8 : 0);
        if (qx < 0 || qx > 248 || qy < 0 || qy >= 232) continue;
        oam_spr((uint8_t)qx, (uint8_t)qy, mt[q][look], attr);
    }
}
static void put_sprite_look(uint8_t px, uint8_t py, uint8_t look) {
    const uint8_t attr = mt[4][look] & 3;
    oam_spr(px, py, mt[0][look], attr);
    oam_spr(px + 8, py, mt[1][look], attr);
    oam_spr(px, py + 8, mt[2][look], attr);
    oam_spr(px + 8, py + 8, mt[3][look], attr);
}

/* The room's location sprites, read from the overlay once per room (room_sprites_init, from
 * draw_room) rather than every frame (S3d: the per-frame overlay walk cost the frame, measured).
 * At most 15: chr.js refuses a room that needs more (checkSpriteBudget). */
#define ROOM_LOC_MAX 15
static uint8_t rl_n;
static uint16_t rl_loc[ROOM_LOC_MAX];
static uint8_t rl_look[ROOM_LOC_MAX];
static int16_t rl_x[ROOM_LOC_MAX], rl_y[ROOM_LOC_MAX];
static uint8_t rl_sx[ROOM_LOC_MAX], rl_sy[ROOM_LOC_MAX], rl_vis[ROOM_LOC_MAX];

BANK2 static void room_sprites_init(void) {
    rl_n = 0;
    for (uint8_t i = 0; i < r_n_runs && rl_n < ROOM_LOC_MAX; i++) {
        const uint16_t o = run_at(i);
        if (D[o + 3] != KIND_LOCATION) continue;
        const uint16_t loc = rd16(o + 4);
        if (loc == 0 || loc > location_count) continue;
        const uint8_t look = D[off_loc_looks + loc - 1];
        if (look == 0) continue;
        rl_loc[rl_n] = loc;
        rl_x[rl_n] = ((int16_t)D[o + 1] + 1) << 4;
        rl_y[rl_n] = (((int16_t)D[o] + 1) << 4) - 1;
        rl_look[rl_n] = look;
        rl_n += 1;
    }
}

static uint8_t loc_done(uint16_t loc) {
    const uint16_t i = loc - 1;
    const uint8_t m = BIT8[(uint8_t)i & 7]; /* 0.8.0: by table (this runs per location sprite, every frame) */
    return ((MB[mb_off_loc_checked + (i >> 3)] | MB[mb_off_loc_known + (i >> 3)]) & m) != 0;
}

/* packedStepper.js engineEntries / engineSelectStep / enginePadA (the S7 pad layer and selection; ⚖ the maintainer
 * 2026-12-14 c99a6f27): the entries are this room's usable actions in name order, then Wait (name action_names + 1). */
static int16_t room_action_index(uint8_t name) {
    for (uint8_t k = 0; k < r_n_actions; k++) if (D[action_entry(k)] == name) return k;
    return -1;
}
#define MAX_ENTRIES 9 /* 8 actions a room (MAX_ROOM_ACTIONS) + Wait */
static uint8_t entries(uint8_t *out) {
    uint8_t n = 0;
    if (s_facing == NO_FACING) return 0;
    for (uint8_t name = 1; name <= action_names && n < MAX_ENTRIES - 1; name++) {
        const int16_t k = room_action_index(name);
        if (k >= 0 && action_usable((uint8_t)k)) out[n++] = name;
    }
    out[n++] = (uint8_t)(action_names + 1);
    return n;
}
static void select_on_arrive(void) {
    uint8_t list[MAX_ENTRIES];
    const uint8_t n = entries(list);
    if (n == 0) return;
    for (uint8_t i = 0; i < n; i++) if (list[i] == sel_action) return;
    sel_action = list[0];
}
static void select_step(int8_t delta) {
    uint8_t list[MAX_ENTRIES];
    const uint8_t n = entries(list);
    if (n == 0) return;
    int8_t at = delta > 0 ? -1 : 0;
    for (uint8_t i = 0; i < n; i++) if (list[i] == sel_action) at = (int8_t)i;
    at = (int8_t)(at + delta);
    if (at < 0) at = (int8_t)(n - 1);
    if (at >= (int8_t)n) at = 0;
    sel_action = list[(uint8_t)at];
}
static void select_next(void) { select_step(1); }
static uint8_t pad_a(void) {
    const uint8_t wait = (uint8_t)(action_names + 1);
    if (sel_action == wait) return IN_WAIT;
    int16_t k = sel_action == 0 ? -1 : room_action_index(sel_action);
    if (k < 0) {
        uint8_t list[MAX_ENTRIES];
        entries(list);
        sel_action = list[0];
        if (sel_action == wait) return IN_WAIT;
        k = room_action_index(sel_action);
    }
    return (uint8_t)(IN_USE + k);
}

/* The pause menu (0.6.0, S6; layout.json "menu"). Start opens it (PLAYING, or VANILLA in a room) and closes it.
 * The whole screen: one look per item id held (count >= 1), in item id order, no count; slot k at tile
 * (MENU_TILE_X + (k % MENU_PER_ROW) * MENU_PITCH, MENU_TILE_Y + (k / MENU_PER_ROW) * MENU_PITCH), so every look
 * is one attribute quadrant. An item's look is a SPRITE look (chr.js), so while the menu is open the background
 * palettes are the data's sprite palettes (a sprite's colour 0 is see-through, a bg's colour 0 the backdrop: the
 * same byte), and its metatile's tiles and sub-palette are drawn as background. chr.js refuses a world with more
 * item looks than the menu's slots. While it is open the d-pad and A do nothing; the ring still applies, and a
 * kind newly held appears (one slot a frame through the vblank buffer); ARRIVE / PARK close it first. */
#define MENU_SLOTS (MENU_ROWS * MENU_PER_ROW)
static uint8_t menu_drawn[MENU_SLOTS]; /* the look drawn in slot k, 0 = blank */
static uint8_t menu_want[MENU_SLOTS];

static void menu_tile(uint8_t k, uint8_t *tx, uint8_t *ty) {
    *tx = (uint8_t)(MENU_TILE_X + (k % MENU_PER_ROW) * MENU_PITCH);
    *ty = (uint8_t)(MENU_TILE_Y + (k / MENU_PER_ROW) * MENU_PITCH);
}

/* menu_want = the looks of the held kinds in item id order, then 0. S7 (⚖ the maintainer 2026-12-14 bdd7c58b,
 * c99a6f27), in a room with item actions the menu is grouped: the entries (this room's usable actions, each its icon
 * item's look, in name order) from slot 0, ceil(action_names / 7) rows of them; Wait on the next row; then the other
 * held items from a fresh row (an action's icon item is not repeated there while the action is listed). menu_entry[k]
 * = the entry name in slot k (0 = not selectable). The marker '>' sits in the 2-tile gap left of the selected entry. */
static uint8_t menu_entry[MENU_SLOTS];
#define NO_MARKER 0xFF
static uint8_t marker_want = NO_MARKER, marker_drawn = NO_MARKER;
static uint16_t off_action_menu; /* header 0x3A */
static uint8_t is_listed_icon(uint16_t id, const uint8_t *list, uint8_t n) {
    for (uint8_t i = 0; i < n; i++) {
        if (list[i] > action_names) continue;
        if (rd16(off_action_menu + (uint16_t)(list[i] - 1) * 2) == id) return 1;
    }
    return 0;
}
BANK2 static void menu_wanted(void) {
    uint8_t k = 0;
    uint8_t list[MAX_ENTRIES];
    const uint8_t n = (action_names != 0 && off_action_menu != 0) ? entries(list) : 0;
    for (uint8_t i = 0; i < MENU_SLOTS; i++) menu_entry[i] = 0;
    marker_want = NO_MARKER;
    if (n != 0) {
        const uint8_t a_rows = (uint8_t)((action_names + MENU_PER_ROW - 1) / MENU_PER_ROW);
        for (uint8_t i = 0; i < n; i++) {
            /* the actions from slot 0; Wait (the last entry) first in the row after the actions' rows */
            const uint8_t slot = (i == n - 1) ? (uint8_t)(a_rows * MENU_PER_ROW) : i;
            const uint8_t look = (i == n - 1) ? D[off_action_menu + (uint16_t)action_names * 2]
                : D[off_item_looks + rd16(off_action_menu + (uint16_t)(list[i] - 1) * 2) - 1];
            while (k < slot) menu_want[k++] = 0;
            menu_want[k] = look;
            menu_entry[k] = list[i];
            if (list[i] == sel_action) marker_want = k;
            k++;
        }
        while (k < (uint8_t)((a_rows + 1) * MENU_PER_ROW)) menu_want[k++] = 0;
    }
    for (uint16_t id = 1; id <= item_count && k < MENU_SLOTS; id++) {
        if (inv[id] == 0) continue;
        if (n != 0 && is_listed_icon(id, list, n)) continue;
        const uint8_t look = D[off_item_looks + id - 1];
        if (look == 0 || look > look_count) continue;
        menu_want[k++] = look;
    }
    while (k < MENU_SLOTS) menu_want[k++] = 0;
}

BANK2 static void put_menu_look(uint8_t tx, uint8_t ty, uint8_t look) {
    for (uint8_t half = 0; half < 2; half++) {
        vram_adr(NTADR_A(tx, ty + half));
        vram_put(mt[half * 2][look]);
        vram_put(mt[half * 2 + 1][look]);
    }
    uint8_t ai, am, ab;
    attr_of(tx, ty, mt[4][look], &ai, &am, &ab);
    attr_buf[ai] |= ab;
}

BANK2 static void open_menu(void) {
    menu_open = 1;
    vram_upd[0] = NT_UPD_EOF; /* no door cell lands on the menu */
    use_art(menu_art);
    ppu_off();
    scroll(0, 0); /* the menu is never scrolled; closing it (draw_room) sets the room's scroll again */
    vram_adr(NAMETABLE_A);
    vram_fill(TILE_BLANK, 960);
    for (uint8_t i = 0; i < 128; i++) attr_buf[i] = 0;
    cam_left = 0;
    menu_wanted();
    for (uint8_t k = 0; k < MENU_SLOTS; k++) {
        const uint8_t look = menu_want[k];
        menu_drawn[k] = look;
        if (!look) continue;
        uint8_t tx, ty;
        menu_tile(k, &tx, &ty);
        put_menu_look(tx, ty, look);
    }
    marker_drawn = marker_want;
    if (marker_want != NO_MARKER) {
        uint8_t tx, ty;
        menu_tile(marker_want, &tx, &ty);
        put_menu_look((uint8_t)(tx - 2), ty, D[off_action_menu + (uint16_t)action_names * 2 + 1]);
    }
    vram_adr(NAMETABLE_A + 960);
    vram_write(attr_buf, 64);
    pal_bg(D + art_at + 16);
    menu_dirty = 0;
    menu_stale = 1;
    ppu_on_all();
    prev_pad = pad_poll(0); /* as draw_room: the frames with rendering off polled nothing */
}

/* A kind held since the menu was drawn, or the selection moved: queue the first slot that differs, then the marker
 * (blank the old, draw the new), one cell a frame. */
BANK2 static void redraw_menu(void) {
    if (!menu_dirty) return;
    menu_wanted();
    for (uint8_t k = 0; k < MENU_SLOTS; k++) {
        if (menu_want[k] == menu_drawn[k]) continue;
        menu_drawn[k] = menu_want[k];
        uint8_t tx, ty;
        menu_tile(k, &tx, &ty);
        queue_cell(tx, ty, menu_want[k]);
        return;
    }
    if (marker_drawn != marker_want) {
        uint8_t tx, ty;
        if (marker_drawn != NO_MARKER) {
            menu_tile(marker_drawn, &tx, &ty);
            queue_cell((uint8_t)(tx - 2), ty, 0);
            marker_drawn = NO_MARKER;
            return;
        }
        menu_tile(marker_want, &tx, &ty);
        queue_cell((uint8_t)(tx - 2), ty, D[off_action_menu + (uint16_t)action_names * 2 + 1]);
        marker_drawn = marker_want;
        return;
    }
    menu_dirty = 0;
}

/* While the menu is open: Start closes it (the room drawn again). S7, in a room with item actions: the d-pad moves
 * the marker over the entries and moving it IS the selection (left/up previous, right/down next, cyclic), Select
 * = next (packedStepper.js engineMenuMove); A and B do nothing. */
BANK2 static void menu_input(void) {
    const uint8_t pad = pad_poll(0);
    const uint8_t pressed = pad & (uint8_t)~prev_pad;
    prev_pad = pad;
    if (pressed & PAD_START) {
        menu_open = 0; /* main draws the room (bank 1) */
        return;
    }
    if (s_facing == NO_FACING) return;
    if (pressed & (PAD_SELECT | PAD_RIGHT | PAD_DOWN)) { select_step(1); menu_dirty = 1; }
    else if (pressed & (PAD_LEFT | PAD_UP)) { select_step(-1); menu_dirty = 1; }
}

/* The player first (lowest OAM index: drawn over everything), then each location of the room
 * whose check is not done (loc_checked | loc_known), as its look; nothing while the pause menu is up. chr.js refuses a
 * world whose room needs more than 8 sprites on a line or 64 in all. */
static void put_sprites(void) {
    if (menu_open || menu_stale) return;
    if (rom_state != RS_PLAYING && rom_state != RS_EXIT_PENDING && !(rom_state == RS_VANILLA && s_room != 0)) return;
    uint8_t player = look_player;
    if (s_facing < 4 && look_facing[s_facing] != 0) player = look_facing[s_facing];
    int16_t px = ((int16_t)s_x + 1) << 4, py = (((int16_t)s_y + 1) << 4) - 1;
    /* while the camera follows a step the player slides with it (its screen place is the resting one) */
    if (cam_left) {
        if (cam_dir == 1) px -= cam_left; else if (cam_dir == 3) px += cam_left;
        else if (cam_dir == 2) py -= cam_left; else py += cam_left;
    }
    put_world_look(px - scr_x, py - scr_y, player);
    if (rl_stale) { /* the scroll moved: where each location sprite is on screen (2 = whole, 1 = partly, 0 = off) */
        rl_stale = 0;
        for (uint8_t i = 0; i < rl_n; i++) {
            const int16_t x = rl_x[i] - scr_x, y = rl_y[i] - scr_y;
            rl_vis[i] = (x <= -16 || x >= 256 || y <= -16 || y >= 232) ? 0 : (x >= 0 && x <= 240 && y >= 0 && y < 224) ? 2 : 1;
            rl_sx[i] = (uint8_t)x;
            rl_sy[i] = (uint8_t)y;
        }
    }
    for (uint8_t i = 0; i < rl_n; i++) {
        if (!rl_vis[i] || loc_done(rl_loc[i])) continue;
        if (rl_vis[i] == 2) put_sprite_look(rl_sx[i], rl_sy[i], rl_look[i]);
        else put_world_look(rl_x[i] - scr_x, rl_y[i] - scr_y, rl_look[i]);
    }
}
extern volatile uint8_t OAM_BUF[256]; /* neslib's sprite buffer: y, tile, attributes, x a sprite */
/* From sprite 0 on, then only the sprites not drawn are hidden (S15: oam_clear hid all 64 first). With all 64 drawn the
 * index is back at 0, as with none drawn: the last sprite's y tells them apart (240 = hidden, and put_sprites writes
 * below 232 only), so it is hidden before. */
static void draw_sprites(void) {
    OAM_BUF[63 * 4] = 240;
    oam_set(0);
    put_sprites();
    if (oam_get() != 0 || OAM_BUF[63 * 4] == 240) oam_hide_rest();
}

/* ---- packedStepper.js engine loop, transcribed ---- */

/* engineCheckGoal: goal = 1 once the header's goal item is held; never cleared. goal_item 0
 * (no item goal, e.g. a constant-true completion) -> never set (S3b spec delta, section 4). */
static void check_goal(void) {
    if (goal_item != 0 && goal_item <= item_count && inv[goal_item] >= 1 && !goal) {
        goal = 1;
        MB[MB_GOAL] = 1;
    }
}

/* engineGrant: +1, saturating at COUNT_MAX; an id outside 1..item_count grants nothing. */
static void grant(uint16_t item) {
    if (item >= 1 && item <= item_count && inv[item] < COUNT_MAX) {
        set_count((uint8_t)item, (uint8_t)(inv[item] + 1)); gates_dirty = 1; menu_dirty = 1;
        /* v5: a latch's event item puts its button down (tokens, look), and S20 a rope's or a pole's. No other item does: the
         * whole pass only for a button this item names that is not down yet */
        if (s_room != 0) {
            uint16_t e = r_off_buttons + 5;
            for (uint8_t b = 0; b < r_n_buttons; b++, e += BUTTON_ENTRY_BYTES) {
                if (D[e] != (uint8_t)item || (btn_down[b >> 3] & BIT8[b & 7])) continue;
                after_step(AFTER_TOKENS);
                break;
            }
        }
    }
    check_goal();
}

/* the world's starting items (header 0x33: how many, one id byte each, right after the item table). VANILLA only: a
 * host sends them itself, through the ring (spec 6.3) */
BANK1 static void start_items(void) {
    const uint8_t *p = D + rd16(0x18) + item_count;
    for (uint8_t n = D[0x33]; n != 0; n--) grant(*p++);
}

/* engineArrive: refuses an id outside 1..entrance_count (returns 0). */
BANK1 static uint8_t engine_arrive(uint16_t entrance_id) {
    if (entrance_id < 1 || entrance_id > entrance_count) return 0;
    ppu_off(); /* S10: a big room's load takes over a frame, so it runs inside the blank draw_room needs anyway */
    arrive(entrance_id);
    select_on_arrive(); /* S7: the selection stays if still an entry, else the first */
    pending_exit = 0;
    set_state(vanilla ? RS_VANILLA : RS_PLAYING);
    mb_put_place();
    draw_room();
    return 1;
}

/* spec 6.3: apply the slots the host has sent, at a safe point (between steps, PLAYING only).
 * engineApplyItem per slot. A ring id this ROM does not know (0, above item_count, the reserved
 * 0x8000+ shared ids) is processed and grants nothing.
 * DIFFERS: spec 6.3 drains the ring at the safe point; 0.5.0 applies AT MOST ONE slot a frame (each
 * frame is a safe point), so a burst of N items takes N frames. Draining a reconnect's burst (up
 * to ring_slots items) in one frame, with the gate re-evaluation and the door repaint it causes,
 * overran the frame in procgen_topdown AP_1's busiest room and lost a 1-frame press (S4b,
 * measured). items_processed still advances slot by slot, so the host side of 6.3 is unchanged. */
static void apply_ring(void) {
    const uint16_t sent = mb_get16(MB_ITEMS_SENT);
    if (items_processed != sent) {
        const uint16_t slot = mb_off_ring + (uint16_t)((items_processed & (RING_SLOTS - 1)) * 4);
        const uint16_t item = (uint16_t)MB[slot] | ((uint16_t)MB[slot + 1] << 8);
        if (item == 0 || item > item_count) n_ring_unknown += 1;
        grant(item);
        items_processed += 1;
        mb_put16(MB_ITEMS_PROCESSED, items_processed);
    }
}

/* a refused step's push is undone: the block is back where it was, out of the sink if it sank */
BANK1 __attribute__((noinline)) static void unpush(void) {
    const uint8_t i = moved_block;
    if (BLK[i] != NO_CELL) mark_dirty(BLK[i]);
    BLK[i] = moved_from;
    mark_dirty(BLK[i]);
    push_hold = 1;
}
/* 0.12.0: a refused exit takes back exactly the checks its step set (one set before it, or known, was not set by it) */
BANK1 static void unmark(uint16_t check) {
    if (check == 0) return;
    const uint16_t i = check - 1;
    MB[mb_off_loc_checked + (i >> 3)] &= (uint8_t)~BIT8[(uint8_t)i & 7];
    marked_any = 1;
}
/* packedStepper.js undoStep (STAY): the step the host refused did not happen. The region stays what it is now: an accepted
 * crossing in the same step has changed it. */
BANK1 static void undo_step(void) {
    s_x = s_from_x;
    s_y = s_from_y;
    for (uint8_t i = 0; i < 4; i++) ST[ST_LATCHED + i] = ST[ST_LATCHED_BEFORE + i];
    s_facing = facing_before;
    if (r_pull_n != 0) ST[ST_ARMED] = ST[ST_ARMED_BEFORE];
    s_turn -= 1;
    mb_put32(MB_STEP, s_turn);
    if (pushed) unpush();
    marked_any = 0;
    for (uint8_t i = 0; i < marked_n; i++) unmark(OPENQ[i]);
    unmark(marked_loc);
    marked_n = 0;
    marked_loc = 0;
    if (marked_any) loc_seq += 1; /* the bits changed: the host reads them again */
    open_n = 0;
    tokens_stale = 1; /* a lock's latch was put back above */
    after_step(AFTER_TOKENS); /* v4: the stance changed, so the tokens do; not a step: nothing latches */
}

/* engineCommand (spec 6.2). Any command is acked; one the state does not take is ignored. */
static void handle_command(void) {
    const uint8_t seq = MB[MB_CMD_SEQ]; /* sequence byte first, then the payload (spec 1) */
    if (seq == MB[MB_CMD_ACK]) return;
    const uint8_t cmd = MB[MB_CMD];
    const uint16_t arg = mb_get16(MB_CMD_ARG);
    uint8_t done = 0;
    if (!vanilla) {
        /* the pause menu closes first (S6); the command then runs as it would with the menu closed */
        if (menu_open && (cmd == CMD_ARRIVE || cmd == CMD_PARK)) menu_open = 0;
        const uint8_t st = rom_state;
        if (cmd == CMD_ARRIVE) {
            /* ARRIVE in AWAIT_ARRIVAL, as the answer to an exit, as a host warp while PLAYING,
             * or to leave PARKED. */
            if (st == RS_EXIT_PENDING && pending_cross != 0) {
                /* v5: the crossing is answered: the region changes, nothing else (one world, one visit); then the exit
                 * the same step landed on */
                s_room = pending_cross;
                gates_room = s_room;
                pending_cross = 0;
                set_state(RS_PLAYING);
                mb_put_place();
                commit_opens(); /* v7: the step is accepted: what it opened */
                check_loc(loc_after_cross); /* the step's location, filed under the region arrived in */
                loc_after_cross = 0;
                const uint16_t x = exit_after_cross;
                exit_after_cross = 0;
                if (x != 0) take_exit(x, exit_after_cross_entrance);
                done = 1;
            } else if (st == RS_AWAIT_ARRIVAL || st == RS_PLAYING || st == RS_EXIT_PENDING || st == RS_PARKED) {
                done = engine_arrive(arg);
            }
        } else if (cmd == CMD_PARK) {
            /* PARK while PLAYING, or as the answer to an exit (another ROM): blank and wait. */
            if (st == RS_PLAYING || st == RS_EXIT_PENDING) {
                pending_exit = 0;
                pending_cross = exit_after_cross = loc_after_cross = 0;
                open_n = 0;
                held_press = 0;
                set_state(RS_PARKED);
                ppu_off();
                done = 1;
            }
        } else if (cmd == CMD_STAY) {
            /* STAY: a refused crossing is no step (⚖ the maintainer 2026-12-16 59d4df8d, f0db5ddb), and neither is a
             * refused exit (⚖ the maintainer 2026-12-16 691fd225): all the step did is undone, its checks too. After an
             * accepted crossing only the region stays the new one (⚖ the maintainer 2026-12-17 452d67bc) */
            if (st == RS_EXIT_PENDING) {
                undo_step();
                busy = 1; /* as much work as a step: an item, a press and a scroll wait for the next frame */
                pending_exit = 0;
                pending_cross = exit_after_cross = loc_after_cross = 0;
                set_state(RS_PLAYING);
                mb_put_place();
                done = 1;
            }
        }
    }
    last_cmd = cmd;
    last_cmd_done = done;
    n_cmds += 1;
    MB[MB_LOC_SEQ] = loc_seq; /* what the command reported or took back, before its ack */
    MB[MB_CMD_ACK] = seq;
}

/* 6.2 step 2: the payload, then event_seq, then EXIT_PENDING (input frozen) */
static void raise_event(uint8_t type, uint16_t arg) {
    MB[MB_EVENT_TYPE] = type;
    mb_put16(MB_EVENT_ARG, arg);
    event_seq += 1;
    MB[MB_EVENT_SEQ] = event_seq;
    set_state(RS_EXIT_PENDING);
}
/* the exit a step landed on: VANILLA takes it, a host is told */
static void take_exit(uint16_t exit, uint16_t entrance) {
    if (vanilla) {
        if (entrance != 0) engine_arrive(entrance);
        return;
    }
    raise_event(EV_EXIT_TAKEN, exit);
    pending_exit = exit;
}

/* 6.4: the bit; the caller's step or command writes loc_seq when it is over, so after the event of an exit it landed on
 * (0.12.0: a host that reads in the middle of the frame never sees new bits announced without their exit). A location loc_checked or loc_known already has is done (VANILLA grants its item) */
BANK1 static uint8_t mark_check(uint16_t loc) { /* 1 = newly checked */
    if (loc == 0) return 0;
    const uint16_t i = loc - 1;
    const uint16_t b = i >> 3;
    const uint8_t m = BIT8[(uint8_t)i & 7];
    if ((MB[mb_off_loc_checked + b] | MB[mb_off_loc_known + b]) & m) return 0;
    MB[mb_off_loc_checked + b] |= m;
    loc_seq += 1;
    n_loc_new += 1;
    return 1;
}
static void check_loc(uint16_t loc) {
    if (!mark_check(loc)) return;
    marked_loc = loc;
    if (vanilla && last_loc_item != 0) {
        grant(last_loc_item);
        n_vanilla_grants += 1;
    }
}
/* v7 (S11), packedStepper.js engineCheckOpens: the checks of what the step opened, in order; VANILLA gives each its event
 * item. Run when the step is over (a step a host must answer as a crossing: at ARRIVE(0)). */
BANK1 static void commit_opens(void) {
    const uint8_t n = open_n;
    open_n = 0;
    marked_n = n;
    for (uint8_t i = 0; i < n; i++) {
        const uint16_t check = OPENQ[i];
        if (!mark_check(check)) { OPENQ[i] = 0; continue; }
        if (!vanilla || off_check_items == 0) continue;
        const uint8_t item = D[off_check_items + check - 1];
        if (item == 0) continue;
        grant(item);
        n_vanilla_grants += 1;
    }
}

/* engineInput: stepPacked, then 6.4 (loc_checked; VANILLA grants the vanilla item), then
 * 6.2 (host: EXIT_TAKEN + EXIT_PENDING; VANILLA: ARRIVE(vanilla_entrance)). */
static void handle_input(void) {
    const uint8_t pad = pad_poll(0);
    const uint8_t edge = pad & (uint8_t)~prev_pad;
    prev_pad = pad;
    /* Q-S8-3 (⚖ the maintainer 2026-12-14 31a25dc5, "Hold and apply"): while a push's cells are redrawn, a press is
     * held (with B as it was then) and applied once, on the first frame after the last cell */
    if (push_hold || cam_left || item_first || busy) {
        if (edge) { held_press |= edge; held_b = (uint8_t)(pad & PAD_B); }
        return;
    }
    uint8_t pressed = edge, bdown = (uint8_t)(pad & PAD_B);
    if (held_press) { pressed = (uint8_t)(held_press | edge); bdown = held_b; held_press = 0; }
    if (pressed & PAD_START) { map_a000(2); open_menu(); map_a000(1); return; } /* the pause menu (S6): no step this frame */
    uint8_t in;
    uint8_t dir = 0xFF;
    if (pressed & PAD_UP) dir = IN_N;
    else if (pressed & PAD_RIGHT) dir = IN_E;
    else if (pressed & PAD_DOWN) dir = IN_S;
    else if (pressed & PAD_LEFT) dir = IN_W;
    if (s_facing == NO_FACING) {
        /* a room without item actions: 0.6.0's mapping */
        if (dir != 0xFF) in = dir;
        else if (pressed & PAD_A) in = IN_WAIT;
        else return;
    } else {
        /* packedStepper.js enginePad (S7): Select picks the next usable action (not an input); B held + d-pad
         * turns; the d-pad moves; A uses the selected action */
        if (pressed & PAD_SELECT) { select_next(); return; }
        if (dir != 0xFF) in = bdown ? (uint8_t)(IN_TURN + dir) : dir;
        else if (pressed & PAD_A) { in = pad_a(); if (in == 0xFF) return; }
        else return;
    }
    /* spec 4: gate_mode is read at every step; spec 8: VANILLA is ROM_RULES */
    gate_mode = vanilla ? GATE_MODE_ROM_RULES : MB[MB_GATE_MODE];
    n_inputs += 1;
    last_input = in;
    const uint8_t fx = s_x, fy = s_y, ff = s_facing;
    pushed = 0;
    if (!step_packed(in)) {
        last_refused = 1; /* spec 10: a refused move is not a step */
        n_refusals += 1;
        /* the maze's facingAfterBump: a refused move still turns a player who has a facing */
        if (in <= IN_W && s_facing != NO_FACING) { s_facing = in; MB[MB_FACING] = s_facing; }
        if (r_lane_token != 0 || r_pull_n != 0) busy = 1; /* S15, S17: the lane test is a step's last: an item in the same frame overran it (measured), so it waits one */
        return;
    }
    last_refused = 0;
    s_from_x = fx;
    s_from_y = fy;
    /* 0.14.0: the cell the step ENDS on, a reel's too, so a WAIT can cross.
     * v5: a step onto a cell another member of the room's shared world owns is a CROSSING (packedStepper.js crossAt) */
    uint16_t cross = 0;
    if (r_off_owner != 0 && (s_x != fx || s_y != fy)) {
        const uint16_t c = cell_of(s_x, s_y);
        uint8_t m = D[r_off_owner + (r_owner_bytes ? c : c >> 1)]; /* v8: 4 bits a cell, the even one low; or a byte */
        if (!r_owner_bytes) { if (c & 1) m >>= 4; else m &= 15; }
        if (m != 0) cross = rd16(r_off_members + (uint16_t)(m - 1) * 2);
        if (cross == s_room) cross = 0;
    }
    marked_n = 0;
    marked_loc = 0;
    if (cross != 0 || last_exit != 0) {
        for (uint8_t i = 0; i < 4; i++) ST[ST_LATCHED_BEFORE + i] = ST[ST_LATCHED + i];
        facing_before = ff;
    }
    after_step(AFTER_STEP); /* v4: latches, tokens, button looks; v7: the locks */
    note_open(last_open);   /* v7: the obstacle stepped onto */
    if (cross == 0 || vanilla) commit_opens();
    busy = 1;
    if (pushed) push_hold = 1;
    mb_put32(MB_STEP, s_turn);
    mb_put_place();
    /* A host answers a crossing first, and a refused one is no step: what the step opened (v7)
     * and landed on is told on ARRIVE(0), never on STAY */
    if (cross != 0) {
        if (vanilla) {
            s_room = cross; /* no host: the ROM crosses itself */
            gates_room = cross; /* one world: the gate answers stand */
            mb_put_place();
        } else {
            raise_event(EV_CROSS_TAKEN, cross);
            pending_cross = cross;
            exit_after_cross = last_exit;
            exit_after_cross_entrance = last_exit_entrance;
            loc_after_cross = last_loc;
            return;
        }
    }
    check_loc(last_loc);
    if (last_exit != 0) take_exit(last_exit, last_exit_entrance);
    MB[MB_LOC_SEQ] = loc_seq; /* after the event: the spec's sequence byte last */
}

/* ---- boot (spec 6.1 step 1) ---- */
BANK2 static uint8_t data_ok(void) {
    if (D[0] != 'A' || D[1] != 'P' || D[2] != 'M' || D[3] != 'Z') { fail(ERR_NO_DATA); return 0; }
    if (D[4] != ENGINE_DATA_FORMAT_VERSION) { fail(ERR_BAD_FORMAT_VERSION); return 0; }
    room_count = rd16(0x06);
    item_count = rd16(0x08);
    location_count = rd16(0x0A);
    entrance_count = rd16(0x0E);
    gate_count = rd16(0x10);
    start_entrance = rd16(0x12);
    goal_item = rd16(0x14);
    off_regions = rd16(0x16);
    off_entrances = rd16(0x1A);
    off_gates = rd16(0x1C);
    off_bytecode = rd16(0x1E);
    off_art = rd16(0x20);
    art_set_bytes = rd16(0x22);
    off_chr = rd16(0x24);
    chr_tiles = rd16(0x26);
    off_item_looks = rd16(0x28);
    off_loc_looks = rd16(0x2A);
    look_count = D[0x2C];
    menu_art = D[0x35];
    use_art(0);
    look_floor = D[0x2D];
    look_wall = D[0x2E];
    look_exit = D[0x2F];
    look_entrance = D[0x30];
    look_player = D[0x31];
    action_names = D[0x32];
    for (uint8_t f = 0; f < 4; f++) look_facing[f] = D[0x36 + f];
    off_action_menu = rd16(0x3A);
    {
        const uint16_t bl = rd16(0x3C);
        token_count = D[0x3E];
        off_check_items = rd16(0x42); /* v7 (S11) */
        if (bl != 0) {
            look_block_walk = D[bl];
            look_block_struck = D[bl + 1];
            look_button_up = D[bl + 2];
            look_button_down = D[bl + 3];
            off_token_gates = bl + 4;
        }
    }
    if (room_count == 0) { fail(ERR_NO_DATA); return 0; }
    /* the art: 1..256 tiles; every fixed look a real id (gate/location looks are checked where
     * they are drawn: an id outside 1..look_count is never in packWorld's output) */
    if (chr_tiles == 0 || chr_tiles > 256 || look_count == 0) { fail(ERR_BAD_ART); return 0; }
    if (look_floor == 0 || look_floor > look_count || look_wall == 0 || look_wall > look_count ||
        look_exit == 0 || look_exit > look_count || look_entrance == 0 || look_entrance > look_count ||
        look_player == 0 || look_player > look_count) { fail(ERR_BAD_ART); return 0; }
    for (uint8_t f = 0; f < 4; f++) if (look_facing[f] > look_count) { fail(ERR_BAD_ART); return 0; }
    /* DIFFERS: ids are u16 in the data; v0.x holds counts in a 256-byte array and the
     * mirror's gate bits in 32 bytes, so it refuses worlds over 255 items / 256 gates. */
    if (item_count + token_count > 255) { fail(ERR_TOO_MANY_ITEMS); return 0; }
    if (gate_count > 256) { fail(ERR_TOO_MANY_GATES); return 0; }
    mb_off_ring = 64;
    mb_off_loc_checked = mb_off_ring + RING_SLOTS * 4;
    mb_off_loc_known = mb_off_loc_checked + bit_bytes(location_count);
    mb_off_gates = mb_off_loc_known + bit_bytes(location_count);
    if (mb_off_gates + bit_bytes(gate_count) > MAILBOX_MAX) { fail(ERR_MAILBOX_TOO_BIG); return 0; }
    return 1;
}

static void mmc3_init(void) {
    /* The SDK's reset-fixed stub sets R6 = 0 but writes R7's value to $8000 instead of
     * $8001, so set both banks here. Code runs from the fixed $C000-$FFFF. */
    map_data(0);
    map_a000(1);
    *(volatile uint8_t *)0xA000 = 0; /* nametables A | B side by side */
    *(volatile uint8_t *)0xA001 = 0x80; /* PRG-RAM enabled, writable (spec 11) */
}

static uint32_t tick;
static void frame_tick(void) {
    ppu_wait_nmi();
    tick += 1;
    mb_put32(MB_TICK, tick);
}

int main(void) {
    mmc3_init();
    /* spec 6.1.1. DIFFERS (spec gap, see the S2 as-built): no BATTERY_MAILBOX, but PRG-RAM
     * survives a soft reset, so a valid block keeps its nonce; a cold RAM starts from 0. */
    uint8_t nonce = 0;
    if (MB[MB_MB_MAGIC] == 'A' && MB[MB_MB_MAGIC + 1] == 'P' && MB[MB_MB_MAGIC + 2] == 'M' &&
        MB[MB_MB_MAGIC + 3] == 'B' && MB[MB_MB_LAYOUT] == SPEC_MAJOR) {
        nonce = MB[MB_BOOT_NONCE];
    }
    for (uint16_t i = 0; i < MAILBOX_MAX; i++) MB[i] = 0; /* rom_state = BOOTING */
    for (uint16_t i = 0; i < DBG_SIZE; i++) DBG[i] = 0;
    /* spec 6.3: the inventory is exactly the applied items, zeroed with the mailbox */
    for (uint16_t i = 0; i < 256; i++) inv[i] = 0;
    nonce += 1;
    if (nonce == 0) nonce = 1;
    MB[MB_BOOT_NONCE] = nonce;
    MB[MB_MB_MAGIC] = 'A';
    MB[MB_MB_MAGIC + 1] = 'P';
    MB[MB_MB_MAGIC + 2] = 'M';
    MB[MB_MB_MAGIC + 3] = 'B';
    MB[MB_MB_LAYOUT] = SPEC_MAJOR;

    ppu_off();
    pal_bg(PAL_BOOT);
    pal_spr(PAL_BOOT);
    bank_bg(0);
    bank_spr(0);
    vram_adr(NAMETABLE_A);
    vram_fill(TILE_BLANK, 1024);
    vram_adr(NAMETABLE_B); /* the rows a 14-tall room's 8 px scroll brings in at the bottom (S7): blank */
    vram_fill(TILE_BLANK, 1024);

    gates_dirty = 1;
    rom_state = RS_BOOTING;
    map_a000(2);
    const uint8_t ok = data_ok();
    map_a000(1);
    if (!ok) {
        /* the error screen: every palette entry red, so the screen is red whatever CHR-RAM holds;
         * rom_state stays BOOTING */
        pal_bg(PAL_ERR);
        pal_spr(PAL_ERR);
        ppu_on_all();
        for (;;) { frame_tick(); eval_room_gates(); mirror_update(); }
    }
    /* the art: the data's CHR tiles into CHR-RAM (pattern table 0, shared by the background
     * and the sprites), then its 32 palette bytes */
    vram_adr(0x0000);
    vram_write(D + off_chr, chr_tiles * CHR_TILE_BYTES);
    pal_bg(D + art_at);
    pal_spr(D + art_at + 16);
    vram_upd[0] = NT_UPD_EOF;
    set_vram_update(vram_upd);
    ppu_on_all();
    set_state(RS_BOOT_WAIT);
    eval_room_gates();
    mirror_update();

    /* spec 6.1.2: the restore window */
    uint8_t waited = 0;
    for (;;) {
        frame_tick();
        if (MB[MB_HOST_ACK] == nonce) break;
        if (++waited >= BOOT_WAIT_FRAMES) {
            /* spec 6.1.5 + 8: no host this boot. ROM_RULES, start at start_entrance. */
            vanilla = 1;
            gate_mode = GATE_MODE_ROM_RULES;
            set_state(RS_VANILLA);
            start_items();
            engine_arrive(start_entrance);
            break;
        }
    }
    if (!vanilla) {
        /* spec 6.1.4: read gate_mode (persist: none in v1 data), then wait for ARRIVE */
        gate_mode = MB[MB_GATE_MODE];
        set_state(RS_AWAIT_ARRIVAL);
    }
    eval_room_gates();
    mirror_update();

    for (;;) {
        frame_tick();
        vram_upd[0] = NT_UPD_EOF; /* the NMI has written last frame's door cells */
        busy = 0;
        handle_command(); /* 0.12.0: an undone step (STAY) is a step's work: `busy`, as below */
        /* 0.11.0 (⚖ the maintainer 2026-12-16 59d4df8d): an item that has waited goes first, and a press on that frame is
         * held and applied on the next: else taps in a scrolling room kept an item waiting for as long as they went on */
        item_first = 0;
        if (item_due && rom_state == RS_PLAYING && !cam_left && !busy) { apply_ring(); item_due = 0; item_first = 1; }
        const uint8_t in_room = rom_state == RS_PLAYING || (rom_state == RS_VANILLA && s_room != 0);
        /* the menu was closed by a command that drew no room (an ARRIVE refused): draw it */
        if (menu_stale && !menu_open && in_room) draw_room();
        if (in_room) { if (menu_open) { map_a000(2); menu_input(); map_a000(1); if (!menu_open) draw_room(); } else handle_input(); }
        else if (rom_state == RS_EXIT_PENDING && pending_cross != 0) {
            /* v5 (⚖ the maintainer 2026-12-14 2400afbb, "Hold it too"): a press during a crossing's round trip is held
             * (with B as it was) and applied once, on the first frame the crossing is answered */
            const uint8_t pad = pad_poll(0), edge = pad & (uint8_t)~prev_pad;
            prev_pad = pad;
            if (edge) { held_press |= edge; held_b = (uint8_t)(pad & PAD_B); }
        }
        else prev_pad = pad_poll(0); /* frozen: a press held through EXIT_PENDING is not replayed */
        /* S10: an item waits for a scroll to end (4 frames, plus the step's own); the ring keeps its place, none is lost.
         * 0.11.0 (S11): and it waits out the frame that took a step (`busy`): a step that opens something and an item in
         * the same frame overran it (measured; ⚖ the maintainer 2026-12-16 9b9100a7) */
        if (!item_first) {
            if (rom_state == RS_PLAYING && !cam_left && !busy) apply_ring();
            else if (busy || cam_left) item_due = items_processed != mb_get16(MB_ITEMS_SENT);
        }
        eval_room_gates(); /* the state after this frame's commands, ring and input */
        if (menu_open) { if (menu_dirty) { map_a000(2); redraw_menu(); map_a000(1); } }
        else if (!menu_stale && (in_room || rom_state == RS_EXIT_PENDING)) {
            if (r_lane_token != 0 || r_pull_n != 0) { /* S15: the lanes (S17: the pulls' dots) turn in the same picture as the step's sprites */
                const uint8_t was = lanes_armed;
                lanes_now();
                if (was != lanes_armed) lanes_palette();
            }
            if (!camera_tick() && !busy && !redraw_cells()) redraw_gates();
        }
        draw_sprites();
        mirror_update();
    }
}
