// The card and the image on it, as the patcher sees them on a console: the functions of the card library that the launcher
// for the PC leaves out (launcher/build.py). They work on images that deliver their parts at once (image.js), and
// keep what is written until the end. Results as in ps1-mmce/src/mmce/mmce_fs.h.

const OK = 0, EOF = 1, INVALID = 3, BAD_HANDLE = 4, ACCESS = 5, NOT_FOUND = 6, RANGE = 14;
const FAILED = 0x100;                   // pv2_disc_*: 0x100 | result
const NONE = 0xffffffff;
const DISC = 1, FIRST_HANDLE = 0x11;    // handles: the mounted disc, and from where on the open files are; as the card gives them
const SECTOR = 2048;
const RUNS_MAX = 256;                   // of an overlay
const BLOB = { read: 0, replace: 1, update: 2 };
const PAYLOAD = 'PV2PAYLD.BIN';
const RELOAD = 8, LADDER = [3, 4, 5, 6, 7, 8, 10];      // speeds: every start on a console measures its own

export class Card {
  // images: image.js, the discs of a game; payload: the bytes of PV2PAYLD.BIN; log(text): what the patcher says
  constructor(images, payload, profile, log) {
    this.images = images;
    this.image = images[0];             // the disc that is in
    this.payload = payload;
    this.profile = profile;
    this.log = log;
    this.files = [];
    this.overlay = null;
    this.changed = images.map(() => new Map());         // tag -> bytes, for every disc
  }

  get changes() {
    return this.changed[this.images.indexOf(this.image)];
  }

  // ---- files and blobs ----
  bytesOf(tag) {
    return this.changes.get(tag) ?? this.image.blob(tag);
  }

  openHandle(file) {
    let n = this.files.findIndex(f => !f);
    if (n < 0) n = this.files.length;
    this.files[n] = { at: 0, ...file };
    return n + FIRST_HANDLE;
  }

  file(handle) {
    return this.files[handle - FIRST_HANDLE];
  }

  openFile(name) {
    return name === PAYLOAD ? this.openHandle({ data: this.payload, size: this.payload.length }) : -NOT_FOUND;
  }

  sectorBytes() {
    return this.image.leadout * this.image.sectorSize;
  }

  openBlob(tag, access) {
    if (tag === 'SECT')                 // the sectors as they are in the image; only its size is asked for
      return access ? -ACCESS : this.openHandle({ sectors: true, size: this.sectorBytes() });
    if (access === BLOB.replace) return this.openHandle({ writes: tag, data: new Uint8Array(0x10000), size: 0 });
    const data = this.bytesOf(tag);
    if (!data) return -NOT_FOUND;
    if (access === BLOB.update) return this.openHandle({ writes: tag, data: data.slice(), size: data.length });
    return this.openHandle({ reads: tag, data, size: data.length });
  }

  close(handle) {
    const file = this.file(handle);
    if (!file) return BAD_HANDLE;
    if (file.writes) this.changes.set(file.writes, file.data.slice(0, file.size));
    this.files[handle - FIRST_HANDLE] = undefined;
    return OK;
  }

  write(file, bytes) {
    const end = file.at + bytes.length;
    if (end > file.data.length) {
      const more = new Uint8Array(Math.max(end, 2 * file.data.length));
      more.set(file.data.subarray(0, file.size));
      file.data = more;
    }
    file.data.set(bytes, file.at);
    file.at = end;
    file.size = Math.max(file.size, end);
  }

  // ---- the disc ----
  // As in a playlist: another disc is in, and the open blobs are that disc's.
  change(number) {
    if (number > this.images.length) return FAILED | RANGE;
    this.image = this.images[number - 1];
    this.overlay = null;
    for (const file of this.files) {
      if (file?.sectors) file.size = this.sectorBytes();
      if (!file?.reads) continue;
      file.data = this.bytesOf(file.reads) ?? new Uint8Array(0);
      file.size = file.data.length;
      file.at = 0;
    }
    return 0;
  }

  // Puts the changed sectors of a blob over the disc's (ps1-mmce-image.md, OVL1); an empty tag takes them away.
  setOverlay(tag, guard) {
    this.overlay = null;
    if (!tag) return OK;
    const data = this.bytesOf(tag);
    if (!data) return NOT_FOUND;
    const word = at => data[at] | data[at + 1] << 8 | data[at + 2] << 16 | data[at + 3] << 24;
    if (data.length < 16 || word(0) !== 0x314c564f) return INVALID;
    // The card's own rules (sd2psx, ps1_mmce_fs_overlay.c), all but the checksum. The patcher makes a pack of another kind if
    // the card refuses this one: programs that lie in each other give runs that overlap (Newman Haas Racing).
    const count = word(4) >>> 0, stored = data.length - (word(8) >>> 0);
    if (count > RUNS_MAX || stored < 0 || 16 + 8 * count > data.length) return INVALID;
    const runs = [];
    let end = 0;
    for (let i = 0; i < count; ++i) {
      const a = word(16 + 8 * i), b = word(20 + 8 * i);
      const run = { first: a & 0xffffff, group: a >>> 24, count: b & 0xffff, data: b >>> 16 };
      if (!run.count || run.first < end || run.first + run.count > this.image.leadout || run.group > 31) return INVALID;
      if (run.data !== 0xffff && (run.data + run.count) * SECTOR > stored) return INVALID;
      end = run.first + run.count;
      runs.push(run);
    }
    this.overlay = { runs, guard, sectors: data.subarray(word(8)) };
    return OK;
  }

  readSectors(lba, count, to) {
    if (lba + count > this.image.leadout) return RANGE;
    to.set(this.image.sectors(lba, count));
    if (!this.overlay) return OK;
    for (const run of this.overlay.runs) {
      const from = Math.max(run.first, lba), end = Math.min(run.first + run.count, lba + count);
      if (from >= end) continue;
      if (this.overlay.guard >>> run.group & 1) return ACCESS;
      if (run.data === 0xffff) continue;                // as on the disc, and only there to be guarded
      const at = (run.data + from - run.first) * SECTOR;
      to.set(this.overlay.sectors.subarray(at, at + (end - from) * SECTOR), (from - lba) * SECTOR);
    }
    return OK;
  }

  // ---- as the launcher calls them ----
  // Every function: (console, a0, a1, a2, a3); more arguments are on the stack. bus and slot are always the first two.
  functions(finish, buildId) {
    const more = (c, n) => c.read32((c.processor.registers[29] >>> 0) + 16 + 4 * n);
    const handled = (c, value, handleAt, resultAt) => {
      if (value >= 0) c.write8(handleAt, value);
      c.write8(resultAt, value < 0 ? -value : OK);
      return 0;
    };
    const nothing = () => 0;
    return {
      // files
      mmce_fs_open_file: (c, bus, slot, flags, path) => handled(c, this.openFile(c.text(path)), more(c, 0), more(c, 1)),
      mmce_fs_open_disc_blob: (c, bus, slot, disc, tag) =>
        handled(c, this.openBlob(c.text(tag, 4), more(c, 0) & 0xff), more(c, 1), more(c, 2)),
      mmce_fs_close_file: (c, bus, slot, handle, resultAt) => {
        c.write8(resultAt, this.close(handle & 0xff));
        return 0;
      },
      mmce_fs_seek_file: (c, bus, slot, handle) => {    // the offset has 64 bits
        const file = this.file(handle & 0xff), positionAt = more(c, 3);
        if (file) {
          file.at = more(c, 0) + [0, file.at, file.size][more(c, 2) & 0xff];
          c.write32(positionAt, file.at, 0);
        }
        c.write8(more(c, 4), file ? OK : BAD_HANDLE);
        return 0;
      },
      mmce_fs_read_file: (c, bus, slot, handle, to) => {
        const file = this.file(handle & 0xff), wanted = more(c, 0);
        const part = file ? file.data.subarray(file.at, Math.min(file.at + wanted, file.size)) : [];
        c.view(to, part.length).set(part);
        if (file) file.at += part.length;
        c.write32(more(c, 1), part.length);
        c.write8(more(c, 2), !file ? BAD_HANDLE : part.length < wanted ? EOF : OK);
        return 0;
      },
      mmce_fs_write_file: (c, bus, slot, handle, from) => {
        const file = this.file(handle & 0xff), bytes = more(c, 0);
        const mayWrite = file?.writes;
        if (mayWrite) this.write(file, c.view(from, bytes));
        c.write32(more(c, 1), mayWrite ? bytes : 0);
        c.write8(more(c, 2), mayWrite ? OK : ACCESS);
        return 0;
      },
      // the disc
      pv2_disc_open: (c, bus, slot, path, handleAt) => {
        c.write8(handleAt, DISC);
        return 0;
      },
      pv2_disc_toc: (c, bus, slot, disc, track) => {
        const { tracks, leadout } = this.image, number = track & 0xff;
        if (number > tracks.length) return FAILED | RANGE;
        const entry = number ? [tracks[number - 1].type, 0, tracks[number - 1].lba] : [1, tracks.length, leadout];
        c.write8(more(c, 0), entry[0]);
        c.write8(more(c, 1), entry[1]);
        c.write32(more(c, 2), entry[2]);
        return 0;
      },
      pv2_disc_subq: (c, bus, slot, disc, index) => {
        const list = this.image.subq, entry = list[index & 0xffff];
        c.write16(more(c, 2), list.length);
        if (!entry) return FAILED | RANGE;
        c.write32(more(c, 0), entry.lba);
        c.view(more(c, 1), 10).set(entry.q);
        return 0;
      },
      mmce_fs_get_subq_at: (c) => {     // only whether the card has the command
        c.write8(more(c, 1), OK);
        return 0;
      },
      pv2_disc_read: (c, bus, slot, disc, lba) => {
        const count = more(c, 0), to = more(c, 1);      // no sectors: only the first 256 bytes of one
        const room = count ? c.view(to, count * SECTOR) : new Uint8Array(SECTOR);
        const result = this.readSectors(lba, count || 1, room);
        if (!count && !result) c.view(to, 256).set(room.subarray(0, 256));
        return result ? FAILED | result : 0;
      },
      pv2_disc_reader_read: (c, context, at, to, length) => {
        const first = Math.floor(at / SECTOR), last = Math.ceil((at + length) / SECTOR);
        const room = new Uint8Array((last - first) * SECTOR);
        const result = this.readSectors(first, last - first, room);
        if (!result) c.view(to, length).set(room.subarray(at % SECTOR, at % SECTOR + length));
        return result ? -1 : 0;
      },
      mmce_fs_set_disc_overlay: (c, bus, slot, disc, tag) => {
        c.write8(more(c, 1), this.setOverlay(c.text(tag, 4), more(c, 0)));
        return 0;
      },
      pv2_disc_change: (c, bus, slot, disc, number) => this.change(number & 0xff),
      pv2_disc_close: () => FAILED | BAD_HANDLE,
      mmce_fs_close_dir: (c, bus, slot, handle, resultAt) => {
        c.write8(resultAt, BAD_HANDLE);
        return 0;
      },
      // speeds
      probe_burst: (c) => {             // rate, bus, slot, disc; lba, reload, reference, sample, ladder
        LADDER.forEach((reload, i) => c.write16(more(c, 4) + 2 * i, reload));
        return DISC;
      },
      calibrate: () => RELOAD,
      // the console
      find_sound_map: () => this.profile.soundMap,
      burst_sound: () => this.profile.music,
      sector_lines: (c, pal) => (pal !== 0) === this.profile.european ? this.profile.linesUsual : this.profile.linesOther,
      kernel_known: () => this.profile.kernelKnown,
      launcher_build_id: () => buildId,
      sio_bus_default: () => 0xbf000000,                // a bus without functions
      // the picture
      message: (c, text) => { if (text) this.log(c.text(text)); },
      stage: (c, text) => this.log(c.text(text)),
      hex_message: (c, text, value) => this.log(c.text(text) + value.toString(16).toUpperCase().padStart(8, '0')),
      back_to_host: (c, why) => {
        finish(why ? c.text(why) : '');
        return c.stop();
      },
      mmce_game_id_from_cnf: () => -1,                  // no game ID: there is no memory card to choose
      ...Object.fromEntries(['mmce_settle', 'mmce_fs_set_baud', 'mmce_fs_set_read_ack', 'pv2_disc_use_bursts', 'screen_init', 'screen_mode',
        'screen_clear', 'screen_step', 'screen_bar_part', 'sio_init', 'util_time_init', 'util_ticks32', 'util_delay_us'].map(n => [n, nothing])),
    };
  }
}
