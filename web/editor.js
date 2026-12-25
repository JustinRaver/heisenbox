// A small editor for C: a plain text field, with colours, line numbers and marks behind it.
const TOKENS = new RegExp(
  [
    '(?<comment>\\/\\/[^\\n]*|\\/\\*[\\s\\S]*?(?:\\*\\/|$))',
    '(?<string>"(?:\\\\.|[^"\\\\\\n])*"?|\'(?:\\\\.|[^\'\\\\\\n])*\'?|<[a-z_]+(?:\\/[a-z_]+)*\\.h>)',
    '(?<directive>^[ \\t]*#[ \\t]*[a-z]+)',
    '(?<number>\\b\\d[\\w.]*)',
    '(?<keyword>\\b(?:auto|break|case|char|const|continue|default|do|double|else|enum|extern|float|for|goto|if|inline|int|long|register|restrict|return|short|signed|sizeof|static|struct|switch|typedef|union|unsigned|void|volatile|while|_Atomic|_Bool|bool)\\b)',
  ].join('|'),
  'gm',
);

function paint(code) {
  const parts = [];
  let at = 0;
  for (const match of code.matchAll(TOKENS)) {
    const kind = Object.keys(match.groups).find((name) => match.groups[name] !== undefined);
    const span = document.createElement('span');
    span.className = kind;
    span.textContent = match[0];
    parts.push(code.slice(at, match.index), span);
    at = match.index + match[0].length;
  }
  parts.push(code.slice(at), '\n');
  return parts;
}

export function createEditor(root, onChange) {
  const field = root.querySelector('textarea');
  const back = root.querySelector('.paint'), numbers = root.querySelector('.numbers'), scroll = root.querySelector('.scroll');
  let marks = new Map();

  function draw() {
    const lines = field.value.split('\n').length;
    back.replaceChildren(...paint(field.value));
    numbers.replaceChildren(
      ...Array.from({ length: lines }, (_, i) => {
        const line = document.createElement('span');
        const mark = marks.get(i + 1);
        line.textContent = i + 1;
        if (mark) line.className = mark.current ? 'mark current' : 'mark', line.style.setProperty('--thread', `var(--thread-${mark.lane})`);
        return line;
      }),
    );
  }

  field.addEventListener('input', () => {
    marks = new Map();
    draw();
    onChange();
  });
  field.addEventListener('keydown', (event) => {
    // Tab indents. After Escape it moves the focus, as everywhere else.
    if (event.key === 'Escape') field.dataset.leaving = 'yes';
    else if (event.key !== 'Tab') delete field.dataset.leaving;
    if (event.key !== 'Tab' || event.shiftKey || event.ctrlKey || field.dataset.leaving) return;
    event.preventDefault();
    field.setRangeText('  ', field.selectionStart, field.selectionEnd, 'end');
    field.dispatchEvent(new Event('input'));
  });

  return {
    get code() {
      return field.value;
    },
    set code(text) {
      field.value = text;
      marks = new Map();
      draw();
      scroll.scrollTo(0, 0);
    },
    // Marks lines in the colour of a thread: [{ line, lane, current }]. Shows the current one.
    mark(list) {
      marks = new Map(list.map((mark) => [mark.line, mark]));
      draw();
      const line = numbers.querySelector('.current');
      if (!line) return;
      const box = scroll.getBoundingClientRect(), at = line.getBoundingClientRect();
      if (at.top < box.top || at.bottom > box.bottom) scroll.scrollBy({ top: at.top - box.top - box.height / 3, behavior: 'auto' });
    },
  };
}
