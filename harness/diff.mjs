#!/usr/bin/env node
/**
 * The differential: engine.nes (in jsnes) against Archipelago-CC's packedStepper.js
 * (the engine's executable spec), on the same packed bytes and the same inventory.
 *
 *   node harness/diff.mjs --oracle <dir> [--world procgen_maze/AP_1] [--moves 1000]
 *        [--seed 1] [--gate-mode rom|host|both] [--rom build/engine.nes]
 *        [--layout build/engine.layout.json] [--max-inventories N] [--json out.json]
 *        [--variant compound]
 *
 * <dir> holds Archipelago-CC's files at the commit pinned in oracle.pin
 * (scripts/fetch-oracle.sh). Exit 0 = every check passed, 1 = a divergence or a
 * failed pin, 2 = a usage or setup error.
 *
 * --variant compound: procgen_maze/AP_1 with its door_red rewritten, in memory, to a
 * rule-tree gate (clear_set_type 'rule') that uses every op the bytecode has:
 *   Or( And(Has(key_red, count 2), True_), And(Has(victory), False_), HasAll[victory, key_red] )
 * AP_1-3's real gates are single Has ops, so this is what exercises AND, OR, TRUE,
 * FALSE and a count above 1 in the ROM's interpreter. It is packed by the oracle's own
 * packWorld, like any world.
 *
 * Per inventory of the lattice (every count 0..max of every item a gate names, so the
 * all-zero inventory is always first), one fresh boot:
 *   1. boot: pin BOOTING -> BOOT_WAIT, then the spec 6.1 host side (loc_known,
 *      gate_mode, gates, items_sent = 0, host_ack LAST) and pin AWAIT_ARRIVAL, then
 *      ARRIVE(start_entrance) and pin PLAYING at arrive(start); then the inventory is
 *      sent through the item ring (spec 6.3; v0.2 replaced S2's harness-inventory block)
 *      and the ROM must apply every slot (items_processed = items_sent);
 *   2. N seeded random inputs (N/E/S/W/WAIT), one joypad press each; after every
 *      input the debug mirror must equal stepPacked: room, x, y, step, refusal,
 *      location, exit, exit entrance, gate_open bits of the room's gates, inventory,
 *      rom_state, gate_mode, no engine error; and the mailbox's step, region_id,
 *      player_x/y must agree; a location cell sets its loc_checked bit (spec 6.4). An
 *      accepted step onto an exit cell raises EXIT_TAKEN and EXIT_PENDING (spec 6.2);
 *      the host acks the event and answers ARRIVE(the exit's vanilla entrance), so the
 *      walk covers every room it can reach. The fuller S3b differential (sphere walks,
 *      random grants, PARK/STAY, vanilla) lives in Archipelago-CC (scripts/nesrom/).
 */
import fs from 'node:fs';
import path from 'node:path';
import { pathToFileURL } from 'node:url';
import { NES, Controller } from 'jsnes';

const argv = process.argv.slice(2);
const opt = (name, dflt) => {
    const i = argv.indexOf(`--${name}`);
    return i >= 0 ? argv[i + 1] : dflt;
};
const root = path.resolve(path.dirname(new URL(import.meta.url).pathname), '..');
const ORACLE = opt('oracle', process.env.ORACLE_DIR);
if (!ORACLE) { console.error('diff: --oracle <dir> (or ORACLE_DIR) is required'); process.exit(2); }
const WORLD = opt('world', 'procgen_maze/AP_1');
const MOVES = Number(opt('moves', '1000'));
const SEED = Number(opt('seed', '1'));
const GATE_MODES = { rom: [0], host: [1], both: [0, 1] }[opt('gate-mode', 'rom')];
const ROM_PATH = opt('rom', path.join(root, 'build/engine.nes'));
const LAYOUT_PATH = opt('layout', path.join(root, 'build/engine.layout.json'));
const MAX_INV = Number(opt('max-inventories', '0')) || Infinity;
const JSON_OUT = opt('json', null);
const VARIANT = opt('variant', null);
if (!GATE_MODES) { console.error('diff: --gate-mode rom|host|both'); process.exit(2); }

const mod = (rel) => import(pathToFileURL(path.join(ORACLE, 'frontend/modules/nesRom', rel)).href);
const { packWorld, unpackWorld } = await mod('packWorld.js');
const { stepPacked, gateOpen, arrive, IN_WAIT } = await mod('packedStepper.js');
const { buildHeader, scanHeader, mailboxLayout, headerCounts, CAP_ROM_RULES, CAP_HOST_GATES, CAP_VANILLA_FALLBACK, CAP_REALTIME, CAP_BATTERY_MAILBOX } = await mod('apHeader.js');
const { ruleItemCounts } = await mod('ruleBytecode.js');
const { KIND_GATE } = await mod('dataFormat.js');
// data format 2 (engine 0.3.0) carries the art: the world's art sources, read by the oracle's own loader
const { nesArtSourcesSync } = await import(pathToFileURL(path.join(ORACLE, 'scripts/nesrom/nesArt.mjs')).href);

const L = JSON.parse(fs.readFileSync(LAYOUT_PATH, 'utf8'));
const n = (v) => (typeof v === 'string' ? parseInt(v, 16) : v);
const MBF = Object.fromEntries(Object.entries(L.mailbox.fixed).map(([k, v]) => [k, n(v)]));
const DBF = Object.fromEntries(Object.entries(L.debug_mirror.fields).map(([k, v]) => [k, n(v)]));
const RS = L.rom_states;
const PRG_RAM = 0x6000;
const MB_BASE = PRG_RAM + n(L.mailbox.offset);
const DBG_BASE = PRG_RAM + n(L.debug_mirror.offset);
const BUTTON = { UP: Controller.BUTTON_UP, RIGHT: Controller.BUTTON_RIGHT, DOWN: Controller.BUTTON_DOWN, LEFT: Controller.BUTTON_LEFT, A: Controller.BUTTON_A };
const INPUT_NAMES = ['N', 'E', 'S', 'W', 'WAIT'];

// ---- 1. pack the world, write data + header into a copy of engine.nes ----
const rules = JSON.parse(fs.readFileSync(path.join(ORACLE, 'frontend/presets', WORLD, `${path.basename(WORLD)}_rules.json`), 'utf8'));
if (VARIANT === 'compound') {
    if (WORLD !== 'procgen_maze/AP_1') { console.error('diff: --variant compound is defined on procgen_maze/AP_1'); process.exit(2); }
    const has = (item, count) => ({ rule: 'Has', args: count ? { item_name: item, count } : { item_name: item } });
    rules.preset_sidecars['1'].region_1_0.playable_payload.obstacleLib = {
        door_red: {
            id: 'door_red', clear_set_type: 'rule',
            clear_rule: { rule: 'Or', children: [
                { rule: 'And', children: [has('key_red', 2), { rule: 'True_' }] },
                { rule: 'And', children: [has('victory'), { rule: 'False_' }] },
                { rule: 'HasAll', args: { items: ['victory', 'key_red'] } },
            ] },
        },
    };
} else if (VARIANT) { console.error(`diff: unknown --variant ${VARIANT}`); process.exit(2); }
const packed = packWorld(rules, { art: nesArtSourcesSync(rules) });
const t = unpackWorld(packed.bytes);
const slotMax = n(L.data_slot.max_size);
const report = { world: WORLD, variant: VARIANT, data_bytes: packed.bytes.length, data_slot_capacity: slotMax };
if (packed.bytes.length > slotMax) {
    console.error(`diff: ${WORLD} packs to ${packed.bytes.length} bytes; the data slot holds ${slotMax}`);
    process.exit(1);
}
const caps = (L.capabilities.ROM_RULES ? CAP_ROM_RULES : 0) | (L.capabilities.HOST_GATES ? CAP_HOST_GATES : 0)
    | (L.capabilities.VANILLA_FALLBACK ? CAP_VANILLA_FALLBACK : 0) | (L.capabilities.REALTIME ? CAP_REALTIME : 0)
    | (L.capabilities.BATTERY_MAILBOX ? CAP_BATTERY_MAILBOX : 0);
const layoutForHeader = { mailbox_space: L.mailbox.space, mailbox_offset: n(L.mailbox.offset), ring_slots: L.ring_slots, tick_hz: L.tick_hz, capabilities: caps };
const header = buildHeader(packed.manifest, layoutForHeader);
const mbl = mailboxLayout(headerCounts(packed.manifest), layoutForHeader);
if (mbl.total > n(L.mailbox.max_size)) { console.error(`diff: mailbox ${mbl.total} B over ${L.mailbox.max_size}`); process.exit(1); }

const engine = fs.readFileSync(ROM_PATH);
const rom = Uint8Array.from(engine);
rom.set(packed.bytes, L.image.data_slot_file_offset);
rom.set(header, L.image.header_slot_file_offset);
const prgBytes = L.board.prg_rom_kb * 1024;
const scan = scanHeader(rom.subarray(16, 16 + prgBytes)); // throws on 0 or >1 valid headers
let pinFail = [];
if (scan.offset !== n(L.header_slot.prg_offset)) pinFail.push(`header found at PRG 0x${scan.offset.toString(16)}, layout says ${L.header_slot.prg_offset}`);
report.header = { prg_offset: `0x${scan.offset.toString(16)}`, valid_headers: 1, rom_id: `0x${scan.header.rom_id.toString(16)}`, data_version: `0x${scan.header.data_version.toString(16)}`, mailbox_size: scan.header.mailbox_size, capabilities: scan.header.capabilities };
let engineScan;
try { scanHeader(Uint8Array.from(engine).subarray(16, 16 + prgBytes)); engineScan = 'FOUND (unexpected)'; } catch (e) { engineScan = `refused as expected: ${e.message}`; }
report.header.engine_image_scan = engineScan;
if (engineScan.startsWith('FOUND')) pinFail.push('engine.nes (empty slot) already holds a valid header');

// ---- the inventory lattice: every item a gate names, counts 0..max ----
const gateItems = new Map();
for (const g of packed.manifest.gates) ruleItemCounts(g.rule, 'diff', gateItems);
const latticeItems = [...gateItems.entries()].map(([name, max]) => ({ name, id: packed.ids.items.get(name), max }))
    .sort((a, b) => a.id - b.id);
const inventories = [];
(function walk(i, acc) {
    if (i === latticeItems.length) { inventories.push([...acc]); return; }
    for (let c = 0; c <= latticeItems[i].max; c++) { acc.push(c); walk(i + 1, acc); acc.pop(); }
})(0, []);
const countsOf = (inv) => {
    const counts = new Uint8Array(t.itemCount + 1);
    latticeItems.forEach((it, k) => { counts[it.id] = inv[k]; });
    return counts;
};

// ---- seeded PRNG (mulberry32) ----
function rng(seed) {
    let a = seed >>> 0;
    return () => {
        a = (a + 0x6D2B79F5) >>> 0;
        let x = a;
        x = Math.imul(x ^ (x >>> 15), x | 1);
        x ^= x + Math.imul(x ^ (x >>> 7), x | 61);
        return ((x ^ (x >>> 14)) >>> 0) / 4294967296;
    };
}

// ---- one boot + walk ----
function runOne(invIndex, inv, gateMode) {
    const counts = countsOf(inv);
    const gateBits = new Uint8Array(Math.max(1, (t.gateCount + 7) >> 3));
    for (let id = 1; id <= t.gateCount; id++) if (gateOpen(t, id, counts)) gateBits[(id - 1) >> 3] |= 1 << ((id - 1) & 7);

    const nes = new NES({ onFrame() {}, onAudioSample: null, emulateSound: false });
    nes.loadROM(rom);
    const mem = nes.cpu.mem;
    const mb = (o) => mem[MB_BASE + o];
    const mb16 = (o) => mb(o) | (mb(o + 1) << 8);
    const mb32 = (o) => (mb16(o) | (mb16(o + 2) << 16)) >>> 0;
    const setMb = (o, v) => { mem[MB_BASE + o] = v & 0xFF; };
    const dbg = (o) => mem[DBG_BASE + o];
    const dbg16 = (o) => dbg(o) | (dbg(o + 1) << 8);
    const dbg32 = (o) => (dbg16(o) | (dbg16(o + 2) << 16)) >>> 0;
    const divergences = [];
    const transitions = [];
    let lastState = -1;
    let frames = 0;
    const frame = () => {
        nes.frame();
        frames += 1;
        const s = mb(MBF.rom_state);
        if (s !== lastState) { transitions.push({ frame: frames, state: s, tick: mb32(MBF.tick) }); lastState = s; }
    };
    const until = (cond, max, what) => {
        for (let i = 0; i < max; i++) { if (cond()) return; frame(); }
        if (!cond()) throw new Error(`timed out after ${max} frames waiting for ${what} (rom_state ${mb(MBF.rom_state)}, error ${dbg(DBF.engine_error)})`);
    };
    const stableMirror = () => (dbg(DBF.seq) & 1) === 0;

    // spec 6.1: power-on -> BOOT_WAIT
    until(() => mb(MBF.rom_state) === RS.BOOT_WAIT, 30, 'BOOT_WAIT');
    const nonce = mb(MBF.boot_nonce);
    const magic = String.fromCharCode(mb(0), mb(1), mb(2), mb(3));
    const boot = { nonce, magic, layout: mb(MBF.mb_layout), host_ack_before: mb(MBF.host_ack) };
    if (magic !== 'APMB' || boot.layout !== 1 || nonce === 0) divergences.push({ at: 'boot', boot });
    // the host attaches, in the spec's order: loc_known, (persist: none), gate_mode (+ gates), items_sent, host_ack LAST
    for (let i = 0; i < mbl.sizes.loc_known; i++) setMb(mbl.offsets.loc_known + i, 0);
    setMb(MBF.gate_mode, gateMode);
    if (gateMode === 1) for (let i = 0; i < mbl.sizes.gates; i++) setMb(mbl.offsets.gates + i, gateBits[i]);
    setMb(MBF.items_sent, 0); setMb(MBF.items_sent + 1, 0);
    setMb(MBF.host_ack, nonce);
    until(() => mb(MBF.rom_state) === RS.AWAIT_ARRIVAL, 5, 'AWAIT_ARRIVAL');

    let cmdSeq = 0;
    let eventSeq = 0;
    const sendArrive = (entrance) => {
        setMb(MBF.cmd_arg, entrance & 0xFF); setMb(MBF.cmd_arg + 1, entrance >> 8);
        setMb(MBF.cmd, 1);
        cmdSeq = (cmdSeq + 1) & 0xFF;
        setMb(MBF.cmd_seq, cmdSeq);
        until(() => mb(MBF.cmd_ack) === cmdSeq && stableMirror(), 10, `cmd_ack ${cmdSeq}`);
        frame(); // one quiet frame: the mirror is rewritten at the end of every frame
    };

    let s = arrive(t, t.startEntrance, 0);
    sendArrive(t.startEntrance);
    const playing = mb(MBF.rom_state) === RS.PLAYING;
    if (!playing) divergences.push({ at: 'arrive(start)', rom_state: mb(MBF.rom_state) });
    // spec 6.3: the inventory through the ring, slot items_sent mod ring_slots, then items_sent
    let sent = 0;
    for (let id = 1; id <= t.itemCount; id++) {
        for (let c = 0; c < counts[id]; c++) {
            const at = mbl.offsets.ring + (sent % L.ring_slots) * 4;
            setMb(at, id & 0xFF); setMb(at + 1, id >> 8); setMb(at + 2, 0); setMb(at + 3, 0);
            sent += 1;
            setMb(MBF.items_sent, sent & 0xFF); setMb(MBF.items_sent + 1, sent >> 8);
            if (sent % L.ring_slots === 0) until(() => mb16(MBF.items_processed) === sent, L.ring_slots + 10, 'ring drained'); // 0.5.0: one slot a frame
        }
    }
    until(() => mb16(MBF.items_processed) === sent && stableMirror(), L.ring_slots + 10, `items_processed ${sent}`);
    frame();

    const expectGateBits = (room) => {
        const bits = new Uint8Array(n(L.debug_mirror.fields.gate_bits_size));
        const ov = t.rooms[room - 1].overlay;
        for (let i = 0; i < ov.n; i++) {
            if (ov.kind[i] !== KIND_GATE) continue;
            const id = ov.arg[i];
            if (gateOpen(t, id, counts, gateMode, gateBits)) bits[(id - 1) >> 3] |= 1 << ((id - 1) & 7);
        }
        return bits;
    };
    const locBit = (id) => (mb(mbl.offsets.loc_checked + ((id - 1) >> 3)) >> ((id - 1) & 7)) & 1;
    const compare = (k, label, expect) => {
        const got = {
            rom_state: dbg(DBF.rom_state), room: dbg16(DBF.room), x: dbg(DBF.x), y: dbg(DBF.y), step: dbg32(DBF.step),
            refused: dbg(DBF.last_refused), loc: dbg16(DBF.last_loc), exit: dbg16(DBF.last_exit), exitEntrance: dbg16(DBF.last_exit_entrance),
            gate_mode: dbg(DBF.gate_mode), engine_error: dbg(DBF.engine_error),
            mb_step: mb32(MBF.step), mb_region: mb16(MBF.region_id), mb_x: mb(MBF.player_x), mb_y: mb(MBF.player_y), mb_state: mb(MBF.rom_state),
        };
        const want = {
            rom_state: expect.state ?? RS.PLAYING, room: expect.room, x: expect.x, y: expect.y, step: expect.turn,
            refused: expect.refused, loc: expect.loc, exit: expect.exit, exitEntrance: expect.exitEntrance,
            gate_mode: gateMode, engine_error: 0,
            mb_step: expect.turn, mb_region: expect.room, mb_x: expect.x, mb_y: expect.y, mb_state: expect.state ?? RS.PLAYING,
        };
        if (expect.loc) { got.loc_checked = locBit(expect.loc); want.loc_checked = 1; }
        if (expect.state === RS.EXIT_PENDING) {
            got.event = [mb(MBF.event_type), mb16(MBF.event_arg), mb(MBF.event_seq)];
            want.event = [1, expect.exit, eventSeq];
            got.event = got.event.join(); want.event = want.event.join();
        }
        const bad = Object.keys(want).filter((f) => got[f] !== want[f]);
        const gb = expectGateBits(expect.room);
        for (let i = 0; i < gb.length; i++) if (dbg(DBF.gate_bits + i) !== gb[i]) { bad.push(`gate_bits[${i}]`); break; }
        for (let id = 1; id <= 255; id++) {
            const w = id <= t.itemCount ? counts[id] : 0;
            if (dbg(DBF.inventory + id) !== w) { bad.push(`inventory[${id}]`); break; }
        }
        if (bad.length) divergences.push({ k, label, fields: bad, got, want });
    };
    compare(0, 'arrive(start)', { ...s, refused: 0, loc: 0, exit: 0, exitEntrance: 0 });

    const r = rng((SEED * 0x9E3779B1 + invIndex * 7919 + gateMode * 104729) >>> 0);
    const gateCellOf = (st, input) => {
        if (input > 3) return 0;
        const room = t.rooms[st.room - 1];
        const nx = st.x + [0, 1, 0, -1][input], ny = st.y + [-1, 0, 1, 0][input];
        if (nx < 0 || ny < 0 || nx >= room.width || ny >= room.height) return 0;
        const c = ny * room.width + nx;
        if (room.walls[c]) return 0;
        for (let i = 0; i < room.overlay.n; i++) if (room.overlay.cell[i] === c && room.overlay.kind[i] === KIND_GATE) return 1;
        return 0;
    };
    const tally = { gate_passes: 0, gate_refusals: 0, moves: 0, accepted: 0, refused: 0, waits: 0, warps: 0, locations: 0, rooms: new Set([s.room]), frames: 0 };
    for (let k = 1; k <= MOVES; k++) {
        const input = Math.floor(r() * 5);
        const want = stepPacked(t, s, input, counts, gateMode, gateBits);
        if (gateCellOf(s, input)) { if (want === null) tally.gate_refusals += 1; else tally.gate_passes += 1; }
        const before = dbg16(DBF.inputs);
        const btn = BUTTON[L.inputs.buttons[INPUT_NAMES[input]]];
        nes.buttonDown(1, btn); frame();
        nes.buttonUp(1, btn); frame();
        until(() => dbg16(DBF.inputs) === ((before + 1) & 0xFFFF) && stableMirror(), 10, `input ${k}`);
        tally.moves += 1;
        if (input === IN_WAIT) tally.waits += 1;
        if (want === null) {
            tally.refused += 1;
            compare(k, `${INPUT_NAMES[input]} (refused)`, { ...s, refused: 1, loc: 0, exit: 0, exitEntrance: 0 });
            // a refused input reports no location and no exit (the C clears them before it refuses)
        } else {
            tally.accepted += 1;
            if (want.loc) tally.locations += 1;
            if (want.exit) eventSeq = (eventSeq + 1) & 0xFF;
            compare(k, INPUT_NAMES[input], { ...want, refused: 0, state: want.exit ? RS.EXIT_PENDING : RS.PLAYING });
            s = { room: want.room, x: want.x, y: want.y, turn: want.turn };
            if (want.exit && want.exitEntrance) {
                s = arrive(t, want.exitEntrance, s.turn);
                setMb(MBF.event_ack, mb(MBF.event_seq));
                sendArrive(want.exitEntrance);
                tally.warps += 1;
                tally.rooms.add(s.room);
                // last_loc / last_exit report the last STEP; ARRIVE is not a step, so they stay
                compare(k, `warp ARRIVE(${want.exitEntrance})`, { ...s, refused: 0, loc: want.loc, exit: want.exit, exitEntrance: want.exitEntrance });
            }
        }
        if (divergences.length >= 5) break;
    }
    tally.frames = frames;
    tally.rooms = tally.rooms.size;
    const stateNames = Object.fromEntries(Object.entries(RS).map(([k, v]) => [v, k]));
    return {
        inventory: Object.fromEntries(latticeItems.map((it, i) => [it.name, inv[i]])),
        gate_mode: gateMode === 1 ? 'HOST_GATES' : 'ROM_RULES',
        boot, transitions: transitions.map((x) => `${stateNames[x.state]}@frame${x.frame}/tick${x.tick}`),
        ...tally, divergences,
    };
}

const t0 = Date.now();
const runs = [];
let total = { runs: 0, moves: 0, accepted: 0, refused: 0, gate_passes: 0, gate_refusals: 0, warps: 0, divergences: 0 };
const invs = inventories.slice(0, MAX_INV);
for (const gm of GATE_MODES) {
    invs.forEach((inv, i) => {
        let res;
        try { res = runOne(i, inv, gm); } catch (e) { res = { inventory: inv, gate_mode: gm, error: e.message, divergences: [{ error: e.message }] }; }
        runs.push(res);
        total.runs += 1;
        total.moves += res.moves ?? 0; total.accepted += res.accepted ?? 0; total.refused += res.refused ?? 0; total.warps += res.warps ?? 0;
        total.gate_passes += res.gate_passes ?? 0; total.gate_refusals += res.gate_refusals ?? 0;
        total.divergences += res.divergences.length;
        const tag = res.divergences.length ? 'DIVERGED' : 'ok';
        console.log(`${tag} ${WORLD} ${res.gate_mode} inv=${JSON.stringify(res.inventory)} moves=${res.moves} accepted=${res.accepted} refused=${res.refused} gate_passes=${res.gate_passes} gate_refusals=${res.gate_refusals} waits=${res.waits} warps=${res.warps} rooms=${res.rooms} frames=${res.frames} boot=[${(res.transitions ?? []).slice(0, 4).join(" -> ")}]`);
        for (const d of res.divergences.slice(0, 3)) console.log('   ', JSON.stringify(d));
    });
}
report.lattice_items = latticeItems.map((x) => `${x.name}#${x.id}<=${x.max}`);
report.inventories = invs.length;
report.total = total;
report.seconds = (Date.now() - t0) / 1000;
report.pin_failures = pinFail;
console.log(JSON.stringify({ ...report }, null, 0));
if (JSON_OUT) fs.writeFileSync(JSON_OUT, JSON.stringify({ ...report, runs }, null, 2) + '\n');
process.exit(total.divergences === 0 && pinFail.length === 0 ? 0 : 1);
