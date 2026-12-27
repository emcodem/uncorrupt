// A headless browser with the finished site (build.sh site) in it, for engine.mjs and cases.mjs. Chrome, Edge or Firefox;
// BROWSER: another program.
import { spawn } from 'node:child_process';
import { createServer } from 'node:http';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { basename, extname, join, normalize, resolve } from 'node:path';

export const root = resolve(import.meta.dirname, '../..');
export const pause = ms => new Promise(done => setTimeout(done, ms));

// {temp, tab, problems, close}: a folder for files, new pages, what the browser complained about
export async function launch({ site = join(root, 'build_web/site'), fox = false, shots }) {
  const browser = [process.env.BROWSER, ...fox ? ['C:/Program Files/Mozilla Firefox/firefox.exe', '/usr/bin/firefox']
    : ['C:/Program Files/Google/Chrome/Application/chrome.exe', 'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe', '/usr/bin/google-chrome', '/usr/bin/chromium']].find(p => p && existsSync(p));
  for (const p of [browser, join(site, 'engine.wasm')]) if (!p || !existsSync(p)) throw Error(`missing: ${p ?? 'browser'}`);

  // The page's own policy as a header of every file: without it the worker would run without any policy.
  const types = { '.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css', '.svg': 'image/svg+xml', '.wasm': 'application/wasm' };
  const policy = /Content-Security-Policy" content="([^"]+)"/.exec(readFileSync(join(site, 'index.html'), 'utf8'))[1];
  const server = createServer((q, a) => {
    const path = join(site, normalize(new URL(q.url, 'http://x').pathname).replace(/[\\/]$/, '/index.html'));
    if (!path.startsWith(site) || !existsSync(path)) return a.writeHead(404).end();
    a.writeHead(200, { 'content-type': types[extname(path)] ?? 'application/octet-stream', 'content-security-policy': policy }).end(readFileSync(path));
  }).listen(0, '127.0.0.1');
  await new Promise(done => server.once('listening', done));
  const base = `http://127.0.0.1:${server.address().port}/`;

  const temp = mkdtempSync(join(tmpdir(), 'uncorrupt-web-')), profile = join(temp, 'profile'), problems = [];
  mkdirSync(profile);
  if (fox) writeFileSync(join(profile, 'user.js'), `user_pref("browser.download.folderList", 2); user_pref("browser.download.dir", ${JSON.stringify(temp)});`);
  const child = spawn(browser, fox ? ['--headless', '--no-remote', '--remote-debugging-port', '0', '--profile', profile, 'about:blank']
    : ['--headless=new', '--remote-debugging-port=0', `--user-data-dir=${profile}`, '--no-first-run', '--do-not-de-elevate', 'about:blank']);
  const address = await new Promise((done, fail) => {
    let text = '';
    child.stderr.on('data', d => { const m = /ws:\/\/\S+/.exec(text += d); if (m) done(m[0]); });
    child.on('exit', () => fail(Error('browser ended: ' + text)));
  });
  const socket = new WebSocket(fox ? address + '/session' : address), waiting = new Map();
  await new Promise(done => { socket.onopen = done; });
  let count = 0;
  const send = (method, params = {}, sessionId) => new Promise((done, fail) => {
    waiting.set(++count, [done, fail]);
    socket.send(JSON.stringify({ id: count, method, params, ...sessionId && { sessionId } }));
  });
  socket.onmessage = ({ data }) => {
    const m = JSON.parse(data), p = m.params;
    if (m.id) { const [done, fail] = waiting.get(m.id); waiting.delete(m.id); m.error ? fail(Error(JSON.stringify(m))) : done(m.result); }
    if (m.method === 'Runtime.exceptionThrown') problems.push(p.exceptionDetails.exception?.description ?? p.exceptionDetails.text);
    if (m.method === 'Log.entryAdded' && p.entry.level === 'error') problems.push(`${p.entry.text} ${p.entry.url ?? ''}`);
    if (m.method === 'Runtime.consoleAPICalled' && ['error', 'warning'].includes(p.type)) problems.push(p.args.map(a => a.value ?? a.description).join(' '));
    if (m.method === 'log.entryAdded' && ['error', 'warn'].includes(p.level)) problems.push(p.text);
    const url = p?.request?.url;
    if (/^(Network.requestWillBeSent|network.beforeRequestSent)$/.test(m.method) && !/^(blob|data|about):/.test(url) && !url.startsWith(base)) problems.push('foreign request ' + url);
    if (m.method === 'Target.attachedToTarget' && m.sessionId) watch(p.sessionId);      // a worker
  };
  const watch = s => Promise.all([...['Runtime', 'Log', 'Network'].map(d => send(d + '.enable', {}, s).catch(() => {})), send('Runtime.runIfWaitingForDebugger', {}, s).catch(() => {})]);

  if (fox) {
    await send('session.new', { capabilities: {} });
    await send('session.subscribe', { events: ['log.entryAdded', 'network.beforeRequestSent'] });
  }

  // A page of its own, with its own storage and download folder
  async function tab(dir) {
    let js, give, picture, shut;
    if (fox) {
      const { context } = await send('browsingContext.create', { type: 'window' }), target = { context };
      dir = temp;
      js = async expression => {
        const r = await send('script.evaluate', { expression, target, awaitPromise: true, userActivation: true });
        if (r.type === 'exception') throw Error(r.exceptionDetails.text);
        return r.result.value;
      };
      give = async (file, field = '#file') => {
        const { nodes } = await send('browsingContext.locateNodes', { context, locator: { type: 'css', value: field } });
        await send('input.setFiles', { context, element: { sharedId: nodes[0].sharedId }, files: [file] });
      };
      picture = async () => (await send('browsingContext.captureScreenshot', { context })).data;
      shut = () => send('browsingContext.close', { context });
      await send('browsingContext.navigate', { context, url: base, wait: 'complete' });
    } else {
      const { browserContextId } = await send('Target.createBrowserContext');
      await send('Browser.setDownloadBehavior', { behavior: 'allow', downloadPath: dir, browserContextId });
      const { targetId } = await send('Target.createTarget', { url: 'about:blank', browserContextId, newWindow: true });
      const { sessionId } = await send('Target.attachToTarget', { targetId, flatten: true });
      const cdp = (method, params) => send(method, params, sessionId);
      await cdp('Target.setAutoAttach', { autoAttach: true, waitForDebuggerOnStart: true, flatten: true });
      await watch(sessionId);
      await cdp('Emulation.setDeviceMetricsOverride', { width: 1400, height: 900, deviceScaleFactor: 1, mobile: false });
      js = async expression => {
        const r = await cdp('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true, userGesture: true });
        if (r.exceptionDetails) throw Error(r.exceptionDetails.exception?.description ?? r.exceptionDetails.text);
        return r.result.value;
      };
      give = async (file, field = '#file') => {
        const { root } = await cdp('DOM.getDocument'), { nodeId } = await cdp('DOM.querySelector', { nodeId: root.nodeId, selector: field });
        await cdp('DOM.setFileInputFiles', { nodeId, files: [file] });
      };
      picture = async () => (await cdp('Page.captureScreenshot', { format: 'png' })).data;
      shut = () => send('Target.closeTarget', { targetId });
      await cdp('Page.navigate', { url: base });
    }
    const until = async (expression, seconds = 120) => {
      for (const end = Date.now() + seconds * 1000; Date.now() < end; await pause(50)) if (await js(`!!(${expression})`)) return;
      throw Error(`waited in vain: ${expression}\n${await js('document.body.innerText')}`);
    };
    await until(`document.readyState === 'complete' && !document.getElementById('boot') && document.getElementById('codec').length > 1`, 30);
    // The save dialog has a test of its own (saving.mjs). Here every browser does what Firefox and Safari do: save at the end.
    await js(`delete Window.prototype.showSaveFilePicker, delete globalThis.showSaveFilePicker, 0`);
    const begin = async (file, kind, always) => {
      await until(`document.getElementById('name').textContent.startsWith(${JSON.stringify(basename(file))})`, 10);
      await js(`(k => { if ('${always ?? ''}' || !k.value) k.value = '${always ?? kind}'; document.getElementById('go').click(); })(document.getElementById('container'))`);
      await until(`document.body.dataset.state !== 'idle'`, 10);
    };
    return {
      js, until,
      // As someone who takes an MKV if the name does not say the kind, or always the one given last
      give: async (file, field = '#file', kind = 'mkv', always) => {
        await give(file, field);
        if (field === '#file') await begin(file, kind, always);
      },
      close: shut,
      text: selector => js(`document.querySelector(${JSON.stringify(selector)})?.innerText ?? ''`),
      done: () => until(`/done|failed/.test(document.body.dataset.state)`),
      report: async () => JSON.parse(await js(`document.querySelector('#report pre').textContent`)),
      shot: async name => shots && writeFileSync(join(shots, `${name}${fox ? '-firefox' : ''}.png`), Buffer.from(await picture(), 'base64')),
      // Saves a result the way a person does, by its button. Returns the path.
      async save(name) {
        const path = join(dir, name);
        rmSync(path, { force: true });
        const size = await js(`(b => { if (!b) return 0; b.click(); return 1; })([...document.querySelectorAll('#outcome button')].find(b => b.textContent.startsWith('Save ${name}')))`);
        if (!size) throw Error(`no ${name} in: ${await js(`document.getElementById('outcome').innerText`)}`);
        for (let i = 0; i < 400 && !(existsSync(path) && !readdirSync(dir).some(f => /\.(crdownload|part)$/.test(f))); i++) await pause(50);
        if (fox) await pause(300);        // the name is there before the content
        return path;
      }
    };
  }

  const close = async () => {
    await send(fox ? 'browser.close' : 'Browser.close').catch(() => {});
    server.close(); server.closeAllConnections();
    if (child.exitCode === null) await Promise.race([new Promise(done => child.once('exit', done)), pause(10000).then(() => child.kill())]);
    await pause(500);
    try { rmSync(temp, { recursive: true, force: true, maxRetries: 5 }); } catch { /* the browser may still hold it */ }
  };
  return { temp, tab, problems, close };
}
