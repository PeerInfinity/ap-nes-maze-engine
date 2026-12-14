/*
 * ap-nes-maze-engine v0.6 (S6): a generic, data-driven NES maze player.
 *
 * The executable spec is Archipelago-CC's frontend/modules/nesRom/packedStepper.js
 * (stepPacked, gateOpen, arrive, and since S3b the engine loop: createEngine,
 * engineInput, engineCommand, engineApplyItem) and ruleBytecode.js (evalBytecode).
 * The functions below are TRANSCRIBED from them; every place the C has to differ is
 * marked "DIFFERS:" and listed in the as-builts (S2, S3b).
 *
 * The world data is APMZ v2 (packWorld.js) in the data slot (PRG bank 0, $8000). v2 carries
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
 * STUBBED (layout.json "features_stubbed"): persist (no persist bits in the data).
 */
#include <stdint.h>
#include <neslib.h>
#include "layout.h"

/* ---- the APMZ v2 data (dataFormat.js / packWorld.js) ---- */
extern const uint8_t data_slot[]; /* linker symbol at DATA_SLOT_ADDR (layout.ld) */
#define D data_slot

#define APMZ_HEADER_BYTES 64
#define ROOM_ENTRY_BYTES 8
#define METATILE_ENTRY_BYTES 5
#define CHR_TILE_BYTES 16
#define OVERLAY_ENTRY_BYTES 6
#define ENTRANCE_ENTRY_BYTES 4
#define KIND_GATE 1
#define KIND_LOCATION 2
#define KIND_EXIT 3
#define KIND_ROCK 4
#define KIND_ENTRY 5 /* v5 (S9): an entry gate: arg = gate id (0 = no entry at all), arg2 = the moves it stands on (bit d) */
#define ROOM_EXT_BYTES 6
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

static uint16_t rd16(uint16_t off) { return (uint16_t)D[off] | ((uint16_t)D[off + 1] << 8); }

/* header fields, read once at boot */
static uint16_t room_count, item_count, location_count, entrance_count, gate_count;
static uint16_t start_entrance, goal_item;
static uint16_t off_rooms, off_entrances, off_gates, off_bytecode;
/* the art (v2 header 0x20..0x31) */
static uint16_t off_palettes, off_metatiles, off_chr, chr_tiles, off_item_looks, off_loc_looks;
static uint8_t look_count, look_floor, look_wall, look_exit, look_entrance, look_player;
/* v3 (S7): the item actions */
static uint8_t action_names;     /* header 0x32: the world's distinct action ids; 0 = no item actions anywhere */
static uint16_t off_room_ext;    /* header 0x34 */
static uint8_t look_facing[4];   /* header 0x36: the player's look facing N E S W (0 = look_player) */
/* v4 (S8): blocks, sinks, buttons (header 0x3C, 0x3E) */
#define ROOM_BLOCKS_BYTES 6
#define BLOCK_ENTRY_BYTES 3
#define BUTTON_ENTRY_BYTES 4
#define BLOCK_WALK 1
#define BUTTON_LATCH 1
#define MAX_ROOM_BLOCKS 16
#define MAX_ROOM_BUTTONS 32
#define NO_CELL 0xFF
static uint16_t off_room_blocks, off_token_gates; /* 0 = no room has one */
static uint8_t token_count;
static uint8_t look_block_walk, look_block_struck, look_button_up, look_button_down;
static uint16_t r_off_blocks, r_off_buttons, r_off_sinks;
static uint8_t r_n_blocks, r_n_buttons;
/* the per-visit state lives in PRG-RAM (layout.json "state"): internal RAM is nearly full */
#define ST ((uint8_t *)STATE_ADDR)
#define ST_BLOCKS 0x00  /* 16: the cell of the room's block i, NO_CELL = sunk / none */
#define ST_LATCHED 0x10 /* 4: bit i = button i latched this visit */
#define ST_DIRTY 0x14   /* 32: the cells whose look changed and wait for a redraw (one a frame) */
static uint8_t dirty_n;      /* cells marked in ST_DIRTY */
static uint8_t push_hold;    /* 1 while a push's cells are being redrawn: a press is held (Q-S8-3) */
static uint8_t held_press, held_b;
static uint8_t btn_down[4];  /* bit i = button i drawn down */
/* v5 (S9): the shared level world (header 0x40). The room's world (ARRIVE): its member table (u16 region ids) and owner
 * map (u8 member index per cell, 0 = no news), 0 = the room shares no world. A crossing in flight: the region it goes
 * to and the exit the same step landed on (raised once the crossing is answered). */
static uint16_t off_shared;
static uint16_t r_off_members, r_off_owner;
static uint16_t pending_cross, exit_after_cross, exit_after_cross_entrance;
static uint16_t loc_after_cross; /* v5: the location a crossing step landed on, checked when the crossing is answered */
static void take_exit(uint16_t exit, uint16_t entrance);
static void check_loc(uint16_t loc);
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

static uint16_t room_entry(uint16_t room) { return off_rooms + (uint16_t)(room - 1) * ROOM_ENTRY_BYTES; }

static const int8_t DX[4] = {0, 1, 0, -1};
static const int8_t DY[4] = {-1, 0, 1, 0};

static uint8_t broken_bit(uint8_t i) { return (s_broken[i >> 3] >> (i & 7)) & 1; }

/* packedStepper.js rockBrokenAt: the cell carries a ROCK entry whose rock is broken (this visit). A cell bitset
 * (broken_cells), rebuilt in one overlay pass when a strike breaks something and cleared at ARRIVE: the door redraw
 * and the gate pass ask it for every gate, and an overlay walk per ask overran the frame (measured, S7). */
static uint8_t broken_cells[32];
static uint16_t rock_off[32]; /* the room's rock list entries (ARRIVE) */
#define CELL_BIT(set, c) (((set)[(c) >> 3] & BIT8[(c) & 7]) != 0)
/* A macro, guarded on the room having rocks: the door redraw asks it for every gate every frame, and as a call it cost
 * topdown AP_1's burst frame ~1,000 cycles in a room without rocks (measured, S7). */
#define rock_broken_at(ov, n, cell) (r_n_rocks != 0 && CELL_BIT(broken_cells, (cell)))
static void rebuild_broken_cells(uint16_t ov, uint8_t n) {
    for (uint8_t b = 0; b < 32; b++) broken_cells[b] = 0;
    for (uint8_t i = 0; i < n; i++) {
        const uint16_t o = ov + 1 + (uint16_t)i * OVERLAY_ENTRY_BYTES;
        if (D[o + 1] == KIND_ROCK && D[o + 2] < 32 && broken_bit(D[o + 2])) broken_cells[D[o] >> 3] |= (uint8_t)(1 << (D[o] & 7));
    }
}

/* ---- v4 (S8): blocks, sinks, buttons (packedStepper.js blockAt, effective, noteLatches, blockMayEnter) ---- */
static uint8_t block_at(uint8_t cell) {
    for (uint8_t i = 0; i < r_n_blocks; i++) if (ST[ST_BLOCKS + i] == cell) return i;
    return NO_CELL;
}
static uint8_t is_sink(uint8_t cell) { return r_off_sinks != 0 && CELL_BIT(D + r_off_sinks, cell); }
static uint8_t is_wall(uint16_t re, uint8_t cell) { return CELL_BIT(D + rd16(re + 4), cell); }
static uint16_t button_entry(uint8_t b) { return r_off_buttons + 1 + (uint16_t)b * BUTTON_ENTRY_BYTES; }
static void mark_dirty(uint8_t cell) {
    if (CELL_BIT(ST + ST_DIRTY, cell)) return;
    ST[ST_DIRTY + (cell >> 3)] |= BIT8[cell & 7];
    dirty_n += 1;
}
static uint8_t gates_dirty;
static uint8_t tokens_dirty; /* v4: a token changed: the token gates are evaluated again (eval_room_gates) */
static uint8_t r_width, r_player_cell; /* the room's width and the player's cell, set by after_step's caller paths */
/*
 * The maze's noteLatches, then the tokens, then the buttons whose look changed (a redraw). One pass: a button is
 * PRESSED when the player or a block is on its cell (packedStepper.js pressedNow); a latch pressed now latches; a button
 * is DOWN when pressed, or a latch latched this visit or whose event item is carried (packedStepper.js effective).
 * btn_down keeps what is drawn (cell_look reads it); a token is held while any of its buttons is down.
 */
static void after_step(void) {
    if (r_n_buttons == 0) return;
    r_player_cell = (uint8_t)(s_y * r_width + s_x);
    static uint8_t down[4];
    static uint8_t want[32];
    for (uint8_t i = 0; i < 4; i++) down[i] = 0;
    uint16_t e = r_off_buttons + 1;
    for (uint8_t b = 0; b < r_n_buttons; b++, e += BUTTON_ENTRY_BYTES) {
        const uint8_t cell = D[e], bit = BIT8[b & 7], byte = b >> 3;
        uint8_t pressed = cell == r_player_cell;
        for (uint8_t i = 0; !pressed && i < r_n_blocks; i++) if (ST[ST_BLOCKS + i] == cell) pressed = 1;
        if (pressed) {
            down[byte] |= bit;
            /* v5: a latch whose event item is carried is down already and never recorded (the maze's noteLatches) */
            if ((D[e + 2] & BUTTON_LATCH) && !(D[e + 3] != 0 && inv[D[e + 3]] != 0)) ST[ST_LATCHED + byte] |= bit;
        } else if ((D[e + 2] & BUTTON_LATCH) && ((ST[ST_LATCHED + byte] & bit) || (D[e + 3] != 0 && inv[D[e + 3]] != 0))) {
            down[byte] |= bit;
        }
    }
    if (token_count != 0) {
        for (uint8_t i = 0; i <= (token_count >> 3); i++) want[i] = 0;
        e = r_off_buttons + 1;
        for (uint8_t b = 0; b < r_n_buttons; b++, e += BUTTON_ENTRY_BYTES) {
            const uint8_t t = D[e + 1];
            if (t != 0 && (down[b >> 3] & BIT8[b & 7])) want[t >> 3] |= BIT8[t & 7];
        }
        for (uint16_t t = 1; t <= token_count; t++) {
            const uint8_t v = (want[t >> 3] & BIT8[(uint8_t)t & 7]) != 0;
            if (inv[item_count + t] != v) { inv[item_count + t] = v; tokens_dirty = 1; }
        }
    }
    e = r_off_buttons + 1;
    for (uint8_t b = 0; b < r_n_buttons; b++, e += BUTTON_ENTRY_BYTES) {
        const uint8_t byte = b >> 3, bit = BIT8[b & 7];
        if (((down[byte] ^ btn_down[byte]) & bit) == 0) continue;
        btn_down[byte] ^= bit;
        mark_dirty(D[e]);
    }
}
/* a room with tokens but no buttons holds none (arrive) */
static void clear_tokens(void) {
    for (uint16_t t = 1; t <= token_count; t++) if (inv[item_count + t]) { inv[item_count + t] = 0; gates_dirty = 1; }
}
/* any gate on the cell shut (not open, no broken rock opening it) */
static uint8_t cell_shut(uint16_t ov, uint8_t n, uint8_t cell);
/* may a block move onto (x, y): on the grid, floor or a sink, no block, not the player, no shut gate unless it sinks */
/* v5: an ENTRY entry on the cell names the move dir (open or not: a pushed block carries nothing) */
__attribute__((noinline)) static uint8_t entry_on(uint16_t ov, uint8_t n, uint8_t cell, uint8_t dir) {
    for (uint8_t i = 0; i < n; i++) {
        const uint16_t o = ov + 1 + (uint16_t)i * OVERLAY_ENTRY_BYTES;
        if (D[o] == cell && D[o + 1] == KIND_ENTRY && (D[o + 4] & BIT8[dir])) return 1;
    }
    return 0;
}
__attribute__((noinline)) static uint8_t block_may_enter(uint16_t re, uint16_t ov, uint8_t n, int16_t x, int16_t y, uint8_t dir) {
    const uint8_t width = D[re], height = D[re + 1];
    if (x < 0 || y < 0 || x >= width || y >= height) return 0;
    const uint8_t c = (uint8_t)(y * width + x);
    const uint8_t sink = is_sink(c);
    if (is_wall(re, c) && !sink) return 0;
    if (block_at(c) != NO_CELL) return 0;
    if (s_x == x && s_y == y) return 0;
    if (!sink && cell_shut(ov, n, c)) return 0;
    return !entry_on(ov, n, c, dir);
}
/* block i to cell c, or gone into a sink; both cells redrawn (a sink's own look does not change) */
static uint8_t pushed;
static void move_block(uint8_t i, uint8_t c) {
    mark_dirty(ST[ST_BLOCKS + i]);
    if (is_sink(c)) ST[ST_BLOCKS + i] = NO_CELL;
    else { ST[ST_BLOCKS + i] = c; mark_dirty(c); }
    pushed = 1;
}

/* the room's action k (k < r_n_actions) */
static uint16_t action_entry(uint8_t k) { return r_off_actions + (uint16_t)k * ACTION_ENTRY_BYTES; }
static uint8_t action_usable(uint8_t k) { return eval_bytecode(rd16(action_entry(k) + 1)); }

/* packedStepper.js usePacked: USE of the room's action k. Returns 1 accepted (s_broken updated), 0 refused. */
BANK1 static uint8_t use_packed(uint8_t k) {
    if (s_facing == NO_FACING || k >= r_n_actions) return 0;
    if (!action_usable(k)) return 0;
    const uint16_t re = room_entry(s_room);
    const uint8_t width = D[re], height = D[re + 1];
    const uint16_t ov = rd16(re + 6);
    const uint8_t n = D[ov];
    /* v4: the blocks this use pushes, asked of the state BEFORE the use (the rocks it breaks below open nothing for
     * them): the footprint cells farthest along the facing first, then y, then x (packedStepper.js strikePushes) */
    if (r_n_blocks != 0) {
        static uint8_t fc[16];
        static int8_t ff[16];
        uint8_t nc = 0;
        uint16_t q = rd16(action_entry(k) + 3);
        for (uint8_t f = 0; f < s_facing; f++) q += 1 + (uint16_t)D[q] * 2;
        const uint8_t mq = D[q];
        q += 1;
        for (uint8_t j = 0; j < mq && nc < 16; j++, q += 2) {
            const int8_t ox = (int8_t)D[q], oy = (int8_t)D[q + 1];
            const int16_t cx = (int16_t)s_x + ox, cy = (int16_t)s_y + oy;
            if (cx < 0 || cy < 0 || cx >= width || cy >= height) continue;
            const int8_t far = (int8_t)(ox * DX[s_facing] + oy * DY[s_facing]);
            const uint8_t c = (uint8_t)(cy * width + cx);
            uint8_t at = nc;
            /* cells are row-major, so (y, x) order is the cell order */
            while (at > 0 && !(ff[at - 1] > far || (ff[at - 1] == far && fc[at - 1] < c))) { fc[at] = fc[at - 1]; ff[at] = ff[at - 1]; at--; }
            fc[at] = c;
            ff[at] = far;
            nc += 1;
        }
        for (uint8_t j = 0; j < nc; j++) {
            const uint8_t i = block_at(fc[j]);
            if (i == NO_CELL || !((D[r_off_blocks + 1 + (uint16_t)i * BLOCK_ENTRY_BYTES + 2] >> k) & 1)) continue;
            const int16_t tx = (int16_t)(fc[j] % width) + DX[s_facing], ty = (int16_t)(fc[j] / width) + DY[s_facing];
            if (!block_may_enter(re, ov, n, tx, ty, s_facing)) continue;
            move_block(i, (uint8_t)(ty * width + tx));
        }
    }
    /* the footprint for this facing (N, E, S, W lists: u8 count, then s8 dx, s8 dy pairs) as a cell bitset */
    static uint8_t fp[32]; /* static: the soft stack between BSS and $0800 is small (measured ~90 bytes) */
    for (uint8_t b = 0; b < 32; b++) fp[b] = 0;
    uint16_t p = rd16(action_entry(k) + 3);
    for (uint8_t f = 0; f < s_facing; f++) p += 1 + (uint16_t)D[p] * 2;
    const uint8_t m = D[p];
    p += 1;
    for (uint8_t j = 0; j < m; j++, p += 2) {
        const int16_t cx = (int16_t)s_x + (int8_t)D[p];
        const int16_t cy = (int16_t)s_y + (int8_t)D[p + 1];
        if (cx < 0 || cy < 0 || cx >= width || cy >= height) continue;
        const uint8_t cell = (uint8_t)(cy * width + cx);
        fp[cell >> 3] |= (uint8_t)(1 << (cell & 7));
    }
    uint8_t broke = 0;
    /* one overlay pass: a ROCK entry under the footprint breaks its rock when the rock lets action k through */
    for (uint8_t i = 0; i < n; i++) {
        const uint16_t o = ov + 1 + (uint16_t)i * OVERLAY_ENTRY_BYTES;
        if (D[o + 1] != KIND_ROCK || !CELL_BIT(fp, D[o])) continue;
        const uint8_t r = D[o + 2];
        if (r >= r_n_rocks || broken_bit(r)) continue;
        /* the rock list entry: u8 at_cell, u8 through_mask, u8 n_stances, n_stances x (cell, facing, k) */
        if ((D[rock_off[r] + 1] >> k) & 1) { s_broken[r >> 3] |= (uint8_t)(1 << (r & 7)); broke = 1; }
    }
    /* a stance strike: this rock breaks when action k is used from this cell facing this way */
    const uint8_t here = (uint8_t)(s_y * width + s_x);
    for (uint8_t r = 0; r < r_n_rocks; r++) {
        if (broken_bit(r)) continue;
        const uint16_t q = rock_off[r];
        const uint8_t ns = D[q + 2];
        for (uint8_t j = 0; j < ns; j++) {
            const uint16_t st = q + 3 + (uint16_t)j * 3;
            if (D[st] == here && D[st + 1] == s_facing && D[st + 2] == k) { s_broken[r >> 3] |= (uint8_t)(1 << (r & 7)); broke = 1; break; }
        }
    }
    if (broke) rebuild_broken_cells(ov, n); /* redraw_gates sees the rock open (no gate rule re-evaluated) */
    return 1;
}

/* ---- packedStepper.js stepPacked, transcribed. Returns 1 accepted, 0 refused. ---- */
static uint8_t step_packed(uint8_t input) {
    last_loc = 0;
    last_loc_item = 0;
    last_exit = 0;
    last_exit_entrance = 0;
    if (input == IN_WAIT) {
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
    const uint16_t re = room_entry(s_room);
    const uint8_t width = D[re], height = D[re + 1];
    const int16_t nx = (int16_t)s_x + DX[input];
    const int16_t ny = (int16_t)s_y + DY[input];
    if (nx < 0 || ny < 0 || nx >= width || ny >= height) return 0;
    const uint8_t cell = (uint8_t)(ny * width + nx); /* width * height <= 256 (packWorld refuses more) */
    if ((D[rd16(re + 4) + (cell >> 3)] >> (cell & 7)) & 1) return 0;
    const uint16_t ov = rd16(re + 6);
    const uint8_t n = D[ov];
    uint16_t loc = 0, loc_item = 0, exit = 0, exit_entrance = 0;
    for (uint8_t i = 0; i < n; i++) {
        const uint16_t o = ov + 1 + (uint16_t)i * OVERLAY_ENTRY_BYTES;
        if (D[o] != cell) continue;
        const uint8_t kind = D[o + 1];
        if (kind == KIND_GATE) {
            if (!gate_open(rd16(o + 2)) && !rock_broken_at(ov, n, cell)) return 0;
        } else if (kind == KIND_LOCATION) {
            loc = rd16(o + 2);
            loc_item = rd16(o + 4);
        } else if (kind == KIND_EXIT) {
            exit = rd16(o + 2);
            exit_entrance = rd16(o + 4);
        } else if (kind == KIND_ENTRY) {
            /* v5: the maze's shutEntryAt (gate 0 = no entry that way) */
            if ((D[o + 4] & BIT8[input]) && (rd16(o + 2) == 0 || !gate_open(rd16(o + 2)))) return 0;
        }
    }
    /* v4: a block on the target is pushed on, or the move is refused */
    const uint8_t b = r_n_blocks ? block_at(cell) : NO_CELL;
    if (b != NO_CELL) {
        if (!(D[r_off_blocks + 1 + (uint16_t)b * BLOCK_ENTRY_BYTES + 1] & BLOCK_WALK)) return 0;
        const int16_t bx = nx + DX[input], by = ny + DY[input];
        if (bx < 0 || by < 0 || bx >= width || by >= height) return 0;
        const uint8_t beyond = (uint8_t)(by * width + bx);
        const uint8_t sink = is_sink(beyond);
        if (is_wall(re, beyond) && !sink) return 0;
        if (block_at(beyond) != NO_CELL) return 0;
        if (!sink && cell_shut(ov, n, beyond)) return 0;
        if (entry_on(ov, n, beyond, input)) return 0; /* v5: the maze's hasEntryGate */
        move_block(b, beyond);
    }
    s_x = (uint8_t)nx;
    s_y = (uint8_t)ny;
    s_turn += 1;
    if (s_facing != NO_FACING) s_facing = input;
    last_loc = loc;
    last_loc_item = loc_item;
    last_exit = exit;
    last_exit_entrance = exit_entrance;
    return 1;
}

static uint8_t cell_shut(uint16_t ov, uint8_t n, uint8_t cell) {
    for (uint8_t i = 0; i < n; i++) {
        const uint16_t o = ov + 1 + (uint16_t)i * OVERLAY_ENTRY_BYTES;
        if (D[o] != cell || D[o + 1] != KIND_GATE) continue;
        if (!gate_open(rd16(o + 2)) && !rock_broken_at(ov, n, cell)) return 1;
    }
    return 0;
}

/* v5: the arriving room's shared world, if any; nothing crossing (fixed PRG: bank 1 is full) */
__attribute__((noinline)) static void arrive_world(void) {
    r_off_members = r_off_owner = 0;
    pending_cross = exit_after_cross = loc_after_cross = 0;
    if (off_shared != 0) {
        const uint8_t w = D[off_shared + s_room - 1];
        if (w != 0) {
            const uint16_t o = rd16(off_shared + room_count + 1 + (uint16_t)(w - 1) * 2);
            r_off_members = o + 1;
            r_off_owner = o + 1 + (uint16_t)D[o] * 2;
        }
    }
}

/* ---- packedStepper.js arrive, transcribed (turn is kept) ---- */
BANK1 static void arrive(uint16_t entrance_id) {
    const uint16_t e = off_entrances + (uint16_t)(entrance_id - 1) * ENTRANCE_ENTRY_BYTES;
    s_room = rd16(e);
    s_x = D[e + 2];
    s_y = D[e + 3];
    /* v3: a fresh visit: the room's start facing, nothing broken */
    for (uint8_t b = 0; b < 4; b++) s_broken[b] = 0;
    s_facing = NO_FACING;
    r_n_actions = 0;
    r_off_actions = 0;
    r_off_rocks = 0;
    r_n_rocks = 0;
    if (action_names != 0 && off_room_ext != 0) {
        const uint16_t x = off_room_ext + (uint16_t)(s_room - 1) * ROOM_EXT_BYTES;
        s_facing = D[x];
        r_n_actions = D[x + 1];
        r_off_actions = rd16(x + 2);
        r_off_rocks = rd16(x + 4);
        r_n_rocks = r_off_rocks ? D[r_off_rocks] : 0;
        if (r_n_rocks > 32) r_n_rocks = 32; /* packWorld refuses more (MAX_ROOM_ROCKS) */
        uint16_t q = r_off_rocks + 1;
        for (uint8_t r = 0; r < r_n_rocks; r++) { rock_off[r] = q; q += 3 + (uint16_t)D[q + 2] * 3; }
    }
    for (uint8_t b = 0; b < 32; b++) broken_cells[b] = 0;
    /* v4: the room's blocks where it lays them, nothing latched, nothing to redraw (draw_room draws it all) */
    r_off_blocks = r_off_buttons = r_off_sinks = 0;
    r_n_blocks = r_n_buttons = 0;
    if (off_room_blocks != 0) {
        const uint16_t x = off_room_blocks + (uint16_t)(s_room - 1) * ROOM_BLOCKS_BYTES;
        r_off_blocks = rd16(x);
        r_off_buttons = rd16(x + 2);
        r_off_sinks = rd16(x + 4);
        r_n_blocks = r_off_blocks ? D[r_off_blocks] : 0;
        r_n_buttons = r_off_buttons ? D[r_off_buttons] : 0;
        if (r_n_blocks > MAX_ROOM_BLOCKS) r_n_blocks = MAX_ROOM_BLOCKS;   /* packWorld refuses more */
        if (r_n_buttons > MAX_ROOM_BUTTONS) r_n_buttons = MAX_ROOM_BUTTONS;
    }
    for (uint8_t i = 0; i < MAX_ROOM_BLOCKS; i++) ST[ST_BLOCKS + i] = i < r_n_blocks ? D[r_off_blocks + 1 + (uint16_t)i * BLOCK_ENTRY_BYTES] : NO_CELL;
    for (uint8_t i = 0; i < 4; i++) { ST[ST_LATCHED + i] = 0; btn_down[i] = 0; }
    r_width = D[room_entry(s_room)];
    arrive_world();
    after_step(); /* a latch stood on at arrival latches at once; the tokens; btn_down (its dirty marks are dropped below) */
    if (token_count != 0 && r_n_buttons == 0) clear_tokens(); /* a room without buttons holds no token */
    for (uint8_t i = 0; i < 32; i++) ST[ST_DIRTY + i] = 0;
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

/* The current room's gates (S3d): room_gate_open[i] = gate_open of overlay entry i if it is a gate,
 * else 0, shared by the door redraw and the mirror. Re-evaluated only when an answer can have
 * changed: an item granted (gates_dirty), another room, another gate_mode, or (HOST_GATES) other
 * gate bits in the mailbox. Evaluating every gate every frame, twice, overran the frame in
 * procgen_topdown/AP_1's 11-location room and a one-frame press was missed (measured, S3d). */
#define room_gate_open (ST + 0x140) /* 0.8.0: in PRG-RAM (layout.json "state") */
static uint8_t room_gates_n; /* gate entries on the current room's overlay */
static uint16_t gates_room;
static uint8_t gates_mode;
static uint8_t gates_host[32]; /* the HOST_GATES bits the answers were computed from */
/* v5 (S9, measured): a Seedling room carries one gate on many cells (L57: 95 gate entries, 4 gates), and a grant
 * evaluated the rule once per ENTRY: 1 to 3 frames over in L3/L15/L44/L57/L58/L73/L98. Now a room's gate entries are
 * indexed once, when the room is new to the gates (gate_ent: the entry indexes; ent_g: each one's gate id - 1;
 * dist_g: the room's distinct gates), and a pass evaluates each distinct gate once (gate_val) and fills the entries
 * from it. gate_bits is the debug mirror's gate bits (the room's open gates by id), copied by mirror_update. All in
 * PRG-RAM (layout.json "state"). */
#define gate_seen (ST + 0x240)
#define gate_val (ST + 0x260)
#define gate_bits (ST + 0x280)
#define gate_ent (ST + 0x2A0)
#define ent_g (ST + 0x3A0)
#define dist_g (ST + 0x4A0)
static uint8_t room_dist_n;
static void index_room_gates(void) {
    const uint16_t ov = rd16(room_entry(s_room) + 6);
    const uint8_t n = D[ov];
    const uint8_t *e = &D[ov + 1];
    uint8_t ng = 0, nd = 0;
    for (uint8_t i = 0; i < 32; i++) gate_seen[i] = 0;
    for (uint8_t i = 0; i < n; i++, e += OVERLAY_ENTRY_BYTES) {
        room_gate_open[i] = 0;
        if (e[1] != KIND_GATE) continue;
        const uint16_t id = (uint16_t)e[2] | ((uint16_t)e[3] << 8);
        if (id < 1 || id > gate_count) continue;
        const uint8_t g = (uint8_t)(id - 1), b = g >> 3, m = BIT8[g & 7];
        gate_ent[ng] = i;
        ent_g[ng] = g;
        ng += 1;
        if (!(gate_seen[b] & m)) { gate_seen[b] |= m; dist_g[nd++] = g; }
    }
    room_dist_n = nd;
    room_gates_n = ng;
}
/* the entries' answers from gate_val */
static void fill_room_gates(void) {
    for (uint8_t k = 0; k < room_gates_n; k++) {
        const uint8_t g = ent_g[k];
        room_gate_open[gate_ent[k]] = (gate_val[g >> 3] & BIT8[g & 7]) != 0;
    }
}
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
        if (any) fill_room_gates();
        return;
    }
    if (gates_room != s_room || room_gates_n == 0) index_room_gates(); /* the overlay is the room's: indexed once */
    gates_dirty = 0;
    tokens_dirty = 0;
    gates_room = s_room;
    gates_mode = gate_mode;
    for (uint8_t i = 0; i < 32; i++) { gate_val[i] = 0; gate_bits[i] = 0; }
    for (uint8_t d = 0; d < room_dist_n; d++) {
        const uint8_t g = dist_g[d], b = g >> 3, m = BIT8[g & 7];
        if (gate_open((uint16_t)g + 1)) { gate_val[b] |= m; gate_bits[b] |= m; }
    }
    fill_room_gates();
}

/* ---- the debug mirror: a seqlock, written at the end of every frame ---- */
static void mirror_update(void) {
    DBG[DBG_SEQ] = DBG[DBG_SEQ] + 1; /* odd: writing */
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
    /* inv[] above item_count + token_count is never set (grant refuses item ids above item_count) and the mirror
     * was zeroed at boot, so only 0..item_count + token_count is copied (the whole 256 every frame cost the frame, S3d) */
    for (uint16_t i = 0; i <= item_count + token_count; i++) DBG[DBG_INVENTORY + i] = inv[i]; /* v4: the tokens too */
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
    for (uint8_t i = 0; i < MAX_ROOM_BLOCKS; i++) DBG[DBG_BLOCKS + i] = ST[ST_BLOCKS + i];
    for (uint8_t i = 0; i < 4; i++) DBG[DBG_LATCHED + i] = ST[ST_LATCHED + i];
    DBG[DBG_PUSH_HOLD] = push_hold;
    dbg_put16(DBG_PENDING_CROSS, pending_cross);
    DBG[DBG_HELD_PRESS] = held_press;
    DBG[DBG_SEQ] = DBG[DBG_SEQ] + 1; /* even: stable */
}

/* ---- display: the data's looks (chr.js). A cell is one 16x16 metatile; the room's top-left
 * cell sits at tile (ROOM_OX, ROOM_OY), so every cell is exactly one attribute quadrant. ---- */
#define ROOM_OX 2
#define ROOM_OY 2
/* S7: a 14-tall room (rows 2..29) is scrolled up 8 px so it shows at screen rows 1..28, inside the TV crop; the cells
 * stay on even tile rows (one attribute quadrant each). Its sprites move up 8 px with it. Every other room: 0. */
#define TALL_ROOM_HEIGHT 14
static uint8_t room_scroll_y;
#define TILE_BLANK 0 /* chr.js: tile 0 is always blank (colour 0 = the backdrop) */
static const uint8_t PAL_BOOT[16] = {0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F};
static const uint8_t PAL_ERR[16] = {0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06};

static uint16_t metatile(uint8_t look) { return off_metatiles + (uint16_t)(look - 1) * METATILE_ENTRY_BYTES; }

/* The look a cell shows, in the maze painter's order (mazeRoomRender drawWorld): a wall; else a
 * CLOSED gate with a look (a door is painted over an exit); else an exit; else the room's entrance
 * cell (its border is not drawn on an exit); else floor. A plain logic gate has look 0 and shows
 * what is under it. An OPEN gate (gate_open, as the step and the debug mirror answer it) shows what
 * is under it too (S3d): mazeRoomRender paints a cleared library door as a faint dashed outline over
 * the floor/exit and a cleared concept gate dimmed; neither has a look of its own in the data, so
 * the NES reduces both to the cell beneath. Locations are sprites (draw_sprites). */
static uint8_t cell_look(uint16_t re, uint16_t ov, uint8_t n, uint8_t cell) {
    if ((D[rd16(re + 4) + (cell >> 3)] >> (cell & 7)) & 1) return look_wall;
    /* v4: a block, then a button, over whatever the cell is (the maze draws its live markers last) */
    if (r_n_blocks != 0) {
        const uint8_t b = block_at(cell);
        if (b != NO_CELL) return (D[r_off_blocks + 1 + (uint16_t)b * BLOCK_ENTRY_BYTES + 1] & BLOCK_WALK) ? look_block_walk : look_block_struck;
    }
    for (uint8_t b = 0; b < r_n_buttons; b++) {
        if (D[button_entry(b)] == cell) return (btn_down[b >> 3] & BIT8[b & 7]) ? look_button_down : look_button_up;
    }
    uint8_t exit = 0;
    for (uint8_t i = 0; i < n; i++) {
        const uint16_t o = ov + 1 + (uint16_t)i * OVERLAY_ENTRY_BYTES;
        if (D[o] != cell) continue;
        if (D[o + 1] == KIND_GATE && D[o + 4] != 0 && !gate_open(rd16(o + 2)) && !rock_broken_at(ov, n, cell)) return D[o + 4];
        if (D[o + 1] == KIND_EXIT) exit = 1;
    }
    if (exit) return look_exit;
    const uint8_t width = D[re];
    if (cell == (uint8_t)(D[re + 3] * width + D[re + 2])) return look_entrance;
    return look_floor;
}

static uint8_t prev_pad; /* the pad at the last poll: an input is a new press (an edge) */
static uint8_t attr_buf[64];
static uint8_t row_looks[16];

/* The door redraw (S3d). gate_drawn[i] = whether overlay entry i (a gate with a look) of the room on
 * screen was drawn open. Each frame redraw_gates() compares it with gate_open and queues the changed
 * cells into vram_upd, which neslib's NMI writes in the next vblank (set_vram_update: rendering
 * stays on, no blank frame, no lost pad edge). VRAM_UPD_CELLS cells a frame at most (1 since 0.5.0); a cell
 * that does not fit stays different and is queued the next frame. */
#define VRAM_UPD_CELLS 1 /* 0.5.0 (S4b): one cell a frame; 4 a frame overran topdown AP_1's busiest room when a burst opened several gates */
#define VRAM_UPD_CELL_BYTES 13 /* 2 rows: MSB|HORZ, LSB, 2, t, t (5 each); the attribute byte: MSB, LSB, a (3) */
static uint8_t vram_upd[VRAM_UPD_CELLS * VRAM_UPD_CELL_BYTES + 1];
#define gate_drawn (ST + 0x40) /* 0.8.0: in PRG-RAM (layout.json "state") */

/* the attribute byte (index), the quadrant's bits (mask) and the sub-palette's bits there, of the 16x16 block
 * whose top-left tile is (tx, ty): tx and ty even, so the block is exactly one quadrant */
static void attr_of(uint8_t tx, uint8_t ty, uint8_t sub, uint8_t *index, uint8_t *mask, uint8_t *bits) {
    const uint8_t shift = (uint8_t)(((ty >> 1) & 1) * 4 + ((tx >> 1) & 1) * 2);
    *index = (uint8_t)((ty >> 2) * 8 + (tx >> 2));
    *mask = (uint8_t)(3 << shift);
    *bits = (uint8_t)((sub & 3) << shift);
}

BANK1 static void room_sprites_init(void);

BANK1 static void draw_room(void) {
    vram_upd[0] = NT_UPD_EOF; /* nothing queued for the room being left */
    ppu_off();
    pal_bg(D + off_palettes); /* the room's (the pause menu shows the sprite palettes as bg); written at the next vblank */
    menu_stale = 0;
    vram_adr(NAMETABLE_A);
    vram_fill(TILE_BLANK, 960);
    for (uint8_t i = 0; i < 64; i++) attr_buf[i] = 0;
    const uint16_t re = room_entry(s_room);
    const uint8_t width = D[re], height = D[re + 1];
    const uint16_t ov = rd16(re + 6);
    const uint8_t n = D[ov];
    room_scroll_y = height == TALL_ROOM_HEIGHT ? 8 : 0;
    scroll(0, room_scroll_y); /* neslib's NMI writes it after every vblank update */
    for (uint8_t cy = 0; cy < height && ROOM_OY + cy * 2 + 1 < 30; cy++) {
        uint8_t w = 0;
        for (uint8_t cx = 0; cx < width && ROOM_OX + cx * 2 + 1 < 32; cx++) {
            const uint8_t look = cell_look(re, ov, n, (uint8_t)(cy * width + cx));
            row_looks[cx] = look;
            w = cx + 1;
            uint8_t ai, am, ab;
            attr_of((uint8_t)(ROOM_OX + cx * 2), (uint8_t)(ROOM_OY + cy * 2), D[metatile(look) + 4], &ai, &am, &ab);
            attr_buf[ai] |= ab;
        }
        for (uint8_t half = 0; half < 2; half++) {
            vram_adr(NTADR_A(ROOM_OX, ROOM_OY + cy * 2 + half));
            for (uint8_t cx = 0; cx < w; cx++) {
                const uint16_t m = metatile(row_looks[cx]) + half * 2;
                vram_put(D[m]);
                vram_put(D[m + 1]);
            }
        }
    }
    vram_adr(NAMETABLE_A + 960);
    vram_write(attr_buf, 64);
    /* v5 (S9, measured): the room's gates are indexed and evaluated here, with the screen off, and drawn from that
     * answer; the main loop's pass then finds nothing new. Done in the first frame after (L57: 95 gate entries) it
     * took 1.5 frames. The answers are the same: a gate's answer is a function of the state, not of when it is asked;
     * the pass is a full one (as gate_open per cell was before). */
    gates_dirty = 1;
    eval_room_gates();
    for (uint8_t i = 0; i < n; i++) {
        const uint16_t o = ov + 1 + (uint16_t)i * OVERLAY_ENTRY_BYTES;
        gate_drawn[i] = (D[o + 1] == KIND_GATE && D[o + 4] != 0) ? (room_gate_open[i] || rock_broken_at(ov, n, D[o])) : 0;
    }
    room_sprites_init();
    for (uint8_t i = 0; i < 32; i++) ST[ST_DIRTY + i] = 0;
    dirty_n = 0;
    push_hold = 0;
    held_press = 0;
    ppu_on_all();
    /* ppu_off / ppu_on_all each wait for a frame, so the pad was not polled while the room
     * was drawn: read it now, or a release in those frames is missed and the next press of
     * the same button is no edge (found by the S3b vanilla walk: an exit taken inside
     * handle_input). A press made while the room is drawn is not an input. */
    prev_pad = pad_poll(0);
}

/* Queue one 16x16 block for the next vblank (neslib's update buffer): its 2 x 2 tiles at (tx, ty) and its attribute
 * quadrant. look 0 = blank (tile 0, sub-palette 0). VRAM_UPD_CELLS is 1: one block a frame, whoever asks. */
static void queue_cell(uint8_t tx, uint8_t ty, uint8_t look) {
    uint8_t k = 0, first = NT_UPD_EOF;
#define UPD(v) do { const uint8_t v_ = (uint8_t)(v); if (k == 0) first = v_; else vram_upd[k] = v_; k += 1; } while (0)
    const uint16_t m = look ? metatile(look) : 0;
    for (uint8_t half = 0; half < 2; half++) {
        const uint16_t a = NTADR_A(tx, ty + half);
        UPD((a >> 8) | NT_UPD_HORZ);
        UPD(a);
        UPD(2);
        UPD(look ? D[m + half * 2] : TILE_BLANK);
        UPD(look ? D[m + half * 2 + 1] : TILE_BLANK);
    }
    uint8_t ai, am, ab;
    attr_of(tx, ty, look ? D[m + 4] : 0, &ai, &am, &ab);
    attr_buf[ai] = (uint8_t)((attr_buf[ai] & (uint8_t)~am) | ab);
    const uint16_t aa = NAMETABLE_A + 960 + ai;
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

/* v4: queue the first cell whose block / button look changed (one a frame); 1 when one was queued. The last one
 * queued ends push_hold: its vblank write happens before the next frame's input (Q-S8-3). */
static uint8_t redraw_cells(void) {
    if (dirty_n == 0) { push_hold = 0; return 0; }
    const uint16_t re = room_entry(s_room);
    const uint8_t width = D[re];
    const uint16_t ov = rd16(re + 6);
    const uint8_t n = D[ov];
    for (uint8_t i = 0; i < 32; i++) {
        const uint8_t bits = ST[ST_DIRTY + i];
        if (bits == 0) continue;
        uint8_t k = 0;
        while (!((bits >> k) & 1)) k++;
        ST[ST_DIRTY + i] = (uint8_t)(bits & ~(1 << k));
        dirty_n -= 1;
        if (dirty_n == 0) push_hold = 0;
        const uint8_t cell = (uint8_t)(i * 8 + k);
        uint8_t cx = cell, cy = 0; /* cell / width and cell % width by subtraction (≤ 14 rows; no divide call) */
        while (cx >= width) { cx -= width; cy++; }
        queue_cell((uint8_t)(ROOM_OX + cx * 2), (uint8_t)(ROOM_OY + cy * 2), cell_look(re, ov, n, cell));
        return 1;
    }
    dirty_n = 0;
    push_hold = 0;
    return 0;
}

/* Queue the cell whose gate opened or closed since it was drawn (see gate_drawn), from this frame's
 * eval_room_gates: the first such cell (VRAM_UPD_CELLS = 1); the rest stay different and go the next frames. */
static void redraw_gates(void) {
    const uint16_t re = room_entry(s_room);
    const uint8_t width = D[re], height = D[re + 1];
    const uint16_t ov = rd16(re + 6);
    const uint8_t n = D[ov];
    for (uint8_t i = 0; i < n; i++) {
        const uint16_t o = ov + 1 + (uint16_t)i * OVERLAY_ENTRY_BYTES;
        if (D[o + 1] != KIND_GATE || D[o + 4] == 0) continue;
        const uint8_t open = room_gate_open[i] || rock_broken_at(ov, n, D[o]); /* O(1): broken_cells */
        if (open == gate_drawn[i]) continue;
        gate_drawn[i] = open;
        const uint8_t cell = D[o];
        const uint8_t cx = cell % width, cy = cell / width;
        if (cy >= height || ROOM_OY + cy * 2 + 1 >= 30 || ROOM_OX + cx * 2 + 1 >= 32) continue; /* as draw_room clips */
        queue_cell((uint8_t)(ROOM_OX + cx * 2), (uint8_t)(ROOM_OY + cy * 2), cell_look(re, ov, n, cell));
        return;
    }
}

/* One 16x16 look as four hardware sprites, TL TR BL BR. */
static void put_sprite_look(uint8_t px, uint8_t py, uint8_t look) {
    const uint16_t m = metatile(look);
    const uint8_t attr = D[m + 4] & 3;
    oam_spr(px, py, D[m], attr);
    oam_spr(px + 8, py, D[m + 1], attr);
    oam_spr(px, py + 8, D[m + 2], attr);
    oam_spr(px + 8, py + 8, D[m + 3], attr);
}

/* The room's location sprites, read from the overlay once per room (room_sprites_init, from
 * draw_room) rather than every frame (S3d: the per-frame overlay walk cost the frame, measured).
 * At most 15: chr.js refuses a room that needs more (checkSpriteBudget). */
#define ROOM_LOC_MAX 15
static uint8_t rl_n;
static uint16_t rl_loc[ROOM_LOC_MAX];
static uint8_t rl_x[ROOM_LOC_MAX], rl_y[ROOM_LOC_MAX], rl_look[ROOM_LOC_MAX];

BANK1 static void room_sprites_init(void) {
    rl_n = 0;
    const uint16_t re = room_entry(s_room);
    const uint8_t width = D[re];
    const uint16_t ov = rd16(re + 6);
    const uint8_t n = D[ov];
    for (uint8_t i = 0; i < n && rl_n < ROOM_LOC_MAX; i++) {
        const uint16_t o = ov + 1 + (uint16_t)i * OVERLAY_ENTRY_BYTES;
        if (D[o + 1] != KIND_LOCATION) continue;
        const uint16_t loc = rd16(o + 2);
        if (loc == 0 || loc > location_count) continue;
        const uint8_t look = D[off_loc_looks + loc - 1];
        if (look == 0) continue;
        const uint8_t cell = D[o];
        rl_loc[rl_n] = loc;
        rl_x[rl_n] = (uint8_t)((ROOM_OX + (cell % width) * 2) * 8);
        rl_y[rl_n] = (uint8_t)((ROOM_OY + (cell / width) * 2) * 8 - 1 - room_scroll_y);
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
BANK1 static void menu_wanted(void) {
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

BANK1 static void put_menu_look(uint8_t tx, uint8_t ty, uint8_t look) {
    const uint16_t m = metatile(look);
    for (uint8_t half = 0; half < 2; half++) {
        vram_adr(NTADR_A(tx, ty + half));
        vram_put(D[m + half * 2]);
        vram_put(D[m + half * 2 + 1]);
    }
    uint8_t ai, am, ab;
    attr_of(tx, ty, D[m + 4], &ai, &am, &ab);
    attr_buf[ai] |= ab;
}

BANK1 static void open_menu(void) {
    menu_open = 1;
    vram_upd[0] = NT_UPD_EOF; /* no door cell lands on the menu */
    ppu_off();
    scroll(0, 0); /* the menu is never scrolled; closing it (draw_room) sets the room's scroll again */
    vram_adr(NAMETABLE_A);
    vram_fill(TILE_BLANK, 960);
    for (uint8_t i = 0; i < 64; i++) attr_buf[i] = 0;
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
    pal_bg(D + off_palettes + 16);
    menu_dirty = 0;
    menu_stale = 1;
    ppu_on_all();
    prev_pad = pad_poll(0); /* as draw_room: the frames with rendering off polled nothing */
}

/* A kind held since the menu was drawn, or the selection moved: queue the first slot that differs, then the marker
 * (blank the old, draw the new), one cell a frame. */
BANK1 static void redraw_menu(void) {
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
BANK1 static void menu_input(void) {
    const uint8_t pad = pad_poll(0);
    const uint8_t pressed = pad & (uint8_t)~prev_pad;
    prev_pad = pad;
    if (pressed & PAD_START) {
        menu_open = 0;
        draw_room();
        return;
    }
    if (s_facing == NO_FACING) return;
    if (pressed & (PAD_SELECT | PAD_RIGHT | PAD_DOWN)) { select_step(1); menu_dirty = 1; }
    else if (pressed & (PAD_LEFT | PAD_UP)) { select_step(-1); menu_dirty = 1; }
}

/* The player first (lowest OAM index: drawn over everything), then each location of the room
 * whose check is not done (loc_checked | loc_known), as its look; nothing while the pause menu is up. chr.js refuses a
 * world whose room needs more than 8 sprites on a line or 64 in all. */
static void draw_sprites(void) {
    oam_clear();
    if (menu_open || menu_stale) return;
    if (rom_state != RS_PLAYING && rom_state != RS_EXIT_PENDING && !(rom_state == RS_VANILLA && s_room != 0)) return;
    uint8_t player = look_player;
    if (s_facing < 4 && look_facing[s_facing] != 0) player = look_facing[s_facing];
    put_sprite_look((uint8_t)((ROOM_OX + s_x * 2) * 8), (uint8_t)((ROOM_OY + s_y * 2) * 8 - 1 - room_scroll_y), player);
    for (uint8_t i = 0; i < rl_n; i++) {
        if (!loc_done(rl_loc[i])) put_sprite_look(rl_x[i], rl_y[i], rl_look[i]);
    }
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
        inv[item] += 1; gates_dirty = 1; menu_dirty = 1;
        if (r_n_buttons != 0 && s_room != 0) after_step(); /* v5: a latch's event item puts its button down (tokens, look) */
    }
    check_goal();
}

/* engineArrive: refuses an id outside 1..entrance_count (returns 0). */
BANK1 static uint8_t engine_arrive(uint16_t entrance_id) {
    if (entrance_id < 1 || entrance_id > entrance_count) return 0;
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
                held_press = 0;
                set_state(RS_PARKED);
                ppu_off();
                done = 1;
            }
        } else if (cmd == CMD_STAY) {
            /* STAY: the exit is refused; back on the cell the step left. The step stays counted. */
            if (st == RS_EXIT_PENDING) {
                s_x = s_from_x;
                s_y = s_from_y;
                after_step(); /* v4: the stance changed (the tokens; a latch here was latched when it was stood on) */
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

/* 6.4: the bit, then loc_seq; a location loc_checked or loc_known already has is done (VANILLA grants its item) */
static void check_loc(uint16_t loc) {
    if (loc == 0) return;
    const uint16_t i = loc - 1;
    const uint16_t b = i >> 3;
    const uint8_t m = (uint8_t)(1 << (i & 7));
    if (((MB[mb_off_loc_checked + b] | MB[mb_off_loc_known + b]) & m) == 0) {
        MB[mb_off_loc_checked + b] |= m;
        loc_seq += 1;
        MB[MB_LOC_SEQ] = loc_seq;
        n_loc_new += 1;
        if (vanilla && last_loc_item != 0) {
            grant(last_loc_item);
            n_vanilla_grants += 1;
        }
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
    if (push_hold) {
        if (edge) { held_press |= edge; held_b = (uint8_t)(pad & PAD_B); }
        return;
    }
    uint8_t pressed = edge, bdown = (uint8_t)(pad & PAD_B);
    if (held_press) { pressed = (uint8_t)(held_press | edge); bdown = held_b; held_press = 0; }
    if (pressed & PAD_START) { open_menu(); return; } /* the pause menu (S6): no step this frame */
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
    const uint8_t fx = s_x, fy = s_y;
    pushed = 0;
    if (!step_packed(in)) {
        last_refused = 1; /* spec 10: a refused move is not a step */
        n_refusals += 1;
        /* the maze's facingAfterBump: a refused move still turns a player who has a facing */
        if (in <= IN_W && s_facing != NO_FACING) { s_facing = in; MB[MB_FACING] = s_facing; }
        return;
    }
    last_refused = 0;
    s_from_x = fx;
    s_from_y = fy;
    after_step(); /* v4: latches, tokens, button looks */
    if (pushed) push_hold = 1;
    mb_put32(MB_STEP, s_turn);
    mb_put_place();
    /* v5: a step onto a cell another member of the room's shared world owns is a CROSSING (packedStepper.js crossAt).
     * A host answers it first, as the maze panel asks its loop gate before the step: the location the step landed on
     * is checked on ARRIVE(0), never on STAY (Q1 (a): a refusal leaves the panel's end state) */
    if (r_off_owner != 0 && in <= IN_W) {
        const uint8_t m = D[r_off_owner + (uint8_t)(s_y * r_width + s_x)];
        if (m != 0) {
            const uint16_t to = rd16(r_off_members + (uint16_t)(m - 1) * 2);
            if (to != s_room) {
                if (vanilla) {
                    s_room = to; /* no host: the ROM crosses itself */
                    gates_room = to; /* one world: the gate answers stand */
                    mb_put_place();
                } else {
                    raise_event(EV_CROSS_TAKEN, to);
                    pending_cross = to;
                    exit_after_cross = last_exit;
                    exit_after_cross_entrance = last_exit_entrance;
                    loc_after_cross = last_loc;
                    return;
                }
            }
        }
    }
    check_loc(last_loc);
    if (last_exit != 0) take_exit(last_exit, last_exit_entrance);
}

/* ---- boot (spec 6.1 step 1) ---- */
BANK1 static uint8_t data_ok(void) {
    if (D[0] != 'A' || D[1] != 'P' || D[2] != 'M' || D[3] != 'Z') { fail(ERR_NO_DATA); return 0; }
    if (D[4] != ENGINE_DATA_FORMAT_VERSION) { fail(ERR_BAD_FORMAT_VERSION); return 0; }
    room_count = rd16(0x06);
    item_count = rd16(0x08);
    location_count = rd16(0x0A);
    entrance_count = rd16(0x0E);
    gate_count = rd16(0x10);
    start_entrance = rd16(0x12);
    goal_item = rd16(0x14);
    off_rooms = rd16(0x16);
    off_entrances = rd16(0x1A);
    off_gates = rd16(0x1C);
    off_bytecode = rd16(0x1E);
    off_palettes = rd16(0x20);
    off_metatiles = rd16(0x22);
    off_chr = rd16(0x24);
    chr_tiles = rd16(0x26);
    off_item_looks = rd16(0x28);
    off_loc_looks = rd16(0x2A);
    look_count = D[0x2C];
    look_floor = D[0x2D];
    look_wall = D[0x2E];
    look_exit = D[0x2F];
    look_entrance = D[0x30];
    look_player = D[0x31];
    action_names = D[0x32];
    off_room_ext = rd16(0x34);
    for (uint8_t f = 0; f < 4; f++) look_facing[f] = D[0x36 + f];
    off_action_menu = rd16(0x3A);
    {
        const uint16_t bl = rd16(0x3C);
        token_count = D[0x3E];
        off_shared = rd16(0x40); /* v5 (S9): 0 = no shared world */
        if (bl != 0) {
            look_block_walk = D[bl];
            look_block_struck = D[bl + 1];
            look_button_up = D[bl + 2];
            look_button_down = D[bl + 3];
            off_room_blocks = bl + 4;
            off_token_gates = off_room_blocks + room_count * ROOM_BLOCKS_BYTES;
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
    *(volatile uint8_t *)0x8000 = 6;
    *(volatile uint8_t *)0x8001 = DATA_SLOT_BANK;
    *(volatile uint8_t *)0x8000 = 7;
    *(volatile uint8_t *)0x8001 = 1;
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
    vram_adr(NAMETABLE_C); /* the rows a 14-tall room's 8 px scroll brings in at the bottom (S7): blank */
    vram_fill(TILE_BLANK, 1024);

    gates_dirty = 1;
    rom_state = RS_BOOTING;
    if (!data_ok()) {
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
    pal_bg(D + off_palettes);
    pal_spr(D + off_palettes + 16);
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
        handle_command();
        if (rom_state == RS_PLAYING) apply_ring();
        const uint8_t in_room = rom_state == RS_PLAYING || (rom_state == RS_VANILLA && s_room != 0);
        /* the menu was closed by a command that drew no room (an ARRIVE refused): draw it */
        if (menu_stale && !menu_open && in_room) draw_room();
        if (in_room) { if (menu_open) menu_input(); else handle_input(); }
        else if (rom_state == RS_EXIT_PENDING && pending_cross != 0) {
            /* v5 (⚖ the maintainer 2026-12-14 2400afbb, "Hold it too"): a press during a crossing's round trip is held
             * (with B as it was) and applied once, on the first frame the crossing is answered */
            const uint8_t pad = pad_poll(0), edge = pad & (uint8_t)~prev_pad;
            prev_pad = pad;
            if (edge) { held_press |= edge; held_b = (uint8_t)(pad & PAD_B); }
        }
        else prev_pad = pad_poll(0); /* frozen: a press held through EXIT_PENDING is not replayed */
        eval_room_gates(); /* the state after this frame's commands, ring and input */
        if (menu_open) redraw_menu();
        else if (!menu_stale && (in_room || rom_state == RS_EXIT_PENDING)) { if (!redraw_cells()) redraw_gates(); }
        draw_sprites();
        mirror_update();
    }
}
