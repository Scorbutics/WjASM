#!/usr/bin/env node
// Our JVM's frame time in Chrome, the way aot/cheerpj-bench.mjs measures CheerpJ: restore a snapshot in a
// fresh context, play out/aot/frames-after.nrp (draw and recompose, 30 frames each, twice), report the warm
// (second) pass's median javaMs after 2 frames. Launch under taskset to pin Chrome.
//   node aot/chrome-bench.js <site> <snapshot> <files pack> [runs=5] [script=out/aot/frames-after.nrp]
// With a script of many draw passes, each pass's median is printed and "steady" is the median of the last 5.
// The pack (robo/pack-reads.js) holds the host files a restore of that snapshot reads.
"use strict";
const { chromium } = require("/mnt/dev/motu/node_modules/.pnpm/playwright@1.62.1/node_modules/playwright");
const [site, snap, files, runsArg = "5", script = "out/aot/frames-after.nrp"] = process.argv.slice(2);
const U = `http://127.0.0.1:8870/snap/web/index.html?mode=restore&site=../../out/${site}&snap=../../${snap}&files=../../${files}&script=../../${script}`;
const median = (a) => { const s = [...a].sort((x, y) => x - y); const m = s.length >> 1; return s.length % 2 ? s[m] : (s[m - 1] + s[m]) / 2; };
(async () => {
  const browser = await chromium.launch({ channel: "chrome", headless: true, args: process.env.JS_FLAGS ? [`--js-flags=${process.env.JS_FLAGS}`] : [] });
  console.log(`Chrome ${browser.version()}`);
  const rows = [];
  for (let i = 1; i <= Number(runsArg); i++) {
    const context = await browser.newContext();
    const page = await context.newPage();
    await page.goto(U);
    await page.waitForFunction(() => window.__spike && (window.__spike.done || window.__spike.error), null, { timeout: 600000 });
    const r = await page.evaluate(() => ({ marks: window.__spike.marks, error: window.__spike.error,
      answers: (window.__spike.answers || []).map((a) => ({ seq: a.seq, anim: a.anim, javaMs: a.javaMs })) }));
    // The frames answers in order (a script may mount another screen first): draw, recompose, draw, recompose, then more.
    const passes = r.answers.filter((a) => a.javaMs).map((a) => ({ anim: a.anim, ms: +median(a.javaMs.slice(2)).toFixed(1) }));
    const pass = (i) => (passes[i] ? passes[i].ms : null);
    const draws = passes.filter((p) => p.anim === "draw").map((p) => p.ms);
    const row = { run: i, resumedMs: r.marks.resumed, draw1: pass(0), recompose1: pass(1), draw: pass(2), recompose: pass(3), error: r.error,
      steady: draws.length >= 6 ? +median(draws.slice(-5)).toFixed(1) : null, passes: draws.join(" ") };
    console.log(JSON.stringify(row));
    rows.push(row);
    await context.close();
  }
  await browser.close();
  const ok = rows.filter((x) => x.draw != null);
  console.log(`median of ${ok.length} runs: draw ${median(ok.map((x) => x.draw)).toFixed(1)} ms, recompose ${median(ok.map((x) => x.recompose)).toFixed(1)} ms`
    + (ok[0].steady != null ? `, steady draw ${median(ok.map((x) => x.steady)).toFixed(1)} ms` : ""));
})().catch((e) => { console.error(e); process.exit(1); });
