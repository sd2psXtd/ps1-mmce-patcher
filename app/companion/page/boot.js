// What the console starts from the card: the launcher and the boot cards.
import {$, all, call, doing, make, say} from './dom.js';
import {state} from './state.js';
import {readCard} from './card.js';

const ALL = 'all';                    // the value of "All consoles" in the list

const named = version => version ? `Version ${version}` : 'An older version';

// launcher.now of the card -> what the page says
const LAUNCHER = {
  none: () => 'The launcher is not on this card. It goes to the top folder as BOOT.EXE; ' +
    'boot discs, boot cartridges and boot cards start that file.',
  same: ({version}) => `${named(version)} of the launcher is on the card, as BOOT.EXE. It is up to date.`,
  older: ({version, ours}) => `${named(version)} of the launcher is on the card. Version ${ours} is here.`,
  newer: ({version, ours}) => `${named(version)} of the launcher is on the card. It is newer than the one ` +
    `here (${ours}): look for a newer sd2psXtd Companion too.`,
  build: ({version}) => `Another build of version ${version} of the launcher is on the card.`,
  other: () => 'BOOT.EXE on this card is another program. It is kept as BOOT-OLD.EXE if you install the launcher.',
};

const BUTTON = {
  same: 'Install the launcher', older: 'Update the launcher', newer: 'Go back to the older one',
  build: 'Install the one from here',
};

function launcherText() {
  if (!state.card) return 'Choose the SD card first.';
  const {now, here} = state.card.launcher;
  if (!here) return 'This copy of sd2psXtd Companion comes without the launcher.';
  return LAUNCHER[now](state.card.launcher);
}

function showLauncher() {
  const launcher = state.card ? state.card.launcher : {here: false};
  $('#launcher').textContent = launcherText();
  $('#install').disabled = !launcher.here || launcher.now === 'same';
  $('#install').textContent = BUTTON[launcher.now] || 'Install the launcher';
  const update = launcher.here && launcher.now === 'older';
  $('#update').hidden = !update;
  if (update) $('#update').textContent = `Update the launcher to ${launcher.ours}`;
}

function showBootCards() {
  const there = state.card ? state.card.boot_cards : [];
  const none = !state.consoles.length;
  $('#bootcards').replaceChildren(...there.map(b => make('li', {}, `Channel ${b.channel}: ${b.name}`)));
  $('#console').disabled = none;
  $('#boot-add').disabled = none || !state.card || !$('#console').value;
}

export function showBoot() {
  showLauncher();
  showBootCards();
}

// The list of the consoles, once they are known.
export function fillConsoles() {
  const byName = state.consoles.slice().sort((a, b) => a.localeCompare(b, 'en', {numeric: true}));
  $('#console').replaceChildren(
    make('option', {value: ''}, state.consoles.length ? 'Your console' : 'This copy comes without boot cards'),
    ...byName.map(name => make('option', {value: name}, name)),
    make('option', {value: ALL}, 'All consoles'));
  showBootCards();
}

async function installLauncher() {
  const {kept} = await call('install', {path: state.card.path});
  await readCard(state.card.path);
  say('The launcher is on the card.' + (kept ? ` The program that was there is now ${kept}.` : ''));
}

async function installBootCards() {
  const choice = $('#console').value;
  const consoles = choice === ALL ? state.consoles : [choice];
  const {channels, launcher} = await call('boot_cards', {path: state.card.path, consoles});
  await readCard(state.card.path);
  const done = choice === ALL ? 'The boot cards are on the card.' : `The boot card is channel ${channels[choice]}.`;
  say(done + (launcher ? ' The launcher is on the card too.' : ''));
}

export function initBoot() {
  for (const button of all('#install, #update')) button.onclick = doing(installLauncher);
  $('#console').onchange = showBootCards;
  $('#boot-add').onclick = doing(installBootCards);
}
