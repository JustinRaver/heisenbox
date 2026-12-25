// Shows a story: one lane for each thread, time runs downwards. The sentences come from
// heisenbox itself.
export function element(tag, attributes = {}, ...children) {
  const node = document.createElement(tag);
  for (const [name, value] of Object.entries(attributes)) {
    if (name === 'class') node.className = value;
    else if (name.startsWith('on')) node.addEventListener(name.slice(2), value);
    else if (value === true) node.setAttribute(name, '');
    else if (value !== false && value != null) node.setAttribute(name, value);
  }
  node.append(...children.flat().filter((child) => child != null && child !== false));
  return node;
}

const lineOf = (place) => Number(place?.match(/^main\.c:(\d+)/)?.[1]) || 0;
const ownPlace = (thread) => (/:\d/.test(thread.place) ? thread.place : undefined);  // not a function deep inside of a library
const titleOf = (thread) => (thread.name ? `thread ${thread.thread} (${thread.name})` : `thread ${thread.thread}`);
const capital = (text) => text[0].toUpperCase() + text.slice(1);

// The threads that do something come first. The others only have an end.
function lanesOf(failure) {
  const acting = [...new Set(failure.steps.map((step) => step.thread))];
  const ending = failure.threads.filter((thread) => thread.text && !acting.includes(thread.thread)).map((thread) => thread.thread);
  return acting.length ? { lanes: acting, others: ending } : { lanes: ending, others: [] };
}

// Threads of the run that passes may be missing in the one that fails.
const byThread = (number) => (number ? `by thread ${number}` : 'by a thread that does not exist here,');

function describe(step) {
  const { expected, passing_run_goes_on: other } = step;
  return [
    element('span', { class: 'what' }, step.text),
    step.place && element('span', { class: 'place' }, step.place),
    expected && element('span', { class: 'expected' }, expected.text),
    expected?.block && element('span', { class: 'place' }, `allocated ${byThread(expected.block.allocated_by)} at ${expected.block.place}`),
    expected?.place && element('span', { class: 'place' }, `written ${byThread(expected.written_by)} at ${expected.place}`),
    other && element('span', { class: 'expected' }, `a run that passes goes on with line ${other.line} here`),
  ];
}

// `onSelect` gets the lines at which the threads of the lanes stand at a step, for the editor.
export function showStory(failure, onSelect) {
  const { lanes, others } = lanesOf(failure);
  const byNumber = new Map(failure.threads.map((thread) => [thread.thread, thread]));
  const endings = lanes.filter((number) => byNumber.get(number).text).map((number) => ({ ...byNumber.get(number), place: ownPlace(byNumber.get(number)), step: 'end' }));
  const steps = [...failure.steps, ...endings];
  const paused = new Set();
  const buttons = [];

  function select(index) {
    const last = new Map();
    for (const step of steps.slice(0, index + 1)) if (lineOf(step.place)) last.set(step.thread, lineOf(step.place));
    const acting = steps[index].thread;
    for (const [i, button] of buttons.entries()) button.setAttribute('aria-pressed', i === index);
    onSelect(
      [...last]
        .map(([thread, line]) => ({ line, lane: lanes.indexOf(thread) + 1, current: thread === acting }))
        .sort((a, b) => a.current - b.current),
    );
  }

  const rows = steps.map((step, index) => {
    const lane = lanes.indexOf(step.thread) + 1;
    if (step.step === 'continue') paused.delete(step.thread);
    const lives = lanes.map((thread, i) =>
      element('i', { class: thread === step.thread ? 'life runs' : paused.has(thread) ? 'life paused' : 'life', style: `grid-column:${i + 1};--thread:var(--thread-${i + 1})` }),
    );
    if (step.step === 'stop') paused.add(step.thread);
    const button = element(
      'button',
      { type: 'button', class: `step ${step.step}`, style: `grid-column:${lane};--thread:var(--thread-${lane})`, 'aria-pressed': 'false', onclick: () => select(index), onfocus: () => select(index), onmouseenter: () => select(index) },
      element('span', { class: 'who' }, titleOf(byNumber.get(step.thread))),
      describe(step),
    );
    buttons.push(button);
    return element('li', { class: 'row' }, lives, button);
  });

  const move = (event) => {
    const by = { ArrowDown: 1, ArrowUp: -1 }[event.key], at = buttons.indexOf(document.activeElement);
    if (!by || at < 0 || !buttons[at + by]) return;
    event.preventDefault();
    buttons[at + by].focus();
  };

  const story = element(
    'div',
    { class: 'story', style: `--lanes:${lanes.length}` },
    element('div', { class: 'row heads', 'aria-hidden': 'true' }, lanes.map((number, i) => element('span', { class: 'head', style: `--thread:var(--thread-${i + 1})` }, titleOf(byNumber.get(number))))),
    element('ol', { onkeydown: move }, rows),
  );
  const facts = [
    ...others.map((number) => byNumber.get(number)).map((thread) => `${capital(titleOf(thread))} ${thread.text}${ownPlace(thread) ? `, ${ownPlace(thread)}` : ''}.`),
    ...failure.blocks.map(
      (block) =>
        `Block ${block.name}: ${block.size} bytes, allocated by thread ${block.allocated_by} at ${block.place}` +
        (block.freed_by ? `, freed by thread ${block.freed_by} at ${block.freed_place}.` : '.'),
    ),
  ];
  if (steps.length) select(Math.max(0, steps.findIndex((step) => step.after_free || step.expected || step.step === 'stop')));
  return [
    steps.length > 0 && story,
    facts.length > 0 && element('ul', { class: 'facts' }, facts.map((fact) => element('li', {}, fact))),
    failure.output && element('div', { class: 'output' }, element('h3', {}, 'What the program printed'), element('pre', {}, failure.output.trimEnd())),
  ];
}
