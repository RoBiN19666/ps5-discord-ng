#!/usr/bin/env node
/* Syntax-check every embedded JavaScript source without needing the PS5 SDK:
 *  - PRELUDE_AC / PRELUDE_OV C string arrays in src/hermes_ui.c
 *  - inline <script> blocks in web/panel.html and web/watch.html
 */
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'dng-js-'));
let checked = 0;
let failed = 0;

function check(name, source) {
    const file = path.join(tmp, `${name}.js`);
    fs.writeFileSync(file, source);
    const r = spawnSync(process.execPath, ['--check', file], { encoding: 'utf8' });
    if (r.status === 0) {
        console.log(`${name} JS OK ${Buffer.byteLength(source)} bytes`);
        checked++;
    } else {
        failed++;
        process.stderr.write(r.stderr || r.stdout || `node --check failed for ${name}\n`);
    }
}

function extractCArray(src, name) {
    const marker = `static const char ${name}[] =`;
    const start = src.indexOf(marker);
    if (start < 0) throw new Error(`missing ${name}`);
    let i = start + marker.length;
    let out = '';
    while (i < src.length) {
        while (i < src.length && /\s/.test(src[i])) i++;
        if (src[i] === ';') return out;
        if (src[i] !== '"') throw new Error(`unexpected character in ${name} at offset ${i}`);
        let j = i + 1;
        let esc = false;
        while (j < src.length) {
            const c = src[j];
            if (esc) esc = false;
            else if (c === '\\') esc = true;
            else if (c === '"') break;
            j++;
        }
        if (j >= src.length) throw new Error(`unterminated string in ${name}`);
        out += JSON.parse(src.slice(i, j + 1));
        i = j + 1;
    }
    throw new Error(`unterminated ${name}`);
}

try {
    const ui = fs.readFileSync(path.join(root, 'src/hermes_ui.c'), 'utf8');
    check('PRELUDE_AC', extractCArray(ui, 'PRELUDE_AC'));
    check('PRELUDE_OV', extractCArray(ui, 'PRELUDE_OV'));

    for (const page of ['panel', 'watch', 'setup']) {
        const html = fs.readFileSync(path.join(root, `web/${page}.html`), 'utf8');
        let n = 0;
        for (const m of html.matchAll(/<script\b[^>]*>([\s\S]*?)<\/script>/g)) {
            check(`${page}.script${++n}`, m[1]);
        }
        if (n === 0) throw new Error(`no inline script in web/${page}.html`);
    }
} finally {
    fs.rmSync(tmp, { recursive: true, force: true });
}

if (failed) {
    console.error(`${failed} embedded JavaScript source(s) failed; ${checked} passed`);
    process.exit(1);
}
console.log(`${checked} embedded JavaScript source(s) OK`);
