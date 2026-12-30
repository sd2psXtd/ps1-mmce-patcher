// The page's processor and the patcher in it, without a browser (Node.js). Called by app_test.py:
// prepare_test.mjs PATCHER_FOLDER DISC.json DISC.iso     (preparing.describe() and all its sectors)
// Prints {why, log, tags} of preparing a game of two such discs.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import { Processor } from '../companion/page/prepare/r3000.js';
import { prepare } from '../companion/page/prepare/prepare.js';
import { Card } from '../companion/page/prepare/card.js';

const [folder, about, sectors] = process.argv.slice(2);
checkProcessor();
checkOverlay();
if (folder) console.log(JSON.stringify(prepareDisc()));

// Runs instructions at 0x80010000 with these registers; returns the machine's registers and RAM after them.
function run(code, registers = {}) {
  const ram = new ArrayBuffer(0x200000), words = new Uint32Array(ram);
  words.set([...code, 0x0000000d], 0x10000 >> 2);       // break
  const processor = new Processor({ ram, load32: () => 0x12345678 }, () => { processor.stopped = true; });
  for (const [n, value] of Object.entries(registers)) processor.registers[n] = value;
  processor.run(0x80010000);
  return { r: processor.registers, words, count: processor.count };
}

function checkProcessor() {
  const R = (what, d, s, t, shift = 0) => (s << 21 | t << 16 | d << 11 | shift << 6 | what) >>> 0;
  const I = (what, t, s, value) => (what << 26 | s << 21 | t << 16 | value & 0xffff) >>> 0;
  const [MULT, MULTU, DIV, DIVU, MFHI, MFLO] = [0x18, 0x19, 0x1a, 0x1b, 0x10, 0x12];
  const both = (what, a, b) => {
    const { r } = run([R(what, 0, 4, 5), R(MFHI, 2, 0, 0), R(MFLO, 3, 0, 0)], { 4: a, 5: b });
    return BigInt.asUintN(32, BigInt(r[2])) << 32n | BigInt.asUintN(32, BigInt(r[3]));
  };
  for (const a of [0, 1, -1, 7, -7, 0x7fffffff, -0x80000000, 0x12345678, 0x9abcdef0 | 0]) {
    for (const b of [1, -1, 3, -3, 0xffff, 0x10001, 0x7fffffff, -0x80000000, 0xdeadbeef | 0]) {
      const [ua, ub] = [a, b].map(v => BigInt.asUintN(32, BigInt(v)));
      assert.equal(both(MULT, a, b), BigInt.asUintN(64, BigInt(a) * BigInt(b)), `${a} * ${b}`);
      assert.equal(both(MULTU, a, b), ua * ub, `${ua} * ${ub}`);
      assert.equal(both(DIVU, a, b), ua % ub << 32n | ua / ub, `${ua} / ${ub}`);
      assert.equal(both(DIV, a, b), BigInt.asUintN(32, BigInt(a) % BigInt(b)) << 32n | BigInt.asUintN(32, BigInt(a) / BigInt(b)), `${a} / ${b}`);
    }
  }
  assert.equal(both(DIV, 5, 0), 5n << 32n | 0xffffffffn);       // as the console's divider leaves it
  assert.equal(both(DIV, -5, 0), 0xfffffffbn << 32n | 1n);

  // the two halves of a word that is not aligned, read and written, at each of the four places
  const [LWL, LWR, SWL, SWR, LB, LBU, LUI, SW, JAL, BNE] = [0x22, 0x26, 0x2a, 0x2e, 0x20, 0x24, 0x0f, 0x2b, 0x03, 0x05];
  for (let at = 0; at < 4; ++at) {
    const { r, words } = run([
      I(LUI, 9, 0, 0x8002), I(SW, 4, 9, 0), I(SW, 5, 9, 4),
      I(LWR, 2, 9, at), I(LWL, 2, 9, at + 3),                   // $v0 = the word at `at`
      I(SWR, 2, 9, 16 + at), I(SWL, 2, 9, 19 + at),             // the same to 16 + at
      I(LB, 6, 9, 3), I(LBU, 7, 9, 3),
    ], { 4: 0x84838281 | 0, 5: 0x88878685 | 0 });
    const bytes = new Uint8Array(words.buffer, 0x20000);
    const want = [0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88].slice(at, at + 4);
    assert.equal(r[2] >>> 0, want.reduceRight((sum, v) => sum * 256 + v, 0));
    assert.deepEqual([...bytes.subarray(16, 24)], [...Array(at).fill(0), ...want, ...Array(4 - at).fill(0)]);
    assert.deepEqual([r[6], r[7]], [0x84 - 256, 0x84]);
  }

  // The instruction after a jump is still done; a loop; register 0 stays 0; the count.
  const loop = run([
    I(0x09, 8, 0, 3), I(0x09, 9, 9, 5), I(BNE, 0, 8, -2), I(0x09, 8, 8, -1),            // four rounds
    (JAL << 26 | 0x10000 + 28 >> 2) >>> 0, I(0x09, 0, 0, 77), I(0x09, 10, 0, 1), R(0x21, 11, 31, 0),
  ]);
  assert.deepEqual([loop.r[9], loop.r[0], loop.r[10], loop.r[11] >>> 0], [20, 0, 0, 0x80010018]);
  assert.equal(loop.count, 1 + 4 * 3 + 3 + 1);
  assert.throws(() => run([I(0x23, 2, 0, 2)]), /unaligned/);
  assert.throws(() => run([0xffffffff]), /unknown instruction/);
}

// The card takes a table of changed sectors only if the real one would.
function checkOverlay() {
  const accepts = (runs, sectors = 4) => {
    const table = Buffer.alloc(16 + 8 * runs.length + 2048 * sectors);
    table.write('OVL1');
    table.writeUInt32LE(runs.length, 4);
    table.writeUInt32LE(16 + 8 * runs.length, 8);
    runs.forEach(([first, count, data], i) => {
      table.writeUInt32LE(first, 16 + 8 * i);
      table.writeUInt32LE((count | data << 16) >>> 0, 20 + 8 * i);
    });
    return new Card([{ leadout: 100, blob: () => table }], null, {}, () => { }).setOverlay('PV2P', 0) === 0;
  };
  assert.ok(accepts([[10, 2, 0], [12, 2, 2], [98, 2, 0xffff]]));
  assert.ok(!accepts([[10, 2, 0], [11, 2, 2]]), 'they overlap');
  assert.ok(!accepts([[12, 2, 0], [10, 2, 2]]), 'not in order');
  assert.ok(!accepts([[99, 2, 0]]), 'behind the end of the disc');
  assert.ok(!accepts([[10, 2, 3]]), 'more sectors than there are');
  assert.ok(!accepts([[10, 0, 0]]), 'an empty one');
  assert.ok(!accepts([[0x20000000 | 10, 1, 0]]), 'no such group');
}

function prepareDisc() {
  const disc = JSON.parse(fs.readFileSync(about)), data = fs.readFileSync(sectors), log = [];
  const image = { ...disc, sectors: (lba, count) => data.subarray(2048 * lba, 2048 * (lba + count)), blob: () => null };
  const read = name => fs.readFileSync(`${folder}/${name}`);
  // The same as a second disc, and a shorter one, that has to be usable too.
  const shorter = { ...image, leadout: disc.leadout - 20 };
  const { why, changed } = prepare({
    images: [image, shorter], program: read('loader-pc.bin'), payload: read('PV2PAYLD.BIN'),
    about: JSON.parse(read('loader-pc.json')), profile: disc.console, log: text => log.push(text),
  });
  assert.ok(!log.some(line => /CANNOT USE DISC/.test(line)), log.join('\n'));
  return { why, log, tags: changed.flatMap(blobs => [...blobs.keys()]) };
}
