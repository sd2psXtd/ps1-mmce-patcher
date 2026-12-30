// A PlayStation that is just enough to run the patcher in: RAM, the few places of the BIOS that it looks at, and the BIOS
// functions that it calls. What differs from console to console comes from the profile, which the launcher has
// written to the card (menu/src/console.c).

import { Processor } from './r3000.js';

const KERNEL = {                        // where the patcher looks (launcher/kernel_ram.c)
  functionsA: 0xa0,                     // the entry of the BIOS's functions A0h
  tableC: 0x674,                        // addresses of the functions C0h
  changeClearRCnt: 0x0a,                // one of them
  cardStatus: 0x5f00,                   // _card_status is found from here on
  free: 0x500,                          // for made-up code
};
const REGION = 0x1fc7ff52;              // in the ROM: 'E' on a European console

export class Console {
  // traps: functions (console, a0, a1, a2, a3) by the number of their "break"
  constructor(profile, traps) {
    this.profile = profile;
    this.ram = new ArrayBuffer(0x200000);
    this.bytes = new Uint8Array(this.ram);
    this.words = new Uint32Array(this.ram);
    this.traps = traps;
    this.conf = [0x10, 4, 0x801fff00];  // EvCB, TCB, stack: as the BIOS sets them up without a game's wishes
    this.processor = new Processor(this, number => this.trap(number));
    this.setUpKernel();
  }

  setUpKernel() {
    const { cardState, counterFlag } = this.profile;
    this.trapA = this.traps.length;
    this.write32(KERNEL.functionsA, this.trapA << 6 | 0x0d, 0x03e00008, 0);             // break; jr $ra; nop
    if (cardState >>> 16 === 0x9404)    // lui $v0,0; addu; lbu $v0,..($v0); jr $ra
      this.write32(KERNEL.cardStatus, 0x3c020000, 0x00441021, (0x9042 << 16 | cardState & 0xffff) >>> 0, 0x03e00008);
    const offset = counterFlag - 0x80010000;
    this.write32(KERNEL.free, offset < 0 && offset >= -0x8000 ? 0x3c0f0001 : 0, (0x25ef << 16 | offset & 0xffff) >>> 0);    // lui $t7,1; addiu $t7
    this.write32(KERNEL.tableC + 4 * KERNEL.changeClearRCnt, KERNEL.free);
  }

  trap(number) {
    const r = this.processor.registers;
    const result = number === this.trapA ? this.functionA(r[9], r[4], r[5], r[6])
      : this.traps[number](this, r[4] >>> 0, r[5] >>> 0, r[6] >>> 0, r[7] >>> 0);
    r[2] = result | 0;
  }

  // The BIOS's functions A0h that the patcher uses.
  functionA(number, a, b, c) {
    switch (number) {
      case 0x44: return 0;              // FlushCache
      case 0x72: return 0;              // _96_remove
      case 0x9c:                        // SetConf
        this.conf = [a, b, c];
        return 0;
      case 0x9d:                        // GetConf
        [a, b, c].forEach((at, i) => this.write32(at, this.conf[i]));
        return 0;
      default:
        throw new Error('BIOS function A0h:' + number.toString(16));
    }
  }

  // ---- memory for the traps ----
  read32(at) {
    return this.words[(at & 0x1ffffc) >> 2];
  }

  write32(at, ...values) {
    values.forEach((v, i) => { this.words[((at & 0x1ffffc) >> 2) + i] = v; });
  }

  write8(at, value) {
    this.bytes[at & 0x1fffff] = value;
  }

  write16(at, value) {
    this.write8(at, value);
    this.write8(at + 1, value >> 8);
  }

  view(at, bytes) {
    return this.bytes.subarray(at & 0x1fffff, (at & 0x1fffff) + bytes);
  }

  text(at, most = 240) {
    const view = this.view(at, most), end = view.indexOf(0);
    return String.fromCharCode(...view.subarray(0, end < 0 ? most : end));
  }

  // ---- what is not RAM: registers that nobody listens to, and one byte of the ROM ----
  load8(at) {
    return (at & 0x1fffffff) === REGION && this.profile.european ? 0x45 : 0;
  }

  load16() { return 0; }
  load32() { return 0; }
  store8() {}
  store16() {}
  store32() {}

  // ---- running ----
  // Starts the program at `at` with the stack below `stack`; comes back when a trap has called stop().
  run(at, stack, slice, pause) {
    this.processor.registers[29] = stack;
    this.processor.run(at, slice, pause);
  }

  stop() {
    this.processor.stopped = true;
    return 0;
  }
}
