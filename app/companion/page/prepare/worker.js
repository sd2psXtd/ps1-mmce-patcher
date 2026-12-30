// Runs the patcher beside the page. Gets {token, discs, patcher, profile}: the answer of 'describe' and the console;
// answers {text} on the way, then {why, changed: [{path, blobs: [[tag, bytes] ...]} ...]}, or {error}.
import { prepare } from './prepare.js';
import { Image, fetchNow } from './image.js';

const parts = new Map();                // of the patcher: they stay the same

onmessage = ({ data: { token, discs, patcher, profile } }) => {
  const address = (name, args) => new URL('../' + name, location).href + '?' + new URLSearchParams({ ...args, token });
  const part = name => {
    if (!parts.has(name)) parts.set(name, fetchNow(address('patcher', { name })));
    return parts.get(name);
  };
  try {
    const images = discs.map(d => new Image(d, address));
    const { why, changed } = prepare({
      images, profile, about: patcher, program: part('loader-pc.bin'), payload: part('PV2PAYLD.BIN'),
      log: text => { if (/^[A-Z][a-z]/.test(text)) postMessage({ text }); },    // what the bar on the console says too
    });
    postMessage({ why, changed: changed.map((blobs, i) => ({ path: discs[i].path, blobs: [...blobs] })) });
  } catch (e) {
    postMessage({ error: e.message });
  }
};
