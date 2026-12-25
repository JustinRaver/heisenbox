import { createEditor } from './editor.js';
import { element, showStory } from './story.js';

// How often each program fails when it simply runs: measured with bench/often.c on a Mac.
const EXAMPLES = [
  { file: 'cache.c', name: 'A cache behind a lock', runs: 100000, fails: 0 },
  { file: 'stack.c', name: 'A stack without locks', runs: 100000, fails: 1 },
  { file: 'transfer.c', name: 'Two bank transfers', runs: 100000, fails: 0 },
  { file: 'queue.c', name: 'A queue with a condition', runs: 100000, fails: 151 },
  { file: 'answer.c', name: 'A question with a timeout', runs: 100000, fails: 0 },
  { file: 'once.c', name: 'Two processes, one file', runs: 100000, fails: 1169 },
];
const SCHEDULES = 2000, MORE = 20000;
const OWN = 'own';

const $ = (selector) => document.querySelector(selector);
const result = $('#result'), button = $('#run'), select = $('#example'), claim = $('#claim'), bench = $('.bench'), status = $('#status');
const editor = createEditor($('.editor'), () => chosen !== OWN && choose(OWN));
let chosen, worker;

// ---- what the worker needs ----

async function unpacked(name) {
  const response = await fetch(name);
  if (!response.ok) throw new Error(`${name}: ${response.status}`);
  return new Uint8Array(await new Response(response.body.pipeThrough(new DecompressionStream('gzip'))).arrayBuffer());
}

let loading;
function load() {
  loading ??= Promise.all([
    fetch('heisenbox.wasm').then(async (response) => WebAssembly.compile(await response.arrayBuffer())),
    unpacked('guest.img.gz'),
    unpacked('compiler.tar.gz'),
  ]).then(([module, guest, compiler]) => ({ module, files: { guest, compiler } }));
  loading.catch(() => (loading = undefined));
  return loading;
}

function ask(message, onProgress) {
  return new Promise((resolve) => {
    worker ??= new Worker(new URL('worker.js', import.meta.url), { type: 'module' });
    worker.onmessage = ({ data }) => (data.progress ? onProgress(data.progress) : resolve(data));
    worker.onerror = (event) => resolve({ problem: 'browser', text: event.message ?? 'the worker does not start' });
    worker.postMessage(message);
  });
}

// ---- the stages of a search ----

const STAGES = {
  load: ['Load the box', 'an emulated computer with Linux, about 4 MB'],
  compile: ['Compile main.c', 'with TinyCC, inside the box'],
  search: ['Try schedules', 'and learn from each one where the threads meet'],
  shorten: ['Shorten the one that fails', 'until every decision in it is needed'],
};

function showStages(now, detail) {
  const names = Object.keys(STAGES), at = names.indexOf(now);
  result.replaceChildren(
    element('ol', { class: now ? 'stages busy' : 'stages' },
      names.map((name, i) => {
        const [title, text] = STAGES[name];
        return element('li', { class: i < at ? 'done' : i === at ? 'now' : '' }, element('b', {}, title), ' ', i === at && detail ? detail : text);
      })),
  );
}

const seconds = (value) => `${value.toFixed(1)} s`;
const count = (value) => value.toLocaleString('en');

// ---- results ----

function headline(title, ...text) {
  status.textContent = `${title}. ${text.join(' ')}`;
  return element('div', { class: 'verdict' }, element('h2', {}, title), element('p', {}, ...text));
}

function show(...parts) {
  result.replaceChildren(...parts.filter(Boolean));
  if (result.getBoundingClientRect().top > innerHeight * 0.6) result.scrollIntoView({ block: 'start', behavior: 'smooth' });
}

function saved(world) {
  const link = element('a', { class: 'button', download: 'main.world', href: URL.createObjectURL(new Blob([world])) }, `Save main.world (${count(Math.round(world.length / 1024))} KB)`);
  return element('p', { class: 'actions' }, link, element('span', {}, 'It fails in the same way in ', element('code', {}, 'heisenbox replay main.world'), '.'));
}

const mark = (lines) => editor.mark(lines);
const capital = (text) => text[0].toUpperCase() + text.slice(1);

function showFailure({ story, world, seconds: took }) {
  const { failure, schedule, switches } = story;
  const found = !world
    ? 'This is what the saved schedule does, step by step.'
    : schedule === 0
      ? 'It fails without any forced switch, whenever each thread keeps the processor until it has to wait.'
      : `Schedule ${count(schedule)} did it. All ${count(story.schedules)} runs took ${seconds(took)}. ${switches === 1 ? 'One decision is' : `${switches} decisions are`} enough to make it happen every time.`;
  show(headline(capital(failure.outcome), found), ...showStory(failure, mark), world && saved(world));
}

function showNothing({ story, seconds: took }, schedules) {
  const all = story.single_switches_tried === story.single_switches;
  const tried = `There are ${count(story.points)} places where the threads can meet. ${all ? 'Every' : `${count(story.single_switches_tried)} of all ${count(story.single_switches)}`} single forced ${all ? 'switch' : 'switches'} at these places ${all ? 'was' : 'were'} tried, and many combinations. This is no proof that the program is correct.`;
  show(
    headline(`No failure in ${count(story.schedules)} schedules`, tried),
    element('p', { class: 'actions' }, schedules < MORE && element('button', { type: 'button', onclick: () => find(MORE) }, `Try ${count(MORE)} schedules`), element('span', {}, `This took ${seconds(took)}.`)),
  );
}

function showProblem({ problem, text }) {
  const titles = { compiler: 'The compiler does not accept this', heisenbox: 'The box could not do it', browser: 'This browser could not do it', network: 'The box could not be loaded' };
  const line = Number((text.match(/^main\.c:(\d+): error/m) ?? text.match(/^main\.c:(\d+):/m))?.[1]);
  if (line) mark([{ line, lane: 1, current: true }]);
  show(headline(titles[problem]), element('pre', { class: 'message' }, text));
}

// ---- actions ----

function setBusy(busy) {
  button.textContent = busy ? 'Stop' : 'Find the failure';
  button.classList.toggle('primary', !busy);
  document.body.classList.toggle('busy', busy);
}

function stop() {
  worker?.terminate();
  worker = undefined;
  setBusy(false);
  showStages();
}

async function work(job) {
  setBusy(true);
  mark([]);
  showStages('load');
  try {
    await job(await load());
  } catch (error) {
    showProblem({ problem: 'network', text: String(error.message ?? error) });
  }
  setBusy(false);
}

function find(schedules = SCHEDULES) {
  bench.classList.remove('alone');
  return work(async (box) => {
    showStages('compile');
    const made = await ask({ ...box, job: 'compile', source: editor.code });
    if (made.problem) return showProblem(made);
    showStages('search', 'the first one, in the plain order');
    const found = await ask({ ...box, job: 'test', program: made.compiled, schedules }, (progress) => {
      const failing = progress.match(/^schedule (\d+) fails/);
      const tried = progress.match(/^(\d+) schedules/);
      if (failing) showStages('shorten', `schedule ${count(Number(failing[1]))}, until every decision in it is needed`);
      else if (tried) showStages('search', `${count(Number(tried[1]))} of ${count(schedules)}`);
    });
    if (found.problem) showProblem(found);
    else if (found.story.found) showFailure(found);
    else showNothing(found, schedules);
  });
}

function open(file) {
  bench.classList.add('alone');
  claim.textContent = `What happens in ${file.name}`;
  return work(async (box) => {
    showStages('search', `replaying ${file.name}`);
    const replayed = await ask({ ...box, job: 'replay', world: new Uint8Array(await file.arrayBuffer()) }, () => {});
    if (replayed.problem) showProblem(replayed);
    else showFailure(replayed);
  });
}

function sayHowOften({ runs, fails }) {
  if (!fails) return `This program did not fail once in ${count(runs)} runs. It has a bug.`;
  return `This program fails ${fails === 1 ? 'once' : `${count(fails)} times`} in ${count(runs)} runs.`;
}

async function choose(file) {
  chosen = file;
  select.value = file;
  $('.editor').classList.toggle('own', file === OWN);
  bench.classList.remove('alone');
  const example = EXAMPLES.find((one) => one.file === file);
  claim.textContent = example ? sayHowOften(example) : 'How can your program fail?';
  if (!example) return;
  if (worker && document.body.classList.contains('busy')) stop();
  editor.code = await (await fetch(`examples/${file}`)).text();
  history.replaceState(null, '', file === EXAMPLES[0].file ? location.pathname : `#${file.replace('.c', '')}`);
  showStages();
}

select.replaceChildren(
  ...EXAMPLES.map(({ file, name }) => element('option', { value: file }, name)),
  element('option', { value: OWN }, 'Your own'),
);
select.addEventListener('change', () => choose(select.value));
button.addEventListener('click', () => (document.body.classList.contains('busy') ? stop() : find()));
$('#world').addEventListener('change', (event) => event.target.files[0] && open(event.target.files[0]));

addEventListener('dragover', (event) => {
  event.preventDefault();
  document.body.classList.add('dropping');
});
addEventListener('dragleave', (event) => event.relatedTarget || document.body.classList.remove('dropping'));
addEventListener('drop', (event) => {
  event.preventDefault();
  document.body.classList.remove('dropping');
  if (event.dataTransfer.files[0]) open(event.dataTransfer.files[0]);
});

await choose(EXAMPLES.find(({ file }) => `#${file}` === `${location.hash}.c`)?.file ?? EXAMPLES[0].file);
if (!navigator.connection?.saveData) load().catch(() => {});
