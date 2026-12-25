// Runs heisenbox away from the page, so that the page stays alive. One message in, one job:
//   { module, files, job: 'compile' | 'test' | 'replay', ... }
// Messages out: { progress } while it works, then { compiled } or { story }, or { problem }.
import { run } from './wasi.js';

const MEMORY = ['--memory', '128'];
const CLEAR_LINE = '\r\x1b[K';
const decode = (chunks) => {
  const decoder = new TextDecoder();
  return chunks.map((chunk) => decoder.decode(chunk, { stream: true })).join('');
};

async function heisenbox(module, args, files) {
  const out = [], errorDecoder = new TextDecoder();
  let line = '', progress = false;
  const code = await run(module, args, files, (to, bytes) => {
    if (to === 1) return out.push(bytes);
    line += errorDecoder.decode(bytes, { stream: true });
    const cleared = line.lastIndexOf(CLEAR_LINE);
    if (cleared >= 0) {
      line = line.slice(cleared + CLEAR_LINE.length);
      progress = true;
    }
    if (progress && line) postMessage({ progress: line });
  });
  return { code, out, errors: line.trim() };
}

async function compile({ module, files, source }) {
  const box = { 'guest.img': files.guest, 'compiler.tar': files.compiler, 'main.c': new TextEncoder().encode(source) };
  const start = performance.now();
  const { code, out, errors } = await heisenbox(module, ['run', ...MEMORY, '--root', 'compiler.tar', '--add', 'main.c', '/cc/compile'], box);
  if (code) return { problem: out.length ? 'compiler' : 'heisenbox', text: decode(out).trim() || errors };
  const program = new Uint8Array(out.reduce((sum, chunk) => sum + chunk.length, 0));
  out.reduce((at, chunk) => (program.set(chunk, at), at + chunk.length), 0);
  return { compiled: program, seconds: (performance.now() - start) / 1000 };
}

async function test({ module, files, program, schedules }) {
  const box = { 'guest.img': files.guest, main: program };
  const start = performance.now();
  const args = ['test', ...MEMORY, '--json', '--schedules', String(schedules), '--save', 'main.world', 'main'];
  const { code, out, errors } = await heisenbox(module, args, box);
  if (code > 1) return { problem: 'heisenbox', text: errors };
  return { story: JSON.parse(decode(out)), world: box['main.world'], seconds: (performance.now() - start) / 1000 };
}

async function replay({ module, files, world }) {
  const start = performance.now();
  const { code, out, errors } = await heisenbox(module, ['replay', '--json', 'saved.world'], { 'guest.img': files.guest, 'saved.world': world });
  if (code > 1) return { problem: 'heisenbox', text: errors };
  return { story: JSON.parse(decode(out)), seconds: (performance.now() - start) / 1000 };
}

const jobs = { compile, test, replay };

onmessage = async ({ data }) => {
  try {
    postMessage(await jobs[data.job](data));
  } catch (error) {
    postMessage({ problem: 'browser', text: String(error?.message ?? error) });
  }
};
