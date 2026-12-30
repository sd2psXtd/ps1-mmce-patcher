// MMCE Companion's page: wires the parts together and reads the card that was used last.
import {$, all, call, doing, showTab} from './dom.js';
import {state} from './state.js';
import {initCard, readCard, showCard} from './card.js';
import {initCovers} from './covers.js';
import {initBackgrounds} from './backgrounds.js';
import {fillConsoles, initBoot} from './boot.js';
import {initGame} from './game.js';
import {initAdd} from './add.js';
import {initWork, watchJobs} from './work.js';
import {initPreparing} from './preparing.js';

function initPage() {
  all('[data-tab]').forEach(b => b.onclick = () => showTab(b.dataset.tab));
  all('[data-close]').forEach(b => b.onclick = () => b.closest('dialog').close());
}

const begin = doing(async () => {
  showCard();
  const start = await call('start');
  state.coverShape = start.cover;
  state.screenShape = start.screen;
  state.settings = start.settings;
  state.consoles = start.consoles;
  fillConsoles();
  $('#address').value = start.settings.covers;
  // The card of last time, else one that looks like the card.
  const last = start.settings.card;
  const likely = start.places.find(p => p.path === last) || start.places.find(p => p.likely);
  if (likely) {
    await readCard(likely.path);
  } else if (last) {
    await readCard(last).catch(() => { });     // it is not there this time: the page says "Choose"
  }
  watchJobs();
});

initPage();
initCard();
initCovers();
initBackgrounds();
initBoot();
initGame();
initAdd();
initWork();
initPreparing();
begin();
