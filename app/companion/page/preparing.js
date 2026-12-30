// Preparing games for the console: a queue that the page works off, with the patcher in a worker (prepare/).
import {$, call, doing, plural, token} from './dom.js';
import {state} from './state.js';
import {readCard} from './card.js';
import {drawJobs} from './work.js';

let worker;
let count = 0;                          // for the ids; the app's jobs have numbers
let working = false;

// Games that could be prepared, and are not.
export function unprepared(games) {
  const about = state.card && state.card.preparing;
  if (!about || about.why) return [];
  return games.filter(g => g.runs && !g.error && !g.old && (!g.several || g.playlist) && !state.refused.has(g.discs[0].path) &&
    g.builds.some(b => b !== about.build));
}

// Asks for these games; they are done one after the other.
export function prepareGames(games) {
  for (const game of games) {
    const paths = game.discs.map(d => d.path);
    if (state.preparing.some(j => j.paths[0] === paths[0] && ['waiting', 'running'].includes(j.state))) continue;
    state.preparing.push({id: 'p' + ++count, title: 'Preparing ' + game.title, state: 'waiting', paths, text: '', error: '', note: '', done: 0, bytes: 1, speed: 0});
  }
  drawJobs();
  workOff();
}

async function workOff() {
  if (working) return;
  working = true;
  let done = 0;
  for (let job; (job = state.preparing.find(j => j.state === 'waiting'));) {
    job.state = 'running';
    drawJobs();
    try {
      await prepareOne(job);
      if (job.state === 'running') job.state = 'done';
      done += job.state === 'done';
    } catch (e) {
      job.state = 'failed';
      job.error = e.message;
      state.refused.add(job.paths[0]);
    }
    drawJobs();
  }
  working = false;
  if (done && state.card) await readCard(state.card.path).catch(() => { });
}

async function prepareOne(job) {
  const {discs, patcher} = await call('describe', {paths: job.paths});
  const {why, changed} = await run(job, {token, discs, patcher, profile: state.card.preparing.console});
  if (why) throw new Error('The console will say: ' + why);
  if (job.state !== 'running') return;
  for (const {path, blobs} of changed) {
    if (blobs.length) await call('prepared', {path, blobs: Object.fromEntries(blobs.map(([tag, data]) => [tag, base64(data)]))});
  }
}

// One run of the patcher; its steps are the text of the job.
function run(job, order) {
  worker ??= new Worker('prepare/worker.js', {type: 'module'});
  return new Promise((resolve, reject) => {
    const end = action => value => {
      job.stopRun = null;
      action(value);
    };
    worker.onerror = e => end(reject)(new Error(e.message || 'The patcher does not start in this browser'));
    worker.onmessage = ({data}) => {
      if (data.error) return end(reject)(new Error(data.error));
      if (!data.text) return end(resolve)(data);
      job.text = data.text;
      drawJobs();
    };
    job.stopRun = () => {
      worker.terminate();
      worker = null;
      end(resolve)({why: '', changed: []});
    };
    worker.postMessage(order);
  });
}

export function stopPreparing(id) {
  const job = state.preparing.find(j => j.id === id);
  job.state = 'stopped';
  if (job.stopRun) job.stopRun();
  drawJobs();
}

function base64(bytes) {
  let text = '';
  for (let at = 0; at < bytes.length; at += 0x8000) text += String.fromCharCode(...bytes.subarray(at, at + 0x8000));
  return btoa(text);
}

// The button on the Games page, and the box beside "Make images".
export function showPreparing(games) {
  const some = unprepared(games), button = $('#prepare'), about = state.card && state.card.preparing;
  button.hidden = !some.length;
  button.textContent = `Prepare ${plural(some.length, 'game')} for your console`;
  const box = $('#ready');
  box.disabled = !about || !!about.why;
  box.parentElement.title = about ? about.why : '';
}

export function initPreparing() {
  $('#prepare').onclick = doing(() => prepareGames(unprepared(state.card.games)));
}
