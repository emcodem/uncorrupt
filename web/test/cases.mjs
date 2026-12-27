// Puts files through the page and keeps what a person would get: node web/test/cases.mjs JOBS [--site DIR] [-j N]
// Started by tests/run.py --on web, which makes the files and judges the results. JOBS: [{name, file, options, out}] as JSON, options
// as for the command line. Prints a line of JSON for every file, and for everything the browser complained about.
import { copyFileSync, mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { basename, join, resolve } from 'node:path';
import { launch } from './browser.mjs';

const args = process.argv.slice(2), take = name => { const i = args.indexOf(name); return i < 0 ? undefined : args.splice(i, 2)[1]; };
const site = take('--site'), many = Number(take('-j') ?? 4), jobs = JSON.parse(readFileSync(args[0], 'utf8'));
const say = line => console.log(JSON.stringify(line));
const { temp, tab, problems, close } = await launch({ site: site && resolve(site) });

// What the options of the command line are called on the page
async function set(t, options) {
  const fields = {}, sets = [];
  let container, reference;
  for (let i = 0; i < options.length; i++) {
    const name = options[i].slice(2), value = () => options[++i];
    if (name === 'video-only') fields.want = 'videoOnly';
    else if (name === 'sound-only') fields.want = 'soundOnly';
    else if (name === 'set') sets.push(value());
    else if (name === 'width') fields.size = value() + 'x';
    else if (name === 'height') fields.size += value();
    else if (name === 'container') container = value();
    else if (name === 'reference') reference = value();
    else if (['fps', 'tracks', 'channels', 'rate'].includes(name)) fields[name] = value();
    else throw Error('the page has no ' + options[i]);
  }
  if (sets.length) fields.set = sets.join(', ');
  await t.js(`for (const [k, v] of Object.entries(${JSON.stringify(fields)})) document.getElementById(k).value = v`);
  if (reference) await t.give(reference, '#reference');
  return container;
}

async function work({ name, file, options, out }) {
  const dir = join(temp, name), began = Date.now();
  mkdirSync(dir);
  mkdirSync(out, { recursive: true });
  const t = await tab(dir), container = await set(t, options);
  await t.give(file, '#file', 'mkv', container);
  await t.done();
  const seconds = (Date.now() - began) / 1000, report = await t.report();
  for (const f of (report.outputs ?? []).map(f => basename(f))) copyFileSync(await t.save(f), join(out, f));
  writeFileSync(join(out, 'report.json'), JSON.stringify(report));
  await t.close();
  say({ name, seconds });
}

try {
  await Promise.all(Array.from({ length: many }, async () => {
    for (let job; (job = jobs.shift());) try { await work(job); } catch (e) { say({ problem: `${job.name}: ${e.message}` }); }
  }));
  for (const problem of problems) say({ problem });
} finally { await close(); }
