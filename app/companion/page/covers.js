// Covers: pictures from a file or from the internet become the pixels the app wants.
import {$, call, doing, make, pictureAddress, plural, say} from './dom.js';
import {state} from './state.js';
import {showCard} from './card.js';

// The games for which a cover can be asked for.
export const withoutCover = games => games.filter(g => !g.cover && g.serial && !g.error);

// The middle of the picture, `wide` times as wide as high, on w x h pixels whatever shape they have on the
// TV. Returns base64 of 4 bytes a pixel.
export function canvasPixels(image, w, h, wide) {
  const canvas = make('canvas', {width: w, height: h});
  const context = canvas.getContext('2d', {willReadFrequently: true});
  const iw = Math.min(image.width, image.height * wide), ih = Math.min(image.height, image.width / wide);
  context.imageSmoothingQuality = 'high';
  context.fillRect(0, 0, w, h);
  context.drawImage(image, (image.width - iw) / 2, (image.height - ih) / 2, iw, ih, 0, 0, w, h);
  const bytes = context.getImageData(0, 0, w, h).data;
  let text = '';
  // In pieces: a function call takes only so many arguments.
  for (let i = 0; i < bytes.length; i += 8192) {
    text += String.fromCharCode(...bytes.subarray(i, i + 8192));
  }
  return btoa(text);
}

// Makes a picture the cover of these images.
export async function putCover(blob, paths) {
  const image = await createImageBitmap(blob), wide = image.width / image.height;
  const [width, height] = state.coverShape;
  const nearlySquare = wide > 0.8 && wide < 1.3;        // then all of it is taken
  const pixels = canvasPixels(image, width, height, nearlySquare ? wide : 1);
  await call('cover', {paths, width, height, pixels});
}

// Fetches the cover of a serial number through the app and puts it into the images.
export async function findCover(serial, paths) {
  const reply = await fetch(pictureAddress('find_cover', {serial}));
  if (!reply.ok) throw new Error(await reply.text() || 'No cover');
  await putCover(await reply.blob(), paths);
}

async function findMissing() {
  const list = withoutCover(state.card.games), button = $('#missing');
  let good = 0;
  button.disabled = true;
  for (const [i, game] of list.entries()) {
    button.textContent = `Cover ${i + 1} of ${list.length}`;
    try {
      await findCover(game.serial, game.discs.map(d => d.path));
      ++good;
      game.cover = true;
    } catch (e) {
      if (/not running/.test(e.message)) break;       // no cover for one game is no reason to stop
    }
  }
  button.disabled = false;
  state.version = Date.now();
  showCard();
  say(`${good} of ${plural(list.length, 'cover')} found`);
}

async function saveAddress() {
  await call('covers', {address: $('#address').value.trim()});
  say('Saved');
}

export function initCovers() {
  $('#missing').onclick = doing(findMissing);
  $('#address-save').onclick = doing(saveAddress);
}
