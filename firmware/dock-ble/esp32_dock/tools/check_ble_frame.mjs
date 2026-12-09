#!/usr/bin/env node
/*
 * Сверяет BLE-кадр, который собирает страница дока, с эталоном.
 *
 * Страница (components/webserver/index.html) подписывает команду HMAC-SHA256
 * и собирает кадр: nonce (8, little endian) || подпись (32) || payload.
 * Эталон -- ble_cli.py, который уже проверен на живой плате: его кадры док
 * принимает. Если байты совпали, страница говорит с доком на том же языке.
 *
 * Запуск:  node tools/check_ble_frame.mjs
 */

import { readFileSync, writeFileSync, mkdtempSync } from 'node:fs';
import { execFileSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';
import { dirname, join } from 'node:path';
import { tmpdir } from 'node:os';

const here = dirname(fileURLToPath(import.meta.url));
const pagePath = join(here, '../../../drone_box/components/webserver/index.html');
const page = readFileSync(pagePath, 'utf8');

// Вытаскиваем из страницы ровно те функции, которые подписывают команду.
function grab(name) {
  const start = page.indexOf(`function ${name}(`);
  if (start < 0) throw new Error(`в странице нет функции ${name}`);
  let depth = 0;
  let i = page.indexOf('{', start);
  for (; i < page.length; i++) {
    if (page[i] === '{') depth++;
    else if (page[i] === '}' && --depth === 0) break;
  }
  return page.slice(start, i + 1);
}

// Константы раундов SHA-256 из страницы.
const kMatch = page.match(/const K=\[[^\]]*\];/);
if (!kMatch) throw new Error('в странице нет массива K');

const source = [
  kMatch[0],
  grab('sha256'),
  grab('hmac'),
  grab('canonicalBlob'),
  grab('bleFrame'),
  'const enc=new TextEncoder();',
  'const cat=(...a)=>{const n=a.reduce((s,x)=>s+x.length,0),r=new Uint8Array(n);let o=0;',
  '  for(const x of a){r.set(x,o);o+=x.length;} return r;};',
  'export {canonicalBlob, bleFrame, hmac};',
].join('\n');

const dir = mkdtempSync(join(tmpdir(), 'dock-ble-'));
const modulePath = join(dir, 'page.mjs');
writeFileSync(modulePath, source);
const { canonicalBlob, bleFrame, hmac } = await import(modulePath);

// The key belongs to the board, not to the repository: the board prints its own
// key at boot, and that is the one to use.
const KEY_HEX = process.env.DOCK_KEY;
if (!KEY_HEX) {
  console.error('Set DOCK_KEY to the 64-character key the board printed at boot.');
  process.exit(1);
}
const COMMAND = process.env.DOCK_CMD ?? 'p';
const NONCE = Number(process.env.DOCK_NONCE ?? 1);

const key = Uint8Array.from(KEY_HEX.match(/../g).map((h) => parseInt(h, 16)));
const payload = new Uint8Array([COMMAND.charCodeAt(0)]);

const jsFrame = Buffer.from(
  bleFrame(NONCE, hmac(key, canonicalBlob('BLE', '/ble/cmd', payload, NONCE)), payload)
).toString('hex');

// Эталон: тот же кадр собирает ble_cli.py -- он уже проверен на плате.
const py = join(here, '..', '..', 'ble_cli.py');
const pyFrame = execFileSync('python3', [
  py, 'frame', '--key', KEY_HEX, '--cmd', COMMAND, '--nonce', String(NONCE),
], { encoding: 'utf8' }).trim();

console.log('страница:', jsFrame);
console.log('эталон  :', pyFrame);
if (jsFrame !== pyFrame) {
  console.error('НЕ СОВПАДАЮТ');
  process.exit(1);
}
console.log('совпадают побайтно');
