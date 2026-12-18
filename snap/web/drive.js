#!/usr/bin/env node
// Drives the spike page in Chrome: a plain run, then snapshot in one tab and
// restore in another, N times; prints each run's marks and the medians.
//   node snap/web/drive.js [runs=5] [main=SnapProbe] [args=snap] [site=../../out/snap]
// Needs snap/web/serve.js running on 8870, and Playwright (taken from the
// motu checkout's node_modules: PLAYWRIGHT=/path/to/playwright to override).
"use strict";
const { chromium } = require(process.env.PLAYWRIGHT || "/mnt/dev/motu/node_modules/.pnpm/playwright@1.62.1/node_modules/playwright");

const [runs = "5", main = "SnapProbe", args = "snap", site = "../../out/snap"] = process.argv.slice(2);
const BASE = process.env.SPIKE_URL || "http://127.0.0.1:8870/snap/web/index.html";
// The plain run leaves out the arguments that ask for a snapshot.
const url = (mode, key) => `${BASE}?mode=${mode}&key=${key}&main=${encodeURIComponent(main)}&args=${encodeURIComponent(mode === "run" ? "" : args)}&site=${encodeURIComponent(site)}`;

async function open(context, u) {
  const page = await context.newPage();
  page.on("console", (m) => { if (process.env.VERBOSE) console.error(`  [${m.type()}] ${m.text()}`); });
  await page.goto(u);
  await page.waitForFunction(() => window.__spike && window.__spike.done, null, { timeout: 180000 });
  const r = await page.evaluate(() => window.__spike);
  await page.close();
  return r;
}

const median = (xs) => { const s = [...xs].sort((a, b) => a - b); return s[Math.floor(s.length / 2)]; };

(async () => {
  const browser = await chromium.launch({ channel: "chrome", headless: process.env.HEADED ? false : true });
  console.log(`Chrome ${browser.version()}`);
  const context = await browser.newContext();
  const rows = [];
  for (let i = 0; i < Number(runs); i++) {
    const key = "k" + i;
    const run = await open(context, url("run", key));
    const shot = await open(context, url("snapshot", key));
    const rest = await open(context, url("restore", key));
    const rest2 = await open(context, url("restore", key));
    const same = JSON.stringify(rest.lines) === JSON.stringify(rest2.lines);
    rows.push({ run, shot, rest, rest2, same });
    console.log(`#${i + 1} run exit ${run.code} done ${run.marks.done} | snapshot exit ${shot.code} taken ${shot.marks.snapshotTaken} stored ${shot.marks.snapshotStored} scan ${shot.info.scanMs} ms, ${shot.info.memoryMB} MB -> ${shot.info.storedMB} MB | restore exit ${rest.code} loaded ${rest.marks.loaded} filled ${rest.marks.memoryFilled} resumed ${rest.marks.resumed} firstLine ${rest.marks.firstLine} done ${rest.marks.done} (${rest.info.threads} threads) | 2nd restore identical: ${same}`);
    if (rest.error || rest.code !== 0) console.log("  restore error:", rest.error, rest.lines.slice(-8));
    if (i === 0) console.log("  restore output:\n    " + rest.lines.join("\n    ") + "\n  run output:\n    " + run.lines.join("\n    "));
  }
  const m = (f) => median(rows.map(f));
  console.log(`medians: run done ${m((r) => r.run.marks.done)} ms; snapshot taken ${m((r) => r.shot.marks.snapshotTaken)} ms, scan+store ${m((r) => r.shot.marks.snapshotStored - r.shot.marks.snapshotTaken)} ms; restore loaded ${m((r) => r.rest.marks.loaded)}, resumed ${m((r) => r.rest.marks.resumed)}, first line ${m((r) => r.rest.marks.firstLine)}, done ${m((r) => r.rest.marks.done)} ms`);
  await browser.close();
})().catch((e) => { console.error(e); process.exit(1); });
