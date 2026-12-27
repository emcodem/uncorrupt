// Tests core/web: reading File objects of any size in pieces, writing to private storage and to memory. See run.mjs.
import createProbe from '/code/probe.mjs';
const ask = new URLSearchParams(location.search), GB = 2 ** 30;
let failed = 0;
const log = t => postMessage({ log: t });
const check = (name, ok, note = '') => { failed += !ok; log(`${ok ? 'ok  ' : 'FAIL'} ${name}${note && ': ' + note}`); };
const fnv = b => { let h = 2166136261; for (const x of b) h = Math.imul(h ^ x, 16777619); return h >>> 0; };
const part = async (f, a, b) => new Uint8Array(await f.slice(a, b).arrayBuffer());
const timed = f => { const t = performance.now(), r = f(); return [r, performance.now() - t]; };

async function tests([small, big]) {
  const m = await createProbe({ print: t => log('     ' + t), printErr: t => log('     stderr: ' + t) }), files = m.browserFiles;
  const call = (name, types, args) => m.ccall(name, 'number', types, args);
  const sum = (id, a, b, piece) => call('probe_sum', ['number', 'number', 'number', 'number'], [id, a, b, piece]) >>> 0;
  const write = (path, size, piece) => call('probe_write', ['string', 'number', 'number'], [path, size, piece]);
  const recover = (id, path) => call('probe_recover', ['number', 'string'], [id, path]);
  const pattern = at => call('probe_pattern', ['number'], [at]);

  // ---- input ----
  const id = files.add(small), whole = fnv(await part(small));
  for (const piece of [1, 61, 4099, 262144, 1 << 20, 1 << 24]) check(`read in pieces of ${piece}`, sum(id, 0, small.size, piece) === whole);
  check('no such file is an error', call('probe_read_all', ['number', 'number'], [999, 1000]) === 0);
  if (big) {
    const b = files.add(big);
    for (const [from, to] of [[0, 5000], [4 * GB - 3000, 4 * GB + 3000], [big.size - 5000, big.size], [Math.floor(big.size / 2) - 1, Math.floor(big.size / 2) + 700001]])
      check(`bytes ${from} to ${to}`, sum(b, from, to, 4099) === fnv(await part(big, from, to)));
    for (const piece of [1 << 18, 1 << 20, 1 << 22, 1 << 24]) {
      const [n, ms] = timed(() => call('probe_read_all', ['number', 'number'], [b, piece]));
      check(`read all ${(big.size / GB).toFixed(2)} GiB in pieces of ${piece >> 10} KiB`, n === big.size, `${(n / 1e6 / ms).toFixed(2)} GB/s`);
    }
  }

  // ---- output ----
  const places = ask.has('memory') ? 0 : await files.prepare(3);
  log(`     ${places} places in private storage`);
  if (!ask.has('memory')) check('private storage opened', places === 3);
  check('recover to mkv', recover(id, '/out/a.mkv') === 0);
  check('recover to mp4', recover(id, '/out/b.mp4') === 0);
  if (big) check('the same from the big file', recover(id + 1, '/out/c.mkv') === 0);
  else check('the same again', recover(id, '/out/c.mkv') === 0);
  const size = big && !ask.has('memory') ? 4.5 * GB + 12345 : 50e6 + 12345;
  let out = await files.finish();
  check('files', out.map(o => o.name).join() === 'a.mkv,b.mp4,c.mkv', out.map(o => `${o.name} ${o.file.size} ${o.stored ? 'stored' : 'in memory'}`).join(', '));
  check('kind of storage', out.every(o => o.stored === places > 0));
  if (ask.has('upload')) for (const o of out) await fetch(`/upload/${ask.get('upload')}_${o.name}`, { method: 'POST', body: o.file });

  if (places) await files.prepare(1);
  const [e, ms] = timed(() => write('/out/large.bin', size, 32768));
  check(`write ${(size / GB).toFixed(2)} GiB in pieces of 32 KiB`, e === 0, `errno ${e}, ${(size / 1e6 / ms).toFixed(2)} GB/s`);
  const e2 = write('/out/more.bin', 9e6 + 1, 1000);
  out = await files.finish();
  const f = out[0].file, right = async (a, n) => (await part(f, a, a + n)).every((x, i) => x === pattern(a + i));
  check('size of the written file', f.size === size, String(f.size));
  check('its start and end', await right(8, 4096) && await right(size - 4096, 4096));
  check('changed afterwards', [await part(f, 0, 8), await part(f, Math.floor(size / 2) - 4, Math.floor(size / 2) + 4)].every(b => String.fromCharCode(...b) === 'changed!'));
  check('one file more than places goes to memory', e2 === 0 && !out[1].stored && out[1].file.size === 9e6 + 1);
  await files.discard();
  if (places) {
    const left = [];
    for await (const n of (await navigator.storage.getDirectory()).keys()) left.push(n);
    check('nothing left behind', left.length === 0, left.join());
  }
}
onmessage = async e => {
  try { await tests(e.data); } catch (x) { failed++; log('FAIL ' + (x.stack || x)); }
  postMessage({ failed });
};
