// Usage: node tests/web_test.mjs [EXAMPLE...]
//
// Does with every example what the page does, once with web/heisenbox.wasm and once with the program
// for the command line. Both have to find the same failure, down to the last byte of the saved file.
import { execFileSync } from 'node:child_process';
import { copyFile, mkdtemp, readFile, readdir, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { run } from '../web/wasi.js';

const root = fileURLToPath(new URL('..', import.meta.url));
const read = async (path) => new Uint8Array(await readFile(path));
const guest = await read(join(root, 'build/guest.img'));
const compiler = join(root, 'web/compiler/compiler.tar');
const module = await WebAssembly.compile(await readFile(join(root, 'web/heisenbox.wasm')));
const MEMORY = ['--memory', '128'];
const COMPILE = ['run', ...MEMORY, '--root', 'compiler.tar', '--add', 'main.c', '/cc/compile'];
const TEST = ['test', ...MEMORY, '--json', '--schedules', '2000', '--save', 'main.world', 'main'];

async function inBrowser(source) {
  const started = performance.now(), program = [];
  const files = { 'guest.img': guest, 'compiler.tar': await read(compiler), 'main.c': source };
  await run(module, COMPILE, files, (to, bytes) => to === 1 && program.push(bytes));
  const box = { 'guest.img': guest, main: new Uint8Array(Buffer.concat(program)) }, story = [];
  await run(module, TEST, box, (to, bytes) => to === 1 && story.push(bytes));
  return { program: box.main, story: JSON.parse(Buffer.concat(story)), world: box['main.world'], ms: performance.now() - started };
}

async function onCommandLine(source, program, folder) {
  const heisenbox = join(root, 'heisenbox'), options = { cwd: folder, stdio: ['ignore', 'pipe', 'pipe'], maxBuffer: 1 << 28 };
  await copyFile(source, join(folder, 'main.c'));
  await copyFile(compiler, join(folder, 'compiler.tar'));
  const compiled = execFileSync(heisenbox, COMPILE, options);
  await writeFile(join(folder, 'main'), program, { mode: 0o755 });
  let out;
  try {
    out = execFileSync(heisenbox, TEST, options);
  } catch (error) {
    if (error.status !== 1) throw error;
    out = error.stdout;
  }
  return { program: compiled, story: JSON.parse(out), world: await read(join(folder, 'main.world')) };
}

const names = process.argv.length > 2 ? process.argv.slice(2) : (await readdir(join(root, 'web/examples'))).map((file) => file.replace('.c', ''));
let failed = 0;
for (const name of names.sort()) {
  const source = join(root, 'web/examples', `${name}.c`), folder = await mkdtemp(join(tmpdir(), 'heisenbox-'));
  try {
    const page = await inBrowser(await read(source));
    const native = await onCommandLine(source, page.program, folder);
    const different = [
      !Buffer.from(page.program).equals(native.program) && 'the compiled program',
      !page.story.found && 'the page finds nothing;',
      JSON.stringify(page.story.failure) !== JSON.stringify(native.story.failure) && 'the story',
      !Buffer.from(page.world).equals(Buffer.from(native.world)) && 'the saved failure',
    ].filter(Boolean);
    if (different.length) failed++;
    const { schedule, switches, failure } = page.story;
    console.log(`${different.length ? 'FAILED' : 'ok    '} ${name}: schedule ${schedule}, ${switches} decision${switches === 1 ? "" : "s"}, ${failure?.outcome}, ${(page.ms / 1000).toFixed(1)} s ${different.join(', ')}`);
  } finally {
    await rm(folder, { recursive: true });
  }
}
console.log(`web: ${names.length} examples, ${failed} differ from the command line`);
process.exitCode = failed ? 1 : 0;
