#!/usr/bin/env node
// Phase 3 and 4 in Chrome: restores the warm renderer snapshot (taken by robo/run-node.sh snapshot) in a new
// tab N times, feeds the after-restore NRP script, and prints each run's marks, the medians, and whether
// every run answered with the same semantics.
//   node robo/drive-chrome.js [runs=5]   (snap/web/serve.js on 8870; files in out/robo/)
//   ROBO=robo-native SITE=snap-native node robo/drive-chrome.js 5    Phase 4: frames drawn on the canvas
"use strict";
const { chromium } = require(process.env.PLAYWRIGHT || "/mnt/dev/motu/node_modules/.pnpm/playwright@1.62.1/node_modules/playwright");
const runs = Number(process.argv[2] || 5);
const ROBO = process.env.ROBO || "robo";
const U = (process.env.SPIKE_URL || "http://127.0.0.1:8870/snap/web/index.html") +
  `?mode=restore&site=../../out/${process.env.SITE || "snap-desktop"}&snap=../../out/${ROBO}/warm.snap.gz&files=../../out/${ROBO}/after.files&script=../../out/${ROBO}/after.nrp`;
const median = (xs) => { const s = [...xs].sort((a, b) => a - b); return s[Math.floor(s.length / 2)]; };

(async () => {
  const browser = await chromium.launch({ channel: "chrome", headless: !process.env.HEADED });
  console.log(`Chrome ${browser.version()}`);
  const rows = [];
  for (let i = 0; i < runs; i++) {
    // A fresh context each time: nothing cached from the previous run but the HTTP layer's own.
    const context = await browser.newContext();
    const page = await context.newPage();
    await page.goto(U);
    await page.waitForFunction(() => window.__spike && ((window.__spike.marks.seq4 && (!window.__spike.answers[1]?.pngSha256 || (window.__spike.frames || []).length >= 2)) || window.__spike.done), null, { timeout: 300000 });
    if (i === 0) await page.locator("#frame").screenshot({ path: `out/${ROBO}/frames/chrome-run1-last.png` }).catch(() => {});
    const memory = await page.evaluate(async () => {
      try { return (await performance.measureUserAgentSpecificMemory()).bytes; } catch (e) { return String(e); }
    });
    await page.waitForFunction(() => window.__spike.done, null, { timeout: 120000 }).catch(() => {});
    const r = await page.evaluate(() => ({ marks: window.__spike.marks, info: window.__spike.info, code: window.__spike.code, error: window.__spike.error,
      semantics: (window.__spike.answers || []).map((a) => a.semantics && JSON.stringify(a.semantics)), frames: window.__spike.frames || [] }));
    r.memory = memory;
    rows.push(r);
    const m = r.marks;
    console.log(`#${i + 1} exit ${r.code}${r.error ? " " + r.error.slice(0, 200) : ""} | loaded ${m.loaded} filled ${m.memoryFilled} resumed ${m.resumed} | new state (seq3) ${m.seq3} back (seq4) ${m.seq4} (${m.seq4 - m.seq3} ms) | done ${m.done} | downloaded ${(r.info.downloaded / 1048576).toFixed(1)} MB${m.frame3 ? `, frames on canvas: seq3 ${m.frame3} seq4 ${m.frame4}` : ""}, memory ${r.info.memoryMB} MB linear, ${typeof r.memory === "number" ? (r.memory / 1048576).toFixed(0) + " MB measured" : r.memory}`);
    for (const f of r.frames) console.log(`   frame seq${f.seq} ${f.width}x${f.height} png ${f.pngSha256.slice(0, 16)} canvas ${f.canvasSha256.slice(0, 16)}`);
    await context.close();
  }
  const same = rows.every((r) => JSON.stringify(r.semantics) === JSON.stringify(rows[0].semantics));
  const m = (f) => median(rows.map(f));
  const framesSame = rows.every((r) => JSON.stringify(r.frames.map((f) => [f.seq, f.pngSha256, f.canvasSha256])) === JSON.stringify(rows[0].frames.map((f) => [f.seq, f.pngSha256, f.canvasSha256])));
  if (rows[0].frames.length) console.log(`medians: first frame on canvas ${m((r) => r.marks.frame3)} ms, second ${m((r) => r.marks.frame4)} ms; frames identical across runs (PNG and canvas pixels): ${framesSame}`);
  console.log(`medians: loaded ${m((r) => r.marks.loaded)} ms, resumed ${m((r) => r.marks.resumed)} ms, new state ${m((r) => r.marks.seq3)} ms, switch back ${m((r) => r.marks.seq4 - r.marks.seq3)} ms; semantics identical across runs: ${same}`);
  console.log("seq3 semantics:", JSON.parse(rows[0].semantics[0]).text.replace(/\n/g, " | "));
  await browser.close();
})().catch((e) => { console.error(e); process.exit(1); });
