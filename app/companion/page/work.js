// Work in progress: the bar at the bottom, and what follows when a job ends.
import {$, call, doing, formatSize, make, say} from './dom.js';
import {state} from './state.js';
import {readCard, showCard} from './card.js';
import {findCover} from './covers.js';
import {prepareGames, stopPreparing, unprepared} from './preparing.js';

const ORDER = {running: 0, waiting: 1, failed: 2, stopped: 3, done: 4};
const isActive = job => ['waiting', 'running'].includes(job.state);

// True if a job has ended since the last look.
function noteChanges(jobs) {
  let news = false;
  for (const job of jobs) {
    const before = state.jobStates[job.id];
    if (before && before !== job.state && ['done', 'failed'].includes(job.state)) news = true;
    state.jobStates[job.id] = job.state;
  }
  return news;
}

function timeLeft(seconds) {
  if (seconds === null) return '';
  if (seconds > 90) return `, ${Math.round(seconds / 60)} min`;
  return `, ${seconds} s`;
}

function jobText(job) {
  if (job.state === 'waiting') return 'Waiting';
  if (job.state === 'done') return job.note || 'Done';
  if (job.state === 'stopped') return 'Stopped';
  if (job.state === 'failed') return job.error;
  if (job.speed) return `${formatSize(job.speed)}/s${timeLeft(job.left)}`;
  return job.text;
}

function jobRow(job) {
  const warn = job.state === 'failed' || job.state === 'done' && job.note;
  const about = make('div', {}, make('b', {}, job.title),
    make('small', {className: warn ? 'warn' : ''}, jobText(job)));
  const bar = make('progress', {
    max: job.bytes || 1,
    value: job.state === 'done' ? job.bytes || 1 : job.done,
    hidden: !isActive(job),
  });
  let stop = make('span');
  if (isActive(job)) {
    const cancel = doing(async () => job.paths ? stopPreparing(job.id) : call('cancel', {id: job.id}));
    stop = make('button', {className: 'plain', onclick: cancel}, 'Stop');
  }
  return make('div', {className: 'job'}, about, bar, stop);
}

const clearJobs = doing(async () => {
  await call('clear');
  state.preparing = [];
  drawJobs([]);
});

let known = [];                         // the app's jobs, as they were last

// All jobs: the app's, and the page's own (preparing.js).
export function drawJobs(news = known) {
  known = news;
  const jobs = [...news, ...state.preparing];
  const list = $('#work .list');
  $('#work').hidden = !jobs.length;
  jobs.sort((a, b) => ORDER[a.state] - ORDER[b.state]);         // else in their order
  list.replaceChildren(...jobs.map(jobRow));
  if (jobs.length && !jobs.some(isActive)) {
    list.prepend(make('button', {className: 'plain', style: 'float:right', onclick: clearJobs}, 'Clear'));
  }
}

// The card has changed: reads it again, and finds the covers that were asked for with the new games.
async function takeOver(jobs) {
  await readCard(state.card.path);
  for (const job of jobs) {
    if (job.state !== 'done' || !state.wanted.delete(job.id)) continue;
    const game = state.card.games.find(g => g.discs.some(d => d.path === job.result));
    if (!game || game.cover || !game.serial) continue;
    try {
      await findCover(game.serial, [job.result]);
      game.cover = true;
    } catch {
      // the game is there without a cover: "Get missing covers" can try again
    }
  }
  state.version = Date.now();
  showCard();
  prepareNew(jobs);
}

// Games made just now, if that was asked for; those with several discs when all their discs are there.
function prepareNew(jobs) {
  const ready = jobs.filter(j => state.wantedReady.has(j.id) && j.state === 'done');
  const games = unprepared(state.card.games).filter(g => g.discs.some(d => ready.some(j => j.result === d.path)));
  const now = games.filter(g => !g.several || !jobs.some(isActive));
  ready.filter(j => !games.some(g => !now.includes(g) && g.discs.some(d => d.path === j.result)))
    .forEach(j => state.wantedReady.delete(j.id));
  prepareGames(now);
}

// Follows the jobs until none is waiting or running. Only one such loop at a time.
export async function watchJobs() {
  if (state.watching) return;
  state.watching = true;
  try {
    for (;;) {
      const {jobs} = await call('jobs');
      const news = noteChanges(jobs);
      const busy = jobs.some(isActive);
      drawJobs(jobs);
      if (news && state.card) await takeOver(jobs);
      if (!busy) break;
      await new Promise(done => setTimeout(done, 700));
    }
  } catch (e) {
    say(e.message);
  }
  state.watching = false;
}

export function initWork() {
  // The app ends when no page asks for some minutes.
  setInterval(() => {
    if (!state.watching) call('jobs').catch(() => { });
  }, 45000);
}
