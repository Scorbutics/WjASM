// CheerpJ's frame time, measured the way motu measured it (commit c9db9fc): headless Chromium, the staged
// android-hello page (?native), warm (second pass), 30 frames per case; javaMs = the Choreographer frame.
//   node aot/cheerpj-bench.mjs <page url> <runs> <out.json>
// Each run is a fresh page (CheerpJ boots on every visit). Launch it under taskset to pin Chromium.
import { createRequire } from 'node:module';
import { writeFileSync, readFileSync } from 'node:fs';
const require = createRequire(import.meta.url);
const { chromium } = require('/mnt/dev/motu/node_modules/.pnpm/playwright@1.62.1/node_modules/playwright');

const [url, runsArg = '5', out = 'cheerpj-bench.json', drawPasses = '0'] = process.argv.slice(2);
// drawPasses > 0: after the two passes, that many more draw passes of 60 frames; "steady" = median of the last 5.
const runs = Number(runsArg);
const median = (a) => { const s = [...a].sort((x, y) => x - y); const m = s.length >> 1; return s.length % 2 ? s[m] : (s[m - 1] + s[m]) / 2; };
// MOUNT=<file>: the mount message (a .nrp line: another screen); the default is the people list.
const mount = process.env.MOUNT ? (({ seq, ...m }) => m)(JSON.parse(readFileSync(process.env.MOUNT, 'utf8').split('\n')[0])) : { type: 'mount', slot: 'people', target: 'dev.example.hello.PeopleListKt.PeopleList',
  seed: { members: [{ id: 'ana', name: 'Ana' }, { id: 'ben', name: 'Ben' }, { id: 'chloe', name: 'Chloé' }, { id: 'dev', name: 'Dev' }] }, frame: 'none' };
const results = [];
const browser = await chromium.launch({ channel: 'chrome', headless: true });
for (let r = 1; r <= runs; r++) {
  const context = await browser.newContext();
  const page = await context.newPage();
  // NET=<Mbps>/<latency ms>: a first visit over that connection (CDP throttling, cache off); wire bytes counted.
  let wire = 0;
  if (process.env.NET) {
    const cdp = await context.newCDPSession(page);
    await cdp.send('Network.enable');
    await cdp.send('Network.setCacheDisabled', { cacheDisabled: true });
    if (process.env.NET !== 'local') {
      const [mbps, latency] = process.env.NET.split('/').map(Number);
      await cdp.send('Network.emulateNetworkConditions', { offline: false, latency, downloadThroughput: mbps * 125000, uploadThroughput: mbps * 31250 });
    }
    cdp.on('Network.loadingFinished', (e) => { wire += e.encodedDataLength; });
  }
  if (process.env.CJ_CONSOLE) page.on('console', (m) => { const t = m.text(); if (/pass|rror|xception/.test(t)) console.log('page:', t.slice(0, 200)); });
  const t0 = Date.now();
  await page.goto(url, { timeout: 0 });
  await page.waitForFunction(() => window.nrp, null, { timeout: 0 });
  await page.evaluate(() => window.nrp.booted);
  const bootMs = Date.now() - t0;
  const res = await page.evaluate(async ({ mount, drawPasses }) => {
    const r = {};
    await window.nrp.request({ type: 'hello' });
    const tf = performance.now();
    const mounted = await window.nrp.request(mount);
    r.mounted = JSON.stringify(mounted.semantics ?? mounted).slice(0, 160);
    await window.nrp.request({ type: 'frames', anim: 'draw', count: 1, capture: 'each', frame: 'none' });
    r.firstFrameAfterBoot = Math.round(performance.now() - tf);
    for (const pass of [1, 2]) for (const anim of ['draw', 'recompose']) {
      const m = await window.nrp.request({ type: 'frames', anim, count: 30, capture: 'each', frame: 'none' });
      r[`${anim}${pass}`] = m.javaMs ?? (m.events?.find?.((e) => e.javaMs)?.javaMs) ?? m;
    }
    r.extra = [];
    for (let i = 0; i < drawPasses; i++) {
      const t = performance.now();
      const m = await window.nrp.request({ type: 'frames', anim: 'draw', count: 60, capture: 'each', frame: 'none' });
      console.log(`extra pass ${i}: ${Math.round(performance.now() - t)} ms, keys ${Object.keys(m).join(',')}`);
      r.extra.push(m.javaMs);
    }
    return r;
  }, { mount, drawPasses: Number(drawPasses) });
  const row = { run: r, bootMs, firstFrameMs: bootMs + res.firstFrameAfterBoot, wireMB: +(wire / 1048576).toFixed(1), mounted: res.mounted };
  for (const anim of ['draw', 'recompose']) {
    const j = res[`${anim}2`];
    row[anim] = Array.isArray(j) ? +median(j.slice(2)).toFixed(1) : JSON.stringify(j).slice(0, 300);
    row[`${anim}Pass1`] = Array.isArray(res[`${anim}1`]) ? +median(res[`${anim}1`].slice(2)).toFixed(1) : null;
  }
  if (res.extra?.length) {
    const d = res.extra.map((j) => +median(j.slice(2)).toFixed(1));
    row.passes = d.join(' ');
    row.steady = d.length >= 5 ? +median(d.slice(-5)).toFixed(1) : null;
  }
  console.log(JSON.stringify(row));
  results.push({ ...row, raw: res });
  await context.close();
}
await browser.close();
writeFileSync(out, JSON.stringify(results, null, 1));
const ok = results.filter((x) => typeof x.draw === 'number');
if (ok.length) console.log(`median of ${ok.length} runs: draw ${median(ok.map((x) => x.draw)).toFixed(1)} ms, recompose ${median(ok.map((x) => x.recompose)).toFixed(1)} ms`
  + (ok[0].steady != null ? `, steady draw ${median(ok.map((x) => x.steady)).toFixed(1)} ms` : ''));
