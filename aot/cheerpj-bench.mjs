// CheerpJ's frame time, measured the way motu measured it (commit c9db9fc): headless Chromium, the staged
// android-hello page (?native), warm (second pass), 30 frames per case; javaMs = the Choreographer frame.
//   node aot/cheerpj-bench.mjs <page url> <runs> <out.json>
// Each run is a fresh page (CheerpJ boots on every visit). Launch it under taskset to pin Chromium.
import { createRequire } from 'node:module';
import { writeFileSync } from 'node:fs';
const require = createRequire(import.meta.url);
const { chromium } = require('/mnt/dev/motu/node_modules/.pnpm/playwright@1.62.1/node_modules/playwright');

const [url, runsArg = '5', out = 'cheerpj-bench.json'] = process.argv.slice(2);
const runs = Number(runsArg);
const median = (a) => { const s = [...a].sort((x, y) => x - y); const m = s.length >> 1; return s.length % 2 ? s[m] : (s[m - 1] + s[m]) / 2; };
const mount = { type: 'mount', slot: 'people', target: 'dev.example.hello.PeopleListKt.PeopleList',
  seed: { members: [{ id: 'ana', name: 'Ana' }, { id: 'ben', name: 'Ben' }, { id: 'chloe', name: 'Chloé' }, { id: 'dev', name: 'Dev' }] }, frame: 'none' };
const results = [];
const browser = await chromium.launch({ channel: 'chrome', headless: true });
for (let r = 1; r <= runs; r++) {
  const page = await browser.newPage();
  const t0 = Date.now();
  await page.goto(url, { timeout: 0 });
  await page.waitForFunction(() => window.nrp, null, { timeout: 0 });
  await page.evaluate(() => window.nrp.booted);
  const bootMs = Date.now() - t0;
  const res = await page.evaluate(async ({ mount }) => {
    const r = {};
    await window.nrp.request({ type: 'hello' });
    await window.nrp.request(mount);
    for (const pass of [1, 2]) for (const anim of ['draw', 'recompose']) {
      const m = await window.nrp.request({ type: 'frames', anim, count: 30, capture: 'each', frame: 'none' });
      r[`${anim}${pass}`] = m.javaMs ?? (m.events?.find?.((e) => e.javaMs)?.javaMs) ?? m;
    }
    return r;
  }, { mount });
  const row = { run: r, bootMs };
  for (const anim of ['draw', 'recompose']) {
    const j = res[`${anim}2`];
    row[anim] = Array.isArray(j) ? +median(j.slice(2)).toFixed(1) : JSON.stringify(j).slice(0, 300);
    row[`${anim}Pass1`] = Array.isArray(res[`${anim}1`]) ? +median(res[`${anim}1`].slice(2)).toFixed(1) : null;
  }
  console.log(JSON.stringify(row));
  results.push({ ...row, raw: res });
  await page.close();
}
await browser.close();
writeFileSync(out, JSON.stringify(results, null, 1));
const ok = results.filter((x) => typeof x.draw === 'number');
if (ok.length) console.log(`median of ${ok.length} runs: draw ${median(ok.map((x) => x.draw)).toFixed(1)} ms, recompose ${median(ok.map((x) => x.recompose)).toFixed(1)} ms`);
