// Makes gui/icon.ico from web/icon.svg with headless Chrome or Edge. Only needed after the drawing has changed: node gui/icon.mjs
import { execFileSync } from 'node:child_process';
import { existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';

const browser = [process.env.BROWSER, 'C:/Program Files/Google/Chrome/Application/chrome.exe', 'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe'].find(p => p && existsSync(p));
const temp = mkdtempSync(join(tmpdir(), 'uncorrupt-icon-')), svg = readFileSync(join(import.meta.dirname, '../web/icon.svg'), 'utf8');
const pictures = [16, 20, 24, 32, 40, 48, 64, 128, 256].map(n => {
  const page = join(temp, 'icon.html'), png = join(temp, `${n}.png`);
  writeFileSync(page, `<style>html,body{margin:0;overflow:hidden}svg{display:block;width:${n}px;height:${n}px}</style>${svg}`);
  execFileSync(browser, ['--headless=new', `--user-data-dir=${join(temp, 'profile')}`, '--no-first-run', '--do-not-de-elevate', '--hide-scrollbars', '--force-device-scale-factor=1',
    '--default-background-color=00000000', `--window-size=${n},${n}`, `--screenshot=${png}`, pathToFileURL(page).href], { stdio: 'ignore' });
  return { n, png: readFileSync(png) };
});
const head = Buffer.alloc(6 + 16 * pictures.length);
head.writeUInt16LE(1, 2);
head.writeUInt16LE(pictures.length, 4);
let at = head.length;
pictures.forEach(({ n, png }, i) => {
  const e = 6 + 16 * i;
  head[e] = head[e + 1] = n % 256;
  head.writeUInt16LE(1, e + 4);
  head.writeUInt16LE(32, e + 6);
  head.writeUInt32LE(png.length, e + 8);
  head.writeUInt32LE(at, e + 12);
  at += png.length;
});
writeFileSync(join(import.meta.dirname, 'icon.ico'), Buffer.concat([head, ...pictures.map(p => p.png)]));
rmSync(temp, { recursive: true, force: true, maxRetries: 5 });
