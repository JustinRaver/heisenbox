// The few system calls of WASI that heisenbox needs, on files that are in memory.
// https://github.com/WebAssembly/WASI/blob/main/legacy/preview1/docs.md
const OK = 0, BAD_FILE = 8, INVALID = 28, NO_ENTRY = 44;
const CHARACTER_DEVICE = 2, DIRECTORY = 3, REGULAR_FILE = 4;
const CREATE = 1, TRUNCATE = 8;
const ALL_RIGHTS = ~0n, SEEK_AND_TELL = 0b100100n;
const ERRORS = 2, ROOT = 3;

class Exit extends Error {
  constructor(code) {
    super(`exit code ${code}`);
    this.code = code;
  }
}

// Runs the program with these arguments and files ({ name: Uint8Array }). `write` gets what it
// prints: (1 or 2, bytes). Returns the exit code. Files that it creates are added to `files`.
export async function run(module, args, files, write) {
  const names = ['heisenbox', ...args].map((text) => new TextEncoder().encode(`${text}\0`));
  const open = new Map([[ROOT, { directory: true }]]);
  let next = ROOT + 1, memory;

  const view = () => new DataView(memory.buffer);
  const bytes = (at, length) => new Uint8Array(memory.buffer, at, length);
  const text = (at, length) => new TextDecoder().decode(bytes(at, length)).replace(/^(\.?\/)+/, '');
  const pieces = (at, count) =>
    Array.from({ length: count }, (_, i) => bytes(view().getUint32(at + 8 * i, true), view().getUint32(at + 8 * i + 4, true)));

  function stat(at, type, size) {
    bytes(at, 64).fill(0);
    view().setUint8(at + 16, type);
    view().setBigUint64(at + 32, BigInt(size), true);
    return OK;
  }

  function read(file, into, at) {
    let done = 0;
    for (const piece of into) {
      const part = files[file.name].subarray(at + done, at + done + piece.length);
      piece.set(part);
      done += part.length;
    }
    return done;
  }

  function append(file, from) {
    const before = files[file.name], size = from.reduce((sum, piece) => sum + piece.length, 0);
    const after = new Uint8Array(Math.max(before.length, file.at + size));
    after.set(before);
    for (const piece of from) {
      after.set(piece, file.at);
      file.at += piece.length;
    }
    files[file.name] = after;
    return size;
  }

  const calls = {
    args_sizes_get(count, size) {
      view().setUint32(count, names.length, true);
      view().setUint32(size, names.reduce((sum, name) => sum + name.length, 0), true);
      return OK;
    },
    args_get(list, at) {
      for (const [i, name] of names.entries()) {
        view().setUint32(list + 4 * i, at, true);
        bytes(at, name.length).set(name);
        at += name.length;
      }
      return OK;
    },
    environ_sizes_get(count, size) {
      view().setUint32(count, 0, true);
      view().setUint32(size, 0, true);
      return OK;
    },
    environ_get: () => OK,
    clock_time_get(clock, precision, at) {
      view().setBigUint64(at, BigInt(Math.round(performance.now() * 1e6)), true);
      return OK;
    },
    fd_prestat_get(fd, at) {
      if (fd !== ROOT) return BAD_FILE;
      view().setUint32(at, 0, true);
      view().setUint32(at + 4, 1, true);
      return OK;
    },
    fd_prestat_dir_name(fd, at) {
      bytes(at, 1)[0] = '/'.charCodeAt(0);
      return OK;
    },
    fd_fdstat_get(fd, at) {
      const file = open.get(fd);
      if (!file && fd > 2) return BAD_FILE;
      bytes(at, 24).fill(0);
      view().setUint8(at, !file ? CHARACTER_DEVICE : file.directory ? DIRECTORY : REGULAR_FILE);
      // Without these two rights it is a terminal for the C library, and heisenbox shows its progress there.
      view().setBigUint64(at + 8, fd === ERRORS ? ALL_RIGHTS & ~SEEK_AND_TELL : ALL_RIGHTS, true);
      view().setBigUint64(at + 16, ALL_RIGHTS, true);
      return OK;
    },
    fd_fdstat_set_flags: () => OK,
    fd_filestat_get(fd, at) {
      const file = open.get(fd);
      if (!file) return BAD_FILE;
      return file.directory ? stat(at, DIRECTORY, 0) : stat(at, REGULAR_FILE, files[file.name].length);
    },
    path_filestat_get(fd, flags, path, length, at) {
      const name = text(path, length);
      if (!name || name === '.') return stat(at, DIRECTORY, 0);
      return files[name] ? stat(at, REGULAR_FILE, files[name].length) : NO_ENTRY;
    },
    path_open(fd, flags, path, length, how, rights, inheriting, fdflags, at) {
      const name = text(path, length);
      if (!files[name] && !(how & CREATE)) return NO_ENTRY;
      if (!files[name] || how & TRUNCATE) files[name] = new Uint8Array(0);
      open.set(next, { name, at: 0 });
      view().setUint32(at, next++, true);
      return OK;
    },
    path_readlink: () => INVALID,
    fd_readdir: () => BAD_FILE,
    fd_close: (fd) => (open.delete(fd) ? OK : BAD_FILE),
    fd_seek(fd, offset, from, at) {
      const file = open.get(fd);
      if (!file) return BAD_FILE;
      file.at = Number(offset) + [0, file.at, files[file.name].length][from];
      view().setBigUint64(at, BigInt(file.at), true);
      return OK;
    },
    fd_read(fd, list, count, at) {
      const file = open.get(fd);
      if (!file) return BAD_FILE;
      const size = read(file, pieces(list, count), file.at);
      file.at += size;
      view().setUint32(at, size, true);
      return OK;
    },
    fd_pread(fd, list, count, offset, at) {
      const file = open.get(fd);
      if (!file) return BAD_FILE;
      view().setUint32(at, read(file, pieces(list, count), Number(offset)), true);
      return OK;
    },
    fd_write(fd, list, count, at) {
      const from = pieces(list, count), file = open.get(fd);
      if (!file && fd > 2) return BAD_FILE;
      if (!file) for (const piece of from) if (piece.length) write(fd, piece.slice());
      view().setUint32(at, file ? append(file, from) : from.reduce((sum, piece) => sum + piece.length, 0), true);
      return OK;
    },
    proc_exit(code) {
      throw new Exit(code);
    },
  };

  const { exports } = await WebAssembly.instantiate(module, { wasi_snapshot_preview1: calls });
  memory = exports.memory;
  try {
    exports._start();
    return 0;
  } catch (error) {
    if (error instanceof Exit) return error.code;
    throw error;
  }
}
