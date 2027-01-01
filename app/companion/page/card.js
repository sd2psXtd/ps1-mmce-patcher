// The SD card: choosing and reading it, the list of its games.
import {$, call, doing, formatSize, make, pictureAddress, plural, showTab} from './dom.js';
import {state} from './state.js';
import {withoutCover} from './covers.js';
import {drawBackgrounds} from './backgrounds.js';
import {showBoot} from './boot.js';
import {showGame} from './game.js';
import {pickFolder} from './folders.js';
import {lookForDiscs, updateChoice} from './add.js';
import {watchJobs} from './work.js';
import {showPreparing} from './preparing.js';

// What reading the card is at: on the card button and, without a card, on the page.
function showReading(done, of) {
  const text = of ? `Reading the card: ${done} of ${of}` : 'Reading the card';
  $('#card span').textContent = text;
  if (state.card) return;
  const why = 'The first time this takes a while if the card is inside the memory card device.';
  $('#nothing').replaceChildren(make('h2', {}, text), make('p', {}, why));
}

export async function readCard(path) {
  $('#card small').textContent = '';
  showReading(0, 0);
  const askProgress = () => call('jobs').then(r => {
    if (r.reading[1]) showReading(...r.reading);
  }).catch(() => { });
  const steps = setInterval(askProgress, 500);
  try {
    state.card = await call('card', {path});
    state.version = Date.now();
  } catch (e) {
    state.card = null;
    clearInterval(steps);
    showCard();
    throw e;
  }
  clearInterval(steps);
  $('#folder').value = state.card.folder;
  showCard();
}

const chooseCard = doing(async () => {
  const path = await pickFolder('Where is the SD card?', state.card && state.card.path, 'This is the card');
  if (!path) return;
  await readCard(path);
  if (state.sources) await lookForDiscs(state.sources.path);     // which of them the new card has
});

// The cover of a game, or a disc symbol.
export function drawArt(box, game) {
  box.replaceChildren();
  if (!game.cover) {
    const disc = make('span', {className: 'disc-symbol'});
    disc.setAttribute('aria-hidden', 'true');
    box.append(disc);
    return;
  }
  const src = pictureAddress('picture', {path: game.discs[0].path, v: state.version});
  box.append(make('img', {alt: '', loading: 'lazy', src}));
}

// Draws everything that depends on the card.
export function showCard() {
  showCardButton();
  showGames();
  showBoot();
  updateChoice();
  drawBackgrounds();
}

function showCardButton() {
  const button = $('#card'), card = state.card;
  let name = 'Choose the SD card';
  if (card) name = card.path.split(/[\\/]/).filter(Boolean).pop() || card.path;
  $('span', button).textContent = name;
  button.title = card ? card.path : 'Choose the SD card';
  button.toggleAttribute('data-connected', !!card);
  $('small', button).textContent = card ? formatSize(card.free) + ' free' : '';
}

function showGames() {
  const games = state.card ? state.card.games : [];
  $('#games .tools').hidden = !games.length;
  const words = $('#filter').value.trim().toLowerCase();
  const some = games.filter(g => [g.title, g.serial, g.id, g.where].join(' ').toLowerCase().includes(words));
  $('#total').textContent = words ? `${some.length} of ${games.length}` : plural(games.length, 'game');
  $('.library').hidden = !some.length;
  $('#games-list').replaceChildren(...some.map(gameRow));
  showToDo(games);
  showPreparing(games);
  showNothing(games.length, some.length);
}

function gameRow(game) {
  const box = make('span', {className: 'art'});
  drawArt(box, game);
  const warning = game.error || (!game.runs && (game.known || 'Does not run'));
  const detail = warning || (game.several ? plural(game.discs.length, 'disc') : '');
  const title = make('span', {className: 'game-title'}, game.title);
  if (detail) title.append(make('small', {className: warning ? 'warn' : ''}, detail));
  const open = make('button', {
    className: 'game', title: game.discs[0].file, onclick: () => showGame(game),
  }, box, title);
  return make('tr', {},
    make('td', {}, open),
    make('td', {className: 'serial'}, game.serial || '—'),
    make('td', {}, game.region || '—'),
    make('td', {className: 'size'}, formatSize(game.bytes)));
}

// The buttons for what the games still lack.
function showToDo(games) {
  const missing = withoutCover(games), old = games.filter(g => g.old);
  $('#missing').hidden = !missing.length;
  $('#missing').textContent = `Get ${plural(missing.length, 'missing cover')}`;
  $('#old').hidden = !old.length;
  $('#old').textContent = `Bring ${plural(old.length, 'older image')} up to date`;
}

// Why there are no games to see.
function showNothing(total, shown) {
  const none = $('#nothing');
  none.hidden = !!shown;
  if (!state.card) {
    const how = 'Put the SD card of the memory card device into this computer, ' +
      'or connect the device in its USB drive mode.';
    none.replaceChildren(make('h2', {}, 'Choose the SD card'), make('p', {}, how),
      make('button', {className: 'main', onclick: chooseCard}, 'Choose SD card'));
  } else if (!total) {
    none.replaceChildren(make('h2', {}, 'No games on this card yet'),
      make('p', {}, 'Make images of your discs for it.'),
      make('button', {className: 'main', onclick: () => showTab('add')}, 'Add games'));
  } else {
    none.replaceChildren(make('p', {}, 'No games match this search.'));
  }
}

async function updateImages() {
  const behind = state.card.games.filter(g => g.old)
    .flatMap(g => g.discs.filter(d => !d.programs && !d.error).map(d => d.path));
  await call('programs', {paths: behind});
  watchJobs();
}

export function initCard() {
  $('#card').onclick = chooseCard;
  $('#filter').oninput = showGames;
  $('#again').onclick = doing(() => readCard(state.card.path));
  $('#old').onclick = doing(updateImages);
}
