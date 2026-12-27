// Runs the file access test in a real browser: node web/build/test/run.mjs chrome|edge|firefox SMALL [BIG] [--memory] [--keep FOLDER]
// SMALL is corpus/broken/nvenc.bin; BIG a file over 4 GiB with a copy of it inside. The browser gets its own empty profile.
import { spawn } from 'node:child_process';
import { createServer } from 'node:http';
import { createReadStream, createWriteStream, mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

const args = process.argv.slice(2), take = k => { const i = args.indexOf(k); return i < 0 ? null : args.splice(i, k === '--keep' ? 2 : 1); };
const memory = take('--memory'), keep = take('--keep')?.[1], [browser, ...files] = args;
const programs = {
  chrome: process.env.CHROME || 'C:/Program Files/Google/Chrome/Application/chrome.exe',
  edge: process.env.EDGE || 'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe',
  firefox: process.env.FIREFOX || 'C:/Program Files/Mozilla Firefox/firefox.exe',
};
const here = import.meta.dirname, code = resolve(here, '../../../build_web/tests'), types = { html: 'text/html', js: 'text/javascript', mjs: 'text/javascript', wasm: 'application/wasm' };
const server = createServer((q, r) => {
  const path = new URL(q.url, 'http://x').pathname, m = path.match(/^\/(test|code)\/([\w.-]+)$/), up = path.match(/^\/upload\/([\w.-]+)$/);
  if (up && keep) return q.pipe(createWriteStream(join(keep, up[1]))).on('finish', () => r.end());
  if (!m) return r.writeHead(404).end();
  r.setHeader('Content-Type', types[m[2].split('.').pop()] || 'application/octet-stream');
  createReadStream(join(m[1] === 'test' ? here : code, m[2])).on('error', () => r.writeHead(404).end()).pipe(r);
});
await new Promise(ok => server.listen(0, '127.0.0.1', ok));
const url = `http://127.0.0.1:${server.address().port}/test/page.html?${memory ? 'memory&' : ''}${keep ? `upload=${browser}${memory ? '_memory' : ''}` : ''}`;
const profile = mkdtempSync(join(tmpdir(), 'uncorrupt_browser_')), fox = browser === 'firefox';
const child = spawn(programs[browser], fox ? ['--headless', '--no-remote', '--remote-debugging-port', '0', '--profile', profile, 'about:blank']
  : ['--headless=new', '--remote-debugging-port=0', `--user-data-dir=${profile}`, '--no-first-run', '--no-default-browser-check', '--do-not-de-elevate', 'about:blank'], { stdio: ['ignore', 'ignore', 'pipe'] });
let text = '';
const address = await new Promise((ok, fail) => {
  child.stderr.on('data', d => { text += d; const m = text.match(/listening on (ws:\S+)/i); if (m) ok(m[1]); });
  child.on('exit', () => fail(new Error('the browser ended: ' + text.slice(-500))));
  setTimeout(() => fail(new Error('the browser does not answer: ' + text.slice(-500))), 60000);
});
const ws = new WebSocket(fox ? address + '/session' : address), waiting = new Map();
await new Promise((ok, fail) => { ws.onopen = ok; ws.onerror = () => fail(new Error('no connection to the browser')); });
let id = 0;
ws.onmessage = e => { const m = JSON.parse(e.data), w = waiting.get(m.id); if (w) { waiting.delete(m.id); m.error ? w[1](new Error(JSON.stringify(m))) : w[0](m.result); } };
const send = (method, params = {}, sessionId) => new Promise((ok, fail) => { waiting.set(++id, [ok, fail]); ws.send(JSON.stringify({ id, method, params, ...(sessionId && { sessionId }) })); });
const paths = files.map(f => resolve(f));
let failed = true;
try {
  let look;
  if (fox) {
    await send('session.new', { capabilities: {} });
    const context = (await send('browsingContext.getTree')).contexts[0].context;
    await send('browsingContext.navigate', { context, url, wait: 'complete' });
    const input = (await send('browsingContext.locateNodes', { context, locator: { type: 'css', value: '#f' } })).nodes[0];
    await send('input.setFiles', { context, element: { sharedId: input.sharedId }, files: paths });
    look = async e => (await send('script.evaluate', { expression: e, target: { context }, awaitPromise: false })).result.value;
  } else {
    const { targetId } = await send('Target.createTarget', { url });
    const { sessionId } = await send('Target.attachToTarget', { targetId, flatten: true });
    look = async e => (await send('Runtime.evaluate', { expression: e }, sessionId)).result.value;
    while (await look('document.readyState + !!document.getElementById("f")') !== 'completetrue') await new Promise(r => setTimeout(r, 100));
    const { root } = await send('DOM.getDocument', {}, sessionId);
    const { nodeId } = await send('DOM.querySelector', { nodeId: root.nodeId, selector: '#f' }, sessionId);
    await send('DOM.setFileInputFiles', { nodeId, files: paths }, sessionId);
  }
  console.log(browser, await look('navigator.userAgent'));
  const end = Date.now() + 9 * 60e3;
  while (!await look('window.outcome || ""') && Date.now() < end) await new Promise(r => setTimeout(r, 300));
  const outcome = await look('document.getElementById("log").textContent');
  console.log(outcome);
  failed = !outcome.includes('all passed');
} catch (e) { console.log('FAIL', e); }
await send(fox ? 'browser.close' : 'Browser.close').catch(() => {});
await Promise.race([new Promise(r => child.exitCode === null ? child.on('exit', r) : r()), new Promise(r => setTimeout(r, 10000))]);
if (child.exitCode === null) child.kill();
ws.close(); server.close(); server.closeAllConnections();
for (let i = 0; i < 20; i++) try { rmSync(profile, { recursive: true, force: true }); break; } catch { await new Promise(r => setTimeout(r, 500)); }
process.exit(failed ? 1 : 0);
