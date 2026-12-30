// The PlayStation's processor, as far as the patcher needs it: every MIPS I instruction for whole numbers, without
// interrupts, caches and timing. Programs run from RAM only. "break N" calls trap(N): that is how the program
// reaches whatever is not here (machine.js).
//
// A load is finished at once. On the console the next instruction still sees the old value; the patcher's build
// makes sure that no program depends on it (tools/verify_isa.py).

export class Processor {
  // memory: load8(address), load16, load32, store8(address, value), store16, store32 for what is not RAM;
  // memory.ram: ArrayBuffer of 2 MB
  constructor(memory, trap) {
    this.memory = memory;
    this.trap = trap;
    this.registers = new Int32Array(32);
    this.stopped = false;
    this.count = 0;                     // instructions so far
  }

  // Runs from address on until stopped is set, by a trap. Every `slice` instructions it calls pause().
  run(address, slice = 1 << 26, pause = () => {}) {
    const memory = this.memory, r = this.registers;
    const ram8 = new Uint8Array(memory.ram), ram16 = new Uint16Array(memory.ram), ram32 = new Int32Array(memory.ram);
    const RAM_END = 0x800000;           // RAM is there four times
    let pc = address | 0, next = pc + 4 | 0;
    let hi = 0, lo = 0, left = slice;
    this.stopped = false;

    const isRam = at => (at & 0x1fffffff) < RAM_END;
    const load8 = at => isRam(at) ? ram8[at & 0x1fffff] : memory.load8(at >>> 0);
    const load16 = at => isRam(at) ? ram16[(at & 0x1ffffe) >> 1] : memory.load16(at >>> 0);
    const load32 = at => isRam(at) ? ram32[(at & 0x1ffffc) >> 2] : memory.load32(at >>> 0) | 0;
    const store32 = (at, value) => {
      if (isRam(at)) ram32[(at & 0x1ffffc) >> 2] = value; else memory.store32(at >>> 0, value >>> 0);
    };
    const aligned = (at, size) => {
      if (at & size - 1) throw new Error('unaligned access to ' + hex(at) + ' at ' + hex(pc - 4));
    };

    for (;;) {
      if (--left === 0) {
        this.count += slice;
        left = slice;
        pause();
      }
      const word = ram32[(pc & 0x1ffffc) >> 2];
      const s = r[word >>> 21 & 31], t = r[word >>> 16 & 31], rt = word >>> 16 & 31;
      const immediate = word << 16 >> 16;
      pc = next;
      next = next + 4 | 0;
      switch (word >>> 26) {
        case 0x00: {
          const rd = word >>> 11 & 31;
          switch (word & 63) {
            case 0x00: r[rd] = t << (word >>> 6 & 31); break;           // sll
            case 0x02: r[rd] = t >>> (word >>> 6 & 31); break;          // srl
            case 0x03: r[rd] = t >> (word >>> 6 & 31); break;           // sra
            case 0x04: r[rd] = t << (s & 31); break;                    // sllv
            case 0x06: r[rd] = t >>> (s & 31); break;                   // srlv
            case 0x07: r[rd] = t >> (s & 31); break;                    // srav
            case 0x08: next = s; break;                                 // jr
            case 0x09: r[rd] = next; next = s; break;                   // jalr
            case 0x0d:                                                  // break
              this.trap(word >>> 6 & 0xfffff);
              if (this.stopped) {
                this.count += slice - left;
                return;
              }
              break;
            case 0x10: r[rd] = hi; break;                               // mfhi
            case 0x11: hi = s; break;                                   // mthi
            case 0x12: r[rd] = lo; break;                               // mflo
            case 0x13: lo = s; break;                                   // mtlo
            case 0x18:                                                  // mult
              lo = Math.imul(s, t);
              hi = high(s >>> 0, t >>> 0) - (s < 0 ? t : 0) - (t < 0 ? s : 0) | 0;
              break;
            case 0x19:                                                  // multu
              lo = Math.imul(s, t);
              hi = high(s >>> 0, t >>> 0);
              break;
            case 0x1a:                                                  // div
              if (t) {
                lo = s / t | 0;
                hi = s % t | 0;
              } else {
                lo = s < 0 ? 1 : -1;
                hi = s;
              }
              break;
            case 0x1b:                                                  // divu
              if (t) {
                lo = (s >>> 0) / (t >>> 0) | 0;
                hi = (s >>> 0) % (t >>> 0) | 0;
              } else {
                lo = -1;
                hi = s;
              }
              break;
            case 0x20: case 0x21: r[rd] = s + t; break;                 // add, addu
            case 0x22: case 0x23: r[rd] = s - t; break;                 // sub, subu
            case 0x24: r[rd] = s & t; break;                            // and
            case 0x25: r[rd] = s | t; break;                            // or
            case 0x26: r[rd] = s ^ t; break;                            // xor
            case 0x27: r[rd] = ~(s | t); break;                         // nor
            case 0x2a: r[rd] = s < t ? 1 : 0; break;                    // slt
            case 0x2b: r[rd] = s >>> 0 < t >>> 0 ? 1 : 0; break;        // sltu
            default: unknown(word, pc - 4);
          }
          break;
        }
        case 0x01: {                                                    // bltz, bgez, bltzal, bgezal
          const taken = (rt & 1) ? s >= 0 : s < 0;
          if (rt & 16) r[31] = next;
          if (taken) next = pc + (immediate << 2) | 0;
          break;
        }
        case 0x02: next = pc & 0xf0000000 | (word & 0x3ffffff) << 2; break;                     // j
        case 0x03: r[31] = next; next = pc & 0xf0000000 | (word & 0x3ffffff) << 2; break;       // jal
        case 0x04: if (s === t) next = pc + (immediate << 2) | 0; break;                        // beq
        case 0x05: if (s !== t) next = pc + (immediate << 2) | 0; break;                        // bne
        case 0x06: if (s <= 0) next = pc + (immediate << 2) | 0; break;                         // blez
        case 0x07: if (s > 0) next = pc + (immediate << 2) | 0; break;                          // bgtz
        case 0x08: case 0x09: r[rt] = s + immediate; break;                                     // addi, addiu
        case 0x0a: r[rt] = s < immediate ? 1 : 0; break;                                        // slti
        case 0x0b: r[rt] = s >>> 0 < immediate >>> 0 ? 1 : 0; break;                            // sltiu
        case 0x0c: r[rt] = s & immediate & 0xffff; break;                                       // andi
        case 0x0d: r[rt] = s | immediate & 0xffff; break;                                       // ori
        case 0x0e: r[rt] = s ^ immediate & 0xffff; break;                                       // xori
        case 0x0f: r[rt] = immediate << 16; break;                                              // lui
        case 0x10: if (!(word >>> 25 & 1)) { if (!(word >>> 23 & 1)) r[rt] = 0; } break;        // mfc0; mtc0 and rfe do nothing
        case 0x20: r[rt] = load8(s + immediate | 0) << 24 >> 24; break;                         // lb
        case 0x21: aligned(s + immediate, 2); r[rt] = load16(s + immediate | 0) << 16 >> 16; break;     // lh
        case 0x22: {                                                                            // lwl
          const at = s + immediate | 0, shift = 24 - ((at & 3) << 3), value = load32(at & ~3);
          r[rt] = value << shift | (shift ? t & (1 << shift) - 1 : 0);
          break;
        }
        case 0x23: aligned(s + immediate, 4); r[rt] = load32(s + immediate | 0); break;         // lw
        case 0x24: r[rt] = load8(s + immediate | 0); break;                                     // lbu
        case 0x25: aligned(s + immediate, 2); r[rt] = load16(s + immediate | 0); break;         // lhu
        case 0x26: {                                                                            // lwr
          const at = s + immediate | 0, shift = (at & 3) << 3, value = load32(at & ~3);
          r[rt] = value >>> shift | (shift ? t & ~(-1 >>> shift) : 0);
          break;
        }
        case 0x28: {                                                                            // sb
          const at = s + immediate | 0;
          if (isRam(at)) ram8[at & 0x1fffff] = t; else memory.store8(at >>> 0, t & 0xff);
          break;
        }
        case 0x29: {                                                                            // sh
          const at = s + immediate | 0;
          aligned(at, 2);
          if (isRam(at)) ram16[(at & 0x1ffffe) >> 1] = t; else memory.store16(at >>> 0, t & 0xffff);
          break;
        }
        case 0x2a: {                                                                            // swl
          const at = s + immediate | 0, shift = 24 - ((at & 3) << 3), old = load32(at & ~3);
          store32(at & ~3, t >>> shift | (shift ? old & ~(-1 >>> shift) : 0));
          break;
        }
        case 0x2b: aligned(s + immediate, 4); store32(s + immediate | 0, t); break;             // sw
        case 0x2e: {                                                                            // swr
          const at = s + immediate | 0, shift = (at & 3) << 3, old = load32(at & ~3);
          store32(at & ~3, t << shift | (shift ? old & (1 << shift) - 1 : 0));
          break;
        }
        default: unknown(word, pc - 4);
      }
      r[0] = 0;
    }
  }
}

// The upper half of the product of two unsigned numbers.
function high(a, b) {
  return Math.floor(((a >>> 16) * b + Math.floor((a & 0xffff) * b / 0x10000)) / 0x10000) | 0;
}

function unknown(word, at) {
  throw new Error('unknown instruction ' + hex(word) + ' at ' + hex(at));
}

export function hex(value) {
  return (value >>> 0).toString(16).padStart(8, '0');
}
