// Prepares a game for the console on the PC: runs the patcher itself, as it is in the launcher, over an image. What it
// writes into the image is the same that the console would write at the game's first start.

import { Card } from './card.js';
import { Console } from './console.js';

const LAUNCHER = 0x801c0000, STACK = 0x801ff000, REQUEST = 0x801f8000;          // launcher/pv2_request.h
const REQUEST_MAGIC = 0x52325650, PREPARE = 0x400;
const LONGEST = 40e9;                   // instructions: some ten minutes

// images: image.js, the discs of a game. program, payload: loader-pc.bin and PV2PAYLD.BIN; about: loader-pc.json; profile: the console's.
// Returns {why: '' or why the game cannot be prepared, changed: for each image a Map of tag -> bytes, instructions}.
export function prepare({ images, program, payload, about, profile, log = () => {} }) {
  let why = null;
  const card = new Card(images, payload, profile, log);
  const functions = card.functions(text => { why = text; }, about.build);
  const traps = about.traps.map(name => functions[name] ?? (() => { throw new Error('the patcher called ' + name); }));
  const machine = new Console(profile, traps);
  machine.view(LAUNCHER, program.length).set(program);
  writeRequest(machine, images.length > 1 ? 'GAME.M3U' : 'GAME.MMCD');
  machine.run(LAUNCHER, STACK, 1 << 28, () => {
    if (machine.processor.count > LONGEST) throw new Error('the patcher does not come to an end');
  });
  return { why, changed: why ? [] : card.changed, instructions: machine.processor.count };
}

function writeRequest(machine, name) {
  machine.write32(REQUEST, REQUEST_MAGIC, (~REQUEST_MAGIC ^ PREPARE) >>> 0, PREPARE);
  machine.view(REQUEST + 12, name.length).set(new TextEncoder().encode(name));
}
