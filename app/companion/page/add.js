// Adding games: the discs in a folder of the computer, choosing some, making their images.
import {$, all, call, doing, formatSize, make, plural, withoutSuffix} from './dom.js';
import {state} from './state.js';
import {pickFolder} from './folders.js';
import {watchJobs} from './work.js';

// Is it worth an image?
const fresh = source => !source.error && !source.there && source.runs;

// The discs whose boxes are ticked. A box has the number of its disc in data-i.
const chosen = () => all('#sources input:checked').map(box => state.sources.found[box.dataset.i]);

// The boxes of the new discs that the search does not hide.
function shownNew() {
  if (!state.sources) return [];
  return all('#sources label:not([hidden]) input:not(:disabled)')
    .filter(box => fresh(state.sources.found[box.dataset.i]));
}

function sourceRemark(source) {
  if (source.error) return source.error;
  const there = source.there && 'already on the card';
  const where = source.where !== '.' && source.where;
  const tracks = source.audio && plural(source.audio, 'audio track');
  return [source.known, there, where, tracks].filter(Boolean).join(', ');
}

function sourceRow(source, i, tick) {
  const box = make('input', {
    type: 'checkbox', disabled: !!source.error, checked: tick && fresh(source), onchange: updateChoice,
  });
  box.dataset.i = i;
  const warn = source.error || source.known ? 'warn' : '';
  const name = make('span', {}, make('b', {}, withoutSuffix(source.file)),
    make('small', {className: warn}, sourceRemark(source)));
  return make('label', {}, box, name, make('small', {className: 'code'}, source.id),
    make('small', {className: 'size'}, source.bytes ? formatSize(source.bytes) : ''));
}

export async function lookForDiscs(path) {
  $('#fromwhere').textContent = 'Looking for disc images';
  $('#found').hidden = true;
  $('#addhelp').hidden = true;
  try {
    state.sources = await call('sources', {path, card_path: state.card ? state.card.path : ''});
  } catch (e) {
    $('#fromwhere').textContent = '';
    $('#addhelp').hidden = false;
    throw e;
  }
  const {found} = state.sources;
  $('#fromwhere').textContent = `${state.sources.path}: ${plural(found.length, 'disc')}`;
  $('#found').hidden = !found.length;
  $('#addhelp').hidden = !!found.length;
  if (!found.length) $('h2', $('#addhelp')).textContent = 'No disc images found';
  const few = found.filter(fresh).length <= 30;       // a whole collection is not meant to go on the card
  $('#sift').value = '';
  $('#sources').replaceChildren(...found.map((source, i) => sourceRow(source, i, few)));
  updateChoice();
}

function makeLabel(count) {
  if (!state.card) return 'Choose the card first';
  if (count) return `Import ${plural(count, 'disc')}`;
  return 'Import to SD card';
}

function choiceText(list) {
  if (!list.length) return '';
  const bytes = list.reduce((n, s) => n + s.bytes, 0);
  const left = state.card ? `; the card has ${formatSize(state.card.free)} left` : '';
  return `${plural(list.length, 'disc')}, ${formatSize(bytes)}` + left;
}

// The count, the button and the box "all", after the choice, the search or the card changed.
export function updateChoice() {
  const list = state.sources ? chosen() : [], button = $('#make');
  $('#count').textContent = choiceText(list);
  button.disabled = !list.length || !state.card;
  button.textContent = makeLabel(list.length);
  const some = shownNew();
  $('#all').checked = !!some.length && some.every(box => box.checked);
  $('#allof').textContent = $('#sift').value ? 'All of these' : 'All new ones';
}

// Hides the discs that lack one of the words of the search.
function sift() {
  const words = $('#sift').value.toLowerCase().split(/\s+/).filter(Boolean);
  all('#sources label').forEach(row => {
    const source = state.sources.found[$('input', row).dataset.i];
    const text = (source.file + ' ' + source.id).toLowerCase();
    row.hidden = !words.every(word => text.includes(word));
  });
  updateChoice();
}

async function makeImages() {
  const reply = await call('pack', {
    card_path: state.card.path,
    items: chosen().map(s => ({path: s.path, bytes: s.bytes})),
    folder: $('#folder').value,
    own_folder: $('#own').checked,
  });
  if ($('#covers').checked) reply.jobs.forEach(id => state.wanted.add(id));
  if ($('#ready').checked && !$('#ready').disabled) reply.jobs.forEach(id => state.wantedReady.add(id));
  all('#sources input').forEach(box => box.checked = false);
  updateChoice();
  watchJobs();
}

async function chooseSource() {
  const begin = state.sources ? state.sources.path : state.settings.source;
  const path = await pickFolder('Choose source folder', begin, 'Scan this folder');
  if (path) await lookForDiscs(path);
}

export function initAdd() {
  $('#from').onclick = doing(chooseSource);
  $('#all').onchange = e => {
    shownNew().forEach(box => box.checked = e.target.checked);
    updateChoice();
  };
  $('#sift').oninput = sift;
  $('#make').onclick = doing(makeImages);
}
