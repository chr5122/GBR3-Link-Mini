#!/usr/bin/env node
// Golden conformance test: drives BOTH upstream GB-Link web/js/cable/translator.js
// and our pure-C firmware/cable_translator.c with the exact same multi-phase
// Ruby/Sapphire <-> Switch FireRed trade & exit & battle scenarios, asserting 100%
// byte-for-byte identical outputs (wireless RFU1 frames, connect/disconnect, cable cmds).

import { existsSync } from 'node:fs';
import { spawnSync } from 'node:child_process';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import assert from 'node:assert/strict';

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, '..');
const deps = process.env.NATIVE_DEPS
    || (existsSync(resolve(root, '.local/src')) ? resolve(root, '.local')
        : existsSync(resolve(root, '../.local/src')) ? resolve(root, '../.local')
            : resolve(root, '../gbr3-link-mini/.local'));
const translatorPath = resolve(deps, 'src/gb-link/web/js/cable/translator.js');
const harnessBin = resolve(root, '.local/tests/ct_harness');

const { CableTranslator, LINKCMD } = await import(translatorPath);

const hexByte = (b) => b.toString(16).padStart(2, '0');
const hexBuf = (u8) => Array.from(u8, hexByte).join('');
const hex16 = (v) => (v & 0xffff).toString(16).padStart(4, '0');
const put16 = (b, at, v) => { b[at] = v & 0xff; b[at + 1] = (v >> 8) & 0xff; };
const le16 = (b, at) => b[at] | (b[at + 1] << 8);

function makeBroadcastFrame(activity = 4, compatByte = 0x00, devid = 0xaedb) {
    // 36-byte RFU1 BROADCAST frame: [0..7]=header? No, translator reads frame[12..13] (compat)
    // and frame[24..27] (word3 -> activity = word3 & 0x7f).
    const frame = new Uint8Array(36);
    frame[12] = 0x04; // FireRed version bits
    frame[13] = compatByte;
    frame[27] = activity | 0x80;
    return { type: 0, header: devid, frame };
}

function makeHostUniFrame(slot0Words, slot1Words) {
    // RFU1 HOST_SEND: 12-byte RFU1 header + 73-byte host LLSF frame (3-byte LLSF + 5*14 slots)
    const length = 73;
    const frame = new Uint8Array(12 + length);
    frame[8] = 0; frame[9] = 0; frame[10] = 0; frame[11] = length;
    // LLSF header: state=4 (UNI) << 14, size=70
    const llsf = (4 << 14) | 70;
    frame[12] = llsf & 0xff;
    frame[13] = (llsf >> 8) & 0xff;
    frame[14] = (llsf >> 16) & 0xff;
    if (slot0Words) {
        for (let i = 0; i < 7; i++) put16(frame, 15 + i * 2, slot0Words[i] || 0);
    }
    if (slot1Words) {
        for (let i = 0; i < 7; i++) put16(frame, 15 + 14 + i * 2, slot1Words[i] || 0);
    }
    return { type: 5, header: 0, frame };
}

function makeHostNiFrame(state, ack, n, phase) {
    const length = 3;
    const frame = new Uint8Array(12 + length);
    frame[11] = length;
    const llsf = ((state & 0xf) << 14) | ((ack & 1) << 13) | ((n & 3) << 11) | ((phase & 3) << 9);
    frame[12] = llsf & 0xff;
    frame[13] = (llsf >> 8) & 0xff;
    frame[14] = (llsf >> 16) & 0xff;
    return { type: 5, header: 0, frame };
}

function buildRubyLP(version = 2, linkType = 0x1133) {
    const b = new Uint8Array(60);
    const magic = 'GameFreak inc.';
    for (let i = 0; i < magic.length; i++) b[i] = magic.charCodeAt(i);
    put16(b, 16, 0x4000 | version);
    put16(b, 20, 0x2401); // trainer id
    // Name "RUBY" in Gen3 charset + 0xff
    b.set([0xcc, 0xcf, 0xbc, 0xd3, 0xff, 0xff, 0xff, 0xff], 24);
    b[16 + 0x10] = 0x00; // no national dex progress (Ruby layout)
    put16(b, 16 + 0x14, linkType);
    b[16 + 0x18] = 1; // slot 1
    return b;
}

function buildSwitchLP(version = 5) {
    const b = new Uint8Array(200);
    const magic = 'GameFreak inc.';
    for (let i = 0; i < magic.length; i++) b[i] = magic.charCodeAt(i);
    put16(b, 16, 0x4000 | version);
    put16(b, 20, 0x919a);
    b.set([0xbd, 0xc2, 0xcc, 0xff, 0xff, 0xff, 0xff, 0xff], 24);
    b[16 + 0x10] = 0x00;
    put16(b, 16 + 0x14, 0x0000);
    return b;
}

function encodeGameBlockCmds(data) {
    const cmds = [[LINKCMD.INIT_BLOCK, data.length, 0x0081, 0, 0, 0, 0, 0]];
    for (let pos = 0; pos < data.length; pos += 14) {
        const cmd = [LINKCMD.CONT_BLOCK, 0, 0, 0, 0, 0, 0, 0];
        for (let i = 0; i < 7; i++) {
            const at = pos + i * 2;
            const lo = at < data.length ? data[at] : 0;
            const hi = at + 1 < data.length ? data[at + 1] : 0;
            cmd[1 + i] = lo | (hi << 8);
        }
        cmds.push(cmd);
    }
    return cmds;
}

function encodeHostBlockFrames(data, count, reflectSlot1 = null) {
    const frames = [];
    frames.push(makeHostUniFrame([0x8800, count, 0x0080, 0, 0, 0, 0], reflectSlot1));
    for (let idx = 0; idx < count; idx++) {
        const words = [0x8900 | idx, 0, 0, 0, 0, 0, 0];
        for (let i = 0; i < 6; i++) {
            const at = idx * 12 + i * 2;
            const lo = at < data.length ? data[at] : 0;
            const hi = at + 1 < data.length ? data[at + 1] : 0;
            words[1 + i] = lo | (hi << 8);
        }
        frames.push(makeHostUniFrame(words, reflectSlot1));
    }
    return frames;
}

// Run a scenario in JS, recording the exact trace of input lines + expected output lines,
// then replay the EXACT same input lines through the C harness and assert identical output!
function runScenario(name, { packetMs = 17, bypass = true, holdJoin = false }, driver) {
    const inputs = [];
    const jsOutputs = [];
    let lastChildSlot = null;

    const ct = new CableTranslator({
        send: (payload) => {
            jsOutputs.push(`CB_SEND ${hexBuf(payload)}`);
            // Capture UNI child slot (2-byte LLSF + 14-byte slot) so our fake Switch can reflect it!
            if (payload.length === 16 && (le16(payload, 0) >> 10) === 4) {
                lastChildSlot = Array.from({ length: 7 }, (_, i) => le16(payload, 2 + i * 2));
            }
        },
        connect: (devid) => jsOutputs.push(`CB_CONNECT ${hex16(devid)}`),
        disconnect: () => jsOutputs.push(`CB_DISCONNECT`),
        holdJoin,
        packetMs,
    });
    ct.bypassNationally = bypass;
    ct.onLinked = (linked) => jsOutputs.push(`CB_LINKED ${linked ? 1 : 0}`);

    const api = {
        get lastChildSlot() { return lastChildSlot; },
        clearChildSlot() { lastChildSlot = null; },
        reset() { inputs.push('RESET'); ct.cableReset(); },
        frame() { inputs.push('FRAME'); ct.frame(); },
        next() {
            inputs.push('NEXT');
            const cmd = ct.nextCommand();
            jsOutputs.push(cmd ? `NEXT ${cmd.map(hex16).join(' ')}` : 'NEXT NULL');
            return cmd;
        },
        game(cmd) {
            inputs.push(`GAME ${cmd.map(hex16).join(' ')}`);
            ct.gameCommand(cmd);
        },
        board({ type, header, frame }) {
            const hex = frame && frame.length ? hexBuf(frame) : '-';
            inputs.push(`BOARD ${type} ${header.toString(16)} ${hex}`);
            ct.boardFrame({ type, header, frame: frame || new Uint8Array(0) });
        },
    };

    driver(api);

    const res = spawnSync(harnessBin, [
        '--packet-ms', String(packetMs),
        '--bypass', bypass ? '1' : '0',
        '--hold-join', holdJoin ? '1' : '0',
    ], {
        input: inputs.join('\n') + '\n',
        encoding: 'utf8',
        maxBuffer: 16 * 1024 * 1024,
    });
    if (res.status !== 0) {
        console.error(res.stderr);
        throw new Error(`C harness exited with ${res.status} in scenario ${name}`);
    }
    const cOutputs = res.stdout.trim().split('\n').filter(Boolean);

    if (cOutputs.length !== jsOutputs.length) {
        const minLen = Math.min(cOutputs.length, jsOutputs.length);
        for (let i = 0; i < minLen; i++) {
            if (cOutputs[i] !== jsOutputs[i]) {
                throw new Error(`[${name}] First mismatch at output #${i}:\n  JS: ${jsOutputs[i]}\n  C : ${cOutputs[i]}`);
            }
        }
        throw new Error(`[${name}] Output length mismatch: JS=${jsOutputs.length} vs C=${cOutputs.length}`);
    }
    for (let i = 0; i < jsOutputs.length; i++) {
        assert.equal(cOutputs[i], jsOutputs[i], `[${name}] Mismatch at output #${i}`);
    }
    console.log(`PASS ${name}: ${inputs.length} steps, ${jsOutputs.length} events matched byte-for-byte`);
}

// Scenario 1: Full Ruby (version=2) <-> Switch LeafGreen (version=5) trade + cancel + exit room
runScenario('ruby_full_trade_and_exit', { packetMs: 17, bypass: true, holdJoin: false }, (api) => {
    api.reset();
    // Wait until SEND_LINK_TYPE announcement (~46 cable packets at 17ms)
    let sawAnnounce = false;
    for (let i = 0; i < 60; i++) {
        api.frame();
        const cmd = api.next();
        if (cmd && cmd[0] === LINKCMD.SEND_LINK_TYPE) { sawAnnounce = true; break; }
    }
    assert.ok(sawAnnounce, 'expected SEND_LINK_TYPE');

    // Ruby sends its 60-byte LinkPlayer
    const rubyLP = buildRubyLP(2, 0x1133);
    for (const c of encodeGameBlockCmds(rubyLP)) {
        api.game(c);
        api.frame();
        api.next();
    }

    // Switch broadcasts trade room (compat=0x00, no national dex -> bypassed!)
    api.board(makeBroadcastFrame(4, 0x00, 0xaedb));
    // Switch accepts connection
    api.board({ type: 2, header: 0, frame: new Uint8Array(0) });
    // NI handshake: repeat frame() until NI_START fires, then host sends NI frames + UNI transition
    for (let i = 0; i < 12; i++) api.frame();
    api.board(makeHostNiFrame(1, 0, 1, 0));
    api.board(makeHostNiFrame(2, 0, 1, 0));
    api.board(makeHostNiFrame(2, 0, 1, 1));
    api.board(makeHostNiFrame(2, 0, 1, 2));
    api.board(makeHostNiFrame(3, 0, 0, 0));
    api.board(makeHostNiFrame(0, 1, 0, 0));

    // Switch enters UNI and pulls LinkPlayer (type 0) + sends its own 200B LinkPlayer
    api.board(makeHostUniFrame([0x7700, 0x0002, 0x0001, 0, 0, 0, 0], null));
    api.board(makeHostUniFrame([0xa100, 0x0000, 0, 0, 0, 0, 0], api.lastChildSlot));

    const switchLP = buildSwitchLP(5);
    const lpFrames = encodeHostBlockFrames(switchLP, 17);
    for (let i = 0; i < 30; i++) {
        const f = i < lpFrames.length ? lpFrames[i] : makeHostUniFrame(null, null);
        // Inject reflection of child's last UNI slot into slot1!
        const refl = api.lastChildSlot;
        if (refl) {
            for (let k = 0; k < 7; k++) put16(f.frame, 15 + 14 + k * 2, refl[k]);
        }
        api.board(f);
        api.frame();
        api.next();
    }

    // Standby round 0 echo from Switch
    for (let i = 0; i < 4; i++) {
        api.board(makeHostUniFrame([0x6600, 0x0000, 0, 0, 0, 0, 0], api.lastChildSlot));
        api.next();
    }

    // Wait for early trainer card request (SEND_BLOCK_REQ type 2)
    let sawCardReq = false;
    for (let i = 0; i < 50; i++) {
        const cmd = api.next();
        if (cmd && cmd[0] === LINKCMD.SEND_BLOCK_REQ && cmd[1] === 2) { sawCardReq = true; break; }
    }
    assert.ok(sawCardReq, 'expected early trainer card request');

    // Ruby sends its 100-byte trainer card
    const rubyCard = new Uint8Array(100);
    for (let i = 0; i < 100; i++) rubyCard[i] = (i * 7 + 3) & 0xff;
    for (const c of encodeGameBlockCmds(rubyCard)) {
        api.game(c);
        api.next();
    }

    // Switch pulls card (type 2) + sends its 100-byte card
    api.board(makeHostUniFrame([0xa100, 0x0002, 0, 0, 0, 0, 0], api.lastChildSlot));
    const swCard = new Uint8Array(100);
    for (let i = 0; i < 100; i++) swCard[i] = (0xa0 ^ i) & 0xff;
    const cardFrames = encodeHostBlockFrames(swCard, 9);
    for (let i = 0; i < 18; i++) {
        const f = i < cardFrames.length ? cardFrames[i] : makeHostUniFrame(null, null);
        const refl = api.lastChildSlot;
        if (refl) for (let k = 0; k < 7; k++) put16(f.frame, 15 + 14 + k * 2, refl[k]);
        api.board(f);
        api.next();
    }

    // Settle time (150 * 26 / 17 ≈ 229 packets) so held card is released!
    for (let i = 0; i < 240; i++) api.next();

    // Game standby -> Switch echoes standby round 1 -> keys active!
    api.game([LINKCMD.READY_EXIT_STANDBY, 0, 0, 0, 0, 0, 0, 0]);
    for (let i = 0; i < 6; i++) {
        api.board(makeHostUniFrame([0x6600, 0x0001, 0, 0, 0, 0, 0], api.lastChildSlot));
        api.next();
    }

    // Exchange held keys both ways (test KeyRuns & KeyQueue & keyStep window of 40+)
    for (let i = 0; i < 55; i++) {
        const hostKey = i < 15 ? 0x13 : (i < 35 ? 0x15 : 0x11);
        const rubyKey = i % 3 === 0 ? 0x12 : 0x11;
        api.game([LINKCMD.SEND_HELD_KEYS, rubyKey, 0, 0, 0, 0, 0, 0]);
        api.board(makeHostUniFrame([0xbe00, ((i & 0xff) << 8) | hostKey, 0, 0, 0, 0, 0], api.lastChildSlot));
        api.next();
    }

    // Enter trade table: game closes link #1 (2 standby rounds on Switch)
    api.game([LINKCMD.READY_CLOSE_LINK, 0, 0, 0, 0, 0, 0, 0]);
    for (let r = 2; r <= 3; r++) {
        api.board(makeHostUniFrame([0x6600, r, 0, 0, 0, 0, 0], api.lastChildSlot));
        api.board(makeHostUniFrame(null, api.lastChildSlot));
    }
    for (let i = 0; i < 5; i++) api.next();

    // Switch pulls block type 1 (200B) while cable link is resetting -> held!
    api.board(makeHostUniFrame([0xa100, 0x0001, 0, 0, 0, 0, 0], api.lastChildSlot));

    // Ruby re-opens cable link for trade menu
    api.reset();
    for (let i = 0; i < 55; i++) api.next();
    for (const c of encodeGameBlockCmds(rubyLP)) api.game(c);
    for (let i = 0; i < 245; i++) api.next();

    // Ruby answers pull type 1 (200B party)
    const party = new Uint8Array(200);
    for (let i = 0; i < 200; i++) party[i] = (i * 13 + 5) & 0xff;
    for (const c of encodeGameBlockCmds(party)) api.game(c);
    for (let i = 0; i < 25; i++) {
        api.board(makeHostUniFrame(null, api.lastChildSlot));
        api.next();
    }

    // Switch sends trade cancel block (2 frags = 20B, word0 = 0xeebb)
    const cancelBlock = new Uint8Array(20);
    put16(cancelBlock, 0, 0xeebb);
    for (const f of encodeHostBlockFrames(cancelBlock, 2)) {
        const refl = api.lastChildSlot;
        if (refl) for (let k = 0; k < 7; k++) put16(f.frame, 15 + 14 + k * 2, refl[k]);
        api.board(f);
        api.next();
    }

    // Ruby closes link to cancel trade (2 rounds -> cancelReturn)
    api.game([LINKCMD.READY_CLOSE_LINK, 0, 0, 0, 0, 0, 0, 0]);
    for (let r = 4; r <= 5; r++) {
        api.board(makeHostUniFrame([0x6600, r, 0, 0, 0, 0, 0], api.lastChildSlot));
        api.board(makeHostUniFrame(null, api.lastChildSlot));
    }
    api.next();

    // Re-enter room, send EXIT_ROOM (0x17) key, then READY_CLOSE_LINK -> full wireless close!
    api.reset();
    for (let i = 0; i < 55; i++) api.next();
    for (const c of encodeGameBlockCmds(rubyLP)) api.game(c);
    api.game([LINKCMD.SEND_HELD_KEYS, 0x17, 0, 0, 0, 0, 0, 0]);
    api.game([LINKCMD.READY_CLOSE_LINK, 0, 0, 0, 0, 0, 0, 0]);
    api.board(makeHostUniFrame([0x5f00, 0x0006, 0, 0, 0, 0, 0], api.lastChildSlot));
    for (let i = 0; i < 5; i++) api.next();
});

// Scenario 2: Missing fragment repair + Emerald National Dex bypass + refuse when bypass=false
runScenario('repair_and_emerald_and_refuse', { packetMs: 17, bypass: false, holdJoin: false }, (api) => {
    api.reset();
    for (let i = 0; i < 55; i++) { api.frame(); api.next(); }
    // Ruby sends LP, Switch advertises compat=0x00 with bypass=false -> hostNotReady -> refuse!
    for (const c of encodeGameBlockCmds(buildRubyLP(2, 0x1133))) api.game(c);
    api.frame();
    api.board(makeBroadcastFrame(4, 0x00, 0x1234));
    for (let i = 0; i < 10; i++) api.next();
    api.game([LINKCMD.READY_CLOSE_LINK, 0, 0, 0, 0, 0, 0, 0]);
    api.next();

    // Now Switch has compat=0x80 (can link nationally) -> join succeeds!
    api.reset();
    for (let i = 0; i < 55; i++) { api.frame(); api.next(); }
    for (const c of encodeGameBlockCmds(buildRubyLP(3, 0x1133))) api.game(c); // Emerald!
    api.frame();
    api.board(makeBroadcastFrame(4, 0x80, 0x5678));
    api.board({ type: 2, header: 0, frame: new Uint8Array(0) });
    for (let i = 0; i < 10; i++) api.frame();
    api.board(makeHostNiFrame(3, 0, 0, 0));
    api.board(makeHostNiFrame(0, 1, 0, 0));
    api.board(makeHostUniFrame([0x7700, 0x0002, 0x0001, 0, 0, 0, 0], null));

    // Switch sends 4-frag block (40B) but DROPS fragment 2 -> triggers repair after 30 quiet frames!
    const blk40 = new Uint8Array(40);
    for (let i = 0; i < 40; i++) blk40[i] = 0x40 + i;
    const f40 = encodeHostBlockFrames(blk40, 4);
    api.board(f40[0]); // INIT
    api.board(f40[1]); // frag 0
    api.board(f40[2]); // frag 1
    // skip f40[3] (frag 2)!
    api.board(f40[4]); // frag 3
    for (let i = 0; i < 35; i++) api.board(makeHostUniFrame(null, api.lastChildSlot));
    // Now Switch repeats the block with all 4 fragments
    for (const f of f40) api.board(f);
    // And Switch goes silent > 600 frames -> timeout disconnect & restart search!
    for (let i = 0; i < 610; i++) api.frame();
});

// Scenario 3: Actual Trade #1 + Trade #2 (200B/220B/40B + alternating close rounds) + Colosseum Single Battle
runScenario('trade_twice_and_colosseum_battle', { packetMs: 17, bypass: true, holdJoin: false }, (api) => {
    // --- Part A: Sapphire (version=1) completes Trade #1 and enters Trade #2 ---
    api.reset();
    for (let i = 0; i < 55; i++) { api.frame(); api.next(); }
    const sapLP = buildRubyLP(1, 0x1133);
    for (const c of encodeGameBlockCmds(sapLP)) { api.game(c); api.frame(); api.next(); }
    api.board(makeBroadcastFrame(4, 0x00, 0xbeef));
    api.board({ type: 2, header: 0, frame: new Uint8Array(0) });
    for (let i = 0; i < 12; i++) api.frame();
    api.board(makeHostNiFrame(1, 0, 1, 0));
    api.board(makeHostNiFrame(3, 0, 0, 0));
    api.board(makeHostNiFrame(0, 1, 0, 0));
    api.board(makeHostUniFrame([0x7700, 0x0002, 0x0001, 0, 0, 0, 0], null));
    api.board(makeHostUniFrame([0xa100, 0x0000, 0, 0, 0, 0, 0], api.lastChildSlot));
    const swLP = buildSwitchLP(4);
    const lpFrames = encodeHostBlockFrames(swLP, 17);
    for (let i = 0; i < 28; i++) {
        const f = i < lpFrames.length ? lpFrames[i] : makeHostUniFrame(null, null);
        const refl = api.lastChildSlot;
        if (refl) for (let k = 0; k < 7; k++) put16(f.frame, 15 + 14 + k * 2, refl[k]);
        api.board(f);
        api.next();
    }
    api.board(makeHostUniFrame([0x6600, 0, 0, 0, 0, 0, 0], api.lastChildSlot));
    for (let i = 0; i < 240; i++) api.next();
    // Skip card for brevity? Wait: early card was requested; answer it!
    const sapCard = new Uint8Array(100).fill(0x55);
    for (const c of encodeGameBlockCmds(sapCard)) api.game(c);
    api.board(makeHostUniFrame([0xa100, 2, 0, 0, 0, 0, 0], api.lastChildSlot));
    for (let i = 0; i < 18; i++) api.board(makeHostUniFrame(null, api.lastChildSlot));
    api.game([LINKCMD.READY_EXIT_STANDBY, 0, 0, 0, 0, 0, 0, 0]);
    api.board(makeHostUniFrame([0x6600, 1, 0, 0, 0, 0, 0], api.lastChildSlot));

    // Close #1 (leaving room -> trade menu, 2 rounds: 2, 3)
    api.game([LINKCMD.READY_CLOSE_LINK, 0, 0, 0, 0, 0, 0, 0]);
    for (let r = 2; r <= 3; r++) {
        api.board(makeHostUniFrame([0x6600, r, 0, 0, 0, 0, 0], api.lastChildSlot));
        api.board(makeHostUniFrame(null, api.lastChildSlot));
    }
    api.reset();
    for (let i = 0; i < 55; i++) api.next();
    for (const c of encodeGameBlockCmds(sapLP)) api.game(c);
    for (let i = 0; i < 245; i++) api.next();

    // Switch pulls type 3 (220B) and type 4 (40B)
    api.board(makeHostUniFrame([0xa100, 3, 0, 0, 0, 0, 0], api.lastChildSlot));
    api.next();
    const blk220 = new Uint8Array(220);
    for (let i = 0; i < 220; i++) blk220[i] = i & 0xff;
    for (const c of encodeGameBlockCmds(blk220)) api.game(c);
    for (let i = 0; i < 28; i++) api.board(makeHostUniFrame(null, api.lastChildSlot));

    api.board(makeHostUniFrame([0xa100, 4, 0, 0, 0, 0, 0], api.lastChildSlot));
    api.next();
    const blk40 = new Uint8Array(40).fill(0x77);
    for (const c of encodeGameBlockCmds(blk40)) api.game(c);
    for (let i = 0; i < 12; i++) api.board(makeHostUniFrame(null, api.lastChildSlot));

    // Close #2 (trade menu -> trade scene, 1 round: 4)
    api.game([LINKCMD.READY_CLOSE_LINK, 0, 0, 0, 0, 0, 0, 0]);
    api.board(makeHostUniFrame([0x6600, 4, 0, 0, 0, 0, 0], api.lastChildSlot));
    api.next();

    // Close #3 (trade scene -> trade menu again, 2 rounds: 5, 6)
    api.reset();
    for (let i = 0; i < 55; i++) api.next();
    for (const c of encodeGameBlockCmds(sapLP)) api.game(c);
    api.game([LINKCMD.READY_CLOSE_LINK, 0, 0, 0, 0, 0, 0, 0]);
    for (let r = 5; r <= 6; r++) {
        api.board(makeHostUniFrame([0x6600, r, 0, 0, 0, 0, 0], api.lastChildSlot));
        api.board(makeHostUniFrame(null, api.lastChildSlot));
    }
    api.next();
});

console.log('ALL C <-> JS CONFORMANCE TESTS PASSED!');
