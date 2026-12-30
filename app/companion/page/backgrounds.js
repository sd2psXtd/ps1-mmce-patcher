// The background pictures of the card.
import {$, call, doing, make, pictureAddress, plural, say, withoutSuffix} from './dom.js';
import {state} from './state.js';
import {canvasPixels} from './covers.js';

function backgroundTile(name) {
  const src = pictureAddress('background_picture', {path: state.card.path, name, v: state.version});
  const remove = doing(async () => {
    const reply = await call('background_remove', {path: state.card.path, name});
    state.card.backgrounds = reply.backgrounds;
    drawBackgrounds();
  });
  const caption = make('figcaption', {}, make('span', {title: name}, name),
    make('button', {className: 'plain', onclick: remove}, 'Remove'));
  return make('figure', {}, make('img', {alt: '', src}), caption);
}

export function drawBackgrounds() {
  $('#scene-add').disabled = !state.card;
  const names = state.card ? state.card.backgrounds : [];
  $('.scenes').replaceChildren(...names.map(backgroundTile));
}

async function addBackgrounds(files) {
  const pictures = [...files].filter(f => f.type.startsWith('image/'));
  if (!state.card) throw new Error('Choose the SD card first');
  if (!pictures.length) throw new Error('Drop a picture file here');
  for (const file of pictures) {
    say(`Adding ${file.name}`);
    const image = await createImageBitmap(file);
    const pixels = canvasPixels(image, ...state.screenShape, 4 / 3);
    const reply = await call('background', {path: state.card.path, name: withoutSuffix(file.name), pixels});
    state.card.backgrounds = reply.backgrounds;
  }
  state.version = Date.now();
  drawBackgrounds();
  say(`${plural(pictures.length, 'background')} on the card`);
}

export function initBackgrounds() {
  $('#scene-add').onclick = () => $('#scenes input').click();
  $('#scenes input').onchange = doing(async e => {
    const files = [...e.target.files];
    e.target.value = '';                    // so that the same file can be chosen again
    if (files.length) await addBackgrounds(files);
  });
  const wall = $('#scenes');
  wall.ondragover = e => {
    e.preventDefault();
    wall.classList.add('over');
  };
  wall.ondragleave = e => {
    if (!wall.contains(e.relatedTarget)) wall.classList.remove('over');
  };
  wall.ondrop = doing(async e => {
    e.preventDefault();
    wall.classList.remove('over');
    await addBackgrounds(e.dataTransfer.files);
  });
}
