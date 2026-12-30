// A disc image on the card, as card.js reads it: at once, by requests that the worker waits for.

const SECTOR = 2048, CHUNK = 64;        // sectors that are fetched together
const KEPT = 128;                       // chunks

// The bytes behind an address of the app. Only a worker may wait like this.
export function fetchNow(address) {
  const request = new XMLHttpRequest();
  request.open('GET', address, false);
  request.responseType = 'arraybuffer';
  request.send();
  if (request.status !== 200) throw new Error(new TextDecoder().decode(request.response) || 'The app does not answer');
  return new Uint8Array(request.response);
}

export class Image {
  // about: preparing.describe(); address(name, args): of a request to the app
  constructor(about, address) {
    this.path = about.path;
    this.leadout = about.leadout;
    this.sectorSize = about.sectorSize;
    this.tracks = about.tracks;
    this.subq = about.subq;
    this.tags = new Set(about.blobs);
    this.address = address;
    this.chunks = new Map();
    this.blobs = new Map();
  }

  sectors(lba, count) {
    const out = new Uint8Array(count * SECTOR);
    for (let at = lba; at < lba + count;) {
      const number = Math.floor(at / CHUNK), first = number * CHUNK;
      const end = Math.min(lba + count, first + CHUNK);
      out.set(this.chunk(number).subarray((at - first) * SECTOR, (end - first) * SECTOR), (at - lba) * SECTOR);
      at = end;
    }
    return out;
  }

  chunk(number) {
    let data = this.chunks.get(number);
    if (data) return data;
    const lba = number * CHUNK, count = Math.min(CHUNK, this.leadout - lba);
    data = fetchNow(this.address('sectors', { path: this.path, lba, count }));
    if (this.chunks.size >= KEPT) this.chunks.delete(this.chunks.keys().next().value);
    this.chunks.set(number, data);
    return data;
  }

  blob(tag) {
    if (!this.tags.has(tag)) return null;
    if (!this.blobs.has(tag)) this.blobs.set(tag, fetchNow(this.address('blob', { path: this.path, tag })));
    return this.blobs.get(tag);
  }
}
