// The recordings and broken files of tests/run.py, for the tests that work a page or a window.
import { execFileSync } from 'node:child_process';
import { copyFileSync, existsSync, mkdirSync, readdirSync } from 'node:fs';
import { join, resolve } from 'node:path';

const root = resolve(import.meta.dirname, '../..'), suite = join(root, 'out/suite');
const python = process.env.PYTHON ?? join(root, process.platform === 'win32' ? '.venv/Scripts/python.exe' : '.venv/bin/python');

// Makes those that are missing. The names are those of tests/suite/cases.py.
export function prepare(...names) { execFileSync(python, [join(root, 'tests/run.py'), '--make', ...names], { stdio: ['ignore', 'ignore', 'inherit'] }); }

// The broken file of a case, under a name that does not tell what kind of file is wanted
export function broken(name) {
  const from = join(suite, 'cases', name), to = join(suite, 'bin', name + '.bin');
  mkdirSync(join(suite, 'bin'), { recursive: true });
  copyFileSync(join(from, readdirSync(from).find(f => f.startsWith('broken.'))), to);
  return to;
}

// A healthy recording, by its name in tests/suite/sources.py
export function healthy(name) {
  const dir = join(suite, 'sources'), file = readdirSync(dir).find(f => f.startsWith(name + '-') && /-[0-9a-f]{8}\.\w+$/.test(f));
  if (!file || !existsSync(join(dir, file))) throw Error('no recording ' + name);
  return join(dir, file);
}
