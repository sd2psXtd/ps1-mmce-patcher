// The dialog for one game: its discs, title, cover and playlist.
import {$, call, doing, formatSize, make, plural, say} from './dom.js';
import {state} from './state.js';
import {drawArt, readCard} from './card.js';
import {findCover, putCover} from './covers.js';

function discRow(disc) {
  const tracks = disc.audio && plural(disc.audio, 'audio track');
  const text = disc.error || [formatSize(disc.bytes), tracks].filter(Boolean).join(', ');
  return make('li', {}, disc.file, make('br'), make('small', {className: disc.error ? 'warn' : ''}, text));
}

export function showGame(game) {
  state.openGame = game;
  const dialog = $('#detail');
  $('h2', dialog).textContent = game.title;
  drawArt($('.art', dialog), game);
  $('#name').value = game.discs[0].name || game.title;
  $('#find').disabled = !game.serial;
  $('#find').title = game.serial ? '' : 'The image has no serial number';
  const facts = [game.serial, game.region, 'Folder ' + game.where].filter(Boolean).join(', ');
  const known = game.known ? [make('p', {className: 'warn'}, game.known + '.')] : [];
  $('#facts').replaceChildren(make('small', {}, facts), ...known);
  $('ul', dialog).replaceChildren(...game.discs.map(discRow));
  $('#list').hidden = !game.several || game.playlist;
  if (!dialog.open) dialog.showModal();
}

const discPaths = () => state.openGame.discs.map(d => d.path);

// After a change: reads the card again and shows the same game.
async function reload() {
  const first = state.openGame.discs[0].path;
  await readCard(state.card.path);
  const game = state.card.games.find(g => g.discs[0].path === first);
  if (game && $('#detail').open) showGame(game);
}

async function useCover(file) {
  await putCover(file, discPaths());
  await reload();
}

function initCoverDrop() {
  const art = $('#detail .art');
  art.ondragover = e => {
    e.preventDefault();
    art.classList.add('over');
  };
  art.ondragleave = () => art.classList.remove('over');
  art.ondrop = doing(async e => {
    e.preventDefault();
    art.classList.remove('over');
    const file = e.dataTransfer.files[0];
    if (!file || !file.type.startsWith('image/')) throw new Error('Drop a picture file here');
    await useCover(file);
  });
}

export function initGame() {
  $('#find').onclick = doing(async () => {
    await findCover(state.openGame.serial, discPaths());
    await reload();
  });
  $('#choose').onclick = () => $('#detail input[type=file]').click();
  $('#detail input[type=file]').onchange = doing(async e => {
    const file = e.target.files[0];
    e.target.value = '';
    if (file) await useCover(file);
  });
  initCoverDrop();
  $('#name-save').onclick = doing(async () => {
    for (const path of discPaths()) await call('title', {path, title: $('#name').value});
    await reload();
    say('Saved');
  });
  $('#list').onclick = doing(async () => {
    const {folder, game} = state.openGame.discs[0];
    await call('playlist', {folder, game});
    await reload();
    say('The playlist is made');
  });
}
