/*
 * ap-nes-maze-engine v0.2 (S3b): a generic, data-driven NES maze player.
 *
 * The executable spec is Archipelago-CC's frontend/modules/nesRom/packedStepper.js
 * (stepPacked, gateOpen, arrive, and since S3b the engine loop: createEngine,
 * engineInput, engineCommand, engineApplyItem) and ruleBytecode.js (evalBytecode).
 * The functions below are TRANSCRIBED from them; every place the C has to differ is
 * marked "DIFFERS:" and listed in the as-builts (S2, S3b).
 *
 * The world data is APMZ v1 (packWorld.js) in the data slot (PRG bank 0, $8000).
 * The mailbox protocol is spec v1.0: section 6.1 (boot, restore window), 6.2 (exits:
 * EXIT_TAKEN, EXIT_PENDING, ARRIVE / PARK / STAY), 6.3 (the item ring), 6.4 (location
 * checks), 8 (the vanilla fallback) and 4's goal flag. Every address comes from
 * layout.json via build/layout.h.
 *
 * STUBBED in v0.2 (layout.json "features_stubbed"): facing (always 0), persist (no
 * persist bits in v1 data), the HUD and art (one flat placeholder tile per cell kind).
 */
#include <stdint.h>
#include <neslib.h>
#include "layout.h"

/* ---- the APMZ v1 data (dataFormat.js / packWorld.js) ---- */
extern const uint8_t data_slot[]; /* linker symbol at DATA_SLOT_ADDR (layout.ld) */
#define D data_slot

#define APMZ_HEADER_BYTES 32
#define ROOM_ENTRY_BYTES 8
#define OVERLAY_ENTRY_BYTES 6
#define ENTRANCE_ENTRY_BYTES 4
#define KIND_GATE 1
#define KIND_LOCATION 2
#define KIND_EXIT 3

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

static uint16_t rd16(uint16_t off) { return (uint16_t)D[off] | ((uint16_t)D[off + 1] << 8); }

/* header fields, read once at boot */
static uint16_t room_count, item_count, location_count, entrance_count, gate_count;
static uint16_t start_entrance, goal_item;
static uint16_t off_rooms, off_entrances, off_gates, off_bytecode;
/* spec 5, apHeader.js mailboxLayout: fixed 64, ring, loc_checked, loc_known, persist (0 in v1 data), gates */
static uint16_t mb_off_ring, mb_off_loc_checked, mb_off_loc_known, mb_off_gates;

/* engine state: packedStepper's createEngine record (room, x, y, turn, fromX/Y, counts, ...) */
static uint16_t s_room;
static uint8_t s_x, s_y;
static uint8_t s_from_x, s_from_y;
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
             * DIFFERS: the C array has 256 slots and item ids above item_count read 0. */
            const uint8_t have = (item != 0 && item <= item_count) ? inv[item] : 0;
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
static uint8_t gate_open(uint16_t gate_id) {
    /* DIFFERS: JS indexes gateOffset[] / gateBits[] with any id; the C answers an id
     * outside 1..gate_count closed. packWorld never writes one. */
    if (gate_id == 0 || gate_id > gate_count) return 0;
    if (gate_mode == GATE_MODE_HOST_GATES) {
        const uint16_t i = gate_id - 1;
        return (MB[mb_off_gates + (i >> 3)] >> (i & 7)) & 1;
    }
    return eval_bytecode(off_bytecode + rd16(off_gates + (uint16_t)(gate_id - 1) * 2));
}

static uint16_t room_entry(uint16_t room) { return off_rooms + (uint16_t)(room - 1) * ROOM_ENTRY_BYTES; }

static const int8_t DX[4] = {0, 1, 0, -1};
static const int8_t DY[4] = {-1, 0, 1, 0};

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
            if (!gate_open(rd16(o + 2))) return 0;
        } else if (kind == KIND_LOCATION) {
            loc = rd16(o + 2);
            loc_item = rd16(o + 4);
        } else if (kind == KIND_EXIT) {
            exit = rd16(o + 2);
            exit_entrance = rd16(o + 4);
        }
    }
    s_x = (uint8_t)nx;
    s_y = (uint8_t)ny;
    s_turn += 1;
    last_loc = loc;
    last_loc_item = loc_item;
    last_exit = exit;
    last_exit_entrance = exit_entrance;
    return 1;
}

/* ---- packedStepper.js arrive, transcribed (turn is kept) ---- */
static void arrive(uint16_t entrance_id) {
    const uint16_t e = off_entrances + (uint16_t)(entrance_id - 1) * ENTRANCE_ENTRY_BYTES;
    s_room = rd16(e);
    s_x = D[e + 2];
    s_y = D[e + 3];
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
}

static void set_state(uint8_t st) {
    rom_state = st;
    MB[MB_ROM_STATE] = st;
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
    for (uint8_t i = 0; i < DBG_GATE_BITS_SIZE; i++) DBG[DBG_GATE_BITS + i] = 0;
    uint8_t room_gates = 0;
    if (s_room != 0 && !engine_error) {
        const uint16_t ov = rd16(room_entry(s_room) + 6);
        const uint8_t n = D[ov];
        for (uint8_t i = 0; i < n; i++) {
            const uint16_t o = ov + 1 + (uint16_t)i * OVERLAY_ENTRY_BYTES;
            if (D[o + 1] != KIND_GATE) continue;
            const uint16_t id = rd16(o + 2);
            room_gates += 1;
            if (id >= 1 && id <= gate_count && gate_open(id)) {
                const uint16_t b = id - 1;
                DBG[DBG_GATE_BITS + (b >> 3)] |= (uint8_t)(1 << (b & 7));
            }
        }
    }
    DBG[DBG_ROOM_GATE_N] = room_gates;
    for (uint16_t i = 0; i < 256; i++) DBG[DBG_INVENTORY + i] = inv[i];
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
    DBG[DBG_SEQ] = DBG[DBG_SEQ] + 1; /* even: stable */
}

/* ---- display: one flat tile per cell kind (placeholder, no art decisions) ---- */
#define TILE_FLOOR 0
#define TILE_WALL 1
#define TILE_GATE 2
#define ROOM_OX 2
#define ROOM_OY 2
static const uint8_t PAL_BG[16] = {0x0F, 0x00, 0x16, 0x30, 0x0F, 0x00, 0x16, 0x30, 0x0F, 0x00, 0x16, 0x30, 0x0F, 0x00, 0x16, 0x30};
static const uint8_t PAL_SPR[16] = {0x0F, 0x2A, 0x2A, 0x2A, 0x0F, 0x2A, 0x2A, 0x2A, 0x0F, 0x2A, 0x2A, 0x2A, 0x0F, 0x2A, 0x2A, 0x2A};
static const uint8_t PAL_ERR[16] = {0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06};

static uint8_t cell_tile(uint16_t re, uint16_t ov, uint8_t n, uint8_t cell) {
    if ((D[rd16(re + 4) + (cell >> 3)] >> (cell & 7)) & 1) return TILE_WALL;
    for (uint8_t i = 0; i < n; i++) {
        const uint16_t o = ov + 1 + (uint16_t)i * OVERLAY_ENTRY_BYTES;
        if (D[o] == cell && D[o + 1] == KIND_GATE) return TILE_GATE;
    }
    return TILE_FLOOR;
}

static uint8_t prev_pad; /* the pad at the last poll: an input is a new press (an edge) */

static void draw_room(void) {
    ppu_off();
    vram_adr(NAMETABLE_A);
    vram_fill(TILE_FLOOR, 1024);
    const uint16_t re = room_entry(s_room);
    const uint8_t width = D[re], height = D[re + 1];
    const uint16_t ov = rd16(re + 6);
    const uint8_t n = D[ov];
    for (uint8_t ty = 0; ty < (uint8_t)(height * 2) && ty + ROOM_OY < 30; ty++) {
        vram_adr(NTADR_A(ROOM_OX, ROOM_OY + ty));
        for (uint8_t tx = 0; tx < (uint8_t)(width * 2) && tx + ROOM_OX < 32; tx++) {
            vram_put(cell_tile(re, ov, n, (uint8_t)((ty >> 1) * width + (tx >> 1))));
        }
    }
    ppu_on_all();
    /* ppu_off / ppu_on_all each wait for a frame, so the pad was not polled while the room
     * was drawn: read it now, or a release in those frames is missed and the next press of
     * the same button is no edge (found by the S3b vanilla walk: an exit taken inside
     * handle_input). A press made while the room is drawn is not an input. */
    prev_pad = pad_poll(0);
}

static void draw_player(void) {
    oam_clear();
    if (rom_state != RS_PLAYING && rom_state != RS_EXIT_PENDING && !(rom_state == RS_VANILLA && s_room != 0)) return;
    const uint8_t px = (uint8_t)((ROOM_OX + s_x * 2) * 8);
    const uint8_t py = (uint8_t)((ROOM_OY + s_y * 2) * 8 - 1);
    oam_spr(px, py, TILE_WALL, 0);
    oam_spr(px + 8, py, TILE_WALL, 0);
    oam_spr(px, py + 8, TILE_WALL, 0);
    oam_spr(px + 8, py + 8, TILE_WALL, 0);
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
    if (item >= 1 && item <= item_count && inv[item] < COUNT_MAX) inv[item] += 1;
    check_goal();
}

/* engineArrive: refuses an id outside 1..entrance_count (returns 0). */
static uint8_t engine_arrive(uint16_t entrance_id) {
    if (entrance_id < 1 || entrance_id > entrance_count) return 0;
    arrive(entrance_id);
    pending_exit = 0;
    set_state(vanilla ? RS_VANILLA : RS_PLAYING);
    mb_put_place();
    draw_room();
    return 1;
}

/* spec 6.3: apply every slot the host has sent, at a safe point (between steps, PLAYING only).
 * engineApplyItem per slot. A ring id this ROM does not know (0, above item_count, the reserved
 * 0x8000+ shared ids) is processed and grants nothing. */
static void apply_ring(void) {
    const uint16_t sent = mb_get16(MB_ITEMS_SENT);
    while (items_processed != sent) {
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
        const uint8_t st = rom_state;
        if (cmd == CMD_ARRIVE) {
            /* ARRIVE in AWAIT_ARRIVAL, as the answer to an exit, as a host warp while PLAYING,
             * or to leave PARKED. */
            if (st == RS_AWAIT_ARRIVAL || st == RS_PLAYING || st == RS_EXIT_PENDING || st == RS_PARKED) {
                done = engine_arrive(arg);
            }
        } else if (cmd == CMD_PARK) {
            /* PARK while PLAYING, or as the answer to an exit (another ROM): blank and wait. */
            if (st == RS_PLAYING || st == RS_EXIT_PENDING) {
                pending_exit = 0;
                set_state(RS_PARKED);
                ppu_off();
                done = 1;
            }
        } else if (cmd == CMD_STAY) {
            /* STAY: the exit is refused; back on the cell the step left. The step stays counted. */
            if (st == RS_EXIT_PENDING) {
                s_x = s_from_x;
                s_y = s_from_y;
                pending_exit = 0;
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

/* engineInput: stepPacked, then 6.4 (loc_checked; VANILLA grants the vanilla item), then
 * 6.2 (host: EXIT_TAKEN + EXIT_PENDING; VANILLA: ARRIVE(vanilla_entrance)). */
static void handle_input(void) {
    const uint8_t pad = pad_poll(0);
    const uint8_t pressed = pad & (uint8_t)~prev_pad;
    prev_pad = pad;
    uint8_t in;
    if (pressed & PAD_UP) in = IN_N;
    else if (pressed & PAD_RIGHT) in = IN_E;
    else if (pressed & PAD_DOWN) in = IN_S;
    else if (pressed & PAD_LEFT) in = IN_W;
    else if (pressed & PAD_A) in = IN_WAIT;
    else return;
    /* spec 4: gate_mode is read at every step; spec 8: VANILLA is ROM_RULES */
    gate_mode = vanilla ? GATE_MODE_ROM_RULES : MB[MB_GATE_MODE];
    n_inputs += 1;
    last_input = in;
    const uint8_t fx = s_x, fy = s_y;
    if (!step_packed(in)) {
        last_refused = 1; /* spec 10: a refused move is not a step */
        n_refusals += 1;
        return;
    }
    last_refused = 0;
    s_from_x = fx;
    s_from_y = fy;
    mb_put32(MB_STEP, s_turn);
    mb_put_place();
    if (last_loc != 0) {
        /* 6.4: the bit, then loc_seq; a location loc_checked or loc_known already has is done */
        const uint16_t i = last_loc - 1;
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
    if (last_exit != 0) {
        if (vanilla) {
            if (last_exit_entrance != 0) engine_arrive(last_exit_entrance);
        } else {
            /* 6.2 step 2: the payload, then event_seq, then EXIT_PENDING (input frozen) */
            MB[MB_EVENT_TYPE] = EV_EXIT_TAKEN;
            mb_put16(MB_EVENT_ARG, last_exit);
            event_seq += 1;
            MB[MB_EVENT_SEQ] = event_seq;
            pending_exit = last_exit;
            set_state(RS_EXIT_PENDING);
        }
    }
}

/* ---- boot (spec 6.1 step 1) ---- */
static uint8_t data_ok(void) {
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
    if (room_count == 0) { fail(ERR_NO_DATA); return 0; }
    /* DIFFERS: ids are u16 in the data; v0.x holds counts in a 256-byte array and the
     * mirror's gate bits in 32 bytes, so it refuses worlds over 255 items / 256 gates. */
    if (item_count > 255) { fail(ERR_TOO_MANY_ITEMS); return 0; }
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
    pal_bg(PAL_BG);
    pal_spr(PAL_SPR);
    bank_bg(0);
    bank_spr(0);
    vram_adr(NAMETABLE_A);
    vram_fill(TILE_FLOOR, 1024);
    ppu_on_all();

    rom_state = RS_BOOTING;
    if (!data_ok()) {
        /* the error screen: a flat red backdrop; rom_state stays BOOTING */
        pal_bg(PAL_ERR);
        for (;;) { frame_tick(); mirror_update(); }
    }
    set_state(RS_BOOT_WAIT);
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
    mirror_update();

    for (;;) {
        frame_tick();
        handle_command();
        if (rom_state == RS_PLAYING) apply_ring();
        if (rom_state == RS_PLAYING || (rom_state == RS_VANILLA && s_room != 0)) handle_input();
        else prev_pad = pad_poll(0); /* frozen: a press held through EXIT_PENDING is not replayed */
        draw_player();
        mirror_update();
    }
}
