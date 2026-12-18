#!/usr/bin/env node
// A first visit over a given connection: Chrome, a fresh context (empty cache), the network throttled
// through CDP (Network.emulateNetworkConditions), restoring a snapshot; the page's own marks give when
// everything was downloaded (loaded), when the JVM's threads were back (resumed) and the first answer
// (seq3: one drawn frame, out/aot/startup.nrp). Bytes are what came over the wire (compressed if the
// server sent a compressed copy: snap/web/serve.js, aot/compress-site.js).
//   node aot/startup-bench.js <site> <snapshot> <files pack> <profile> [runs=3]
// profile: local (no throttling) | <Mbps>/<latency ms>, e.g. 100/20
"use strict";
const { chromium } = require("/mnt/dev/motu/node_modules/.pnpm/playwright@1.62.1/node_modules/playwright");
const [site, snap, files, profile, runsArg = "3", script = "out/aot/startup.nrp"] = process.argv.slice(2);
const U = `http://127.0.0.1:8870/snap/web/index.html?mode=restore&site=../../out/${site}&snap=../../${snap}&files=../../${files}&script=../../${script}`;
const median = (a) => { const s = [...a].sort((x, y) => x - y); const m = s.length >> 1; return s.length % 2 ? s[m] : (s[m - 1] + s[m]) / 2; };
(async () => {
  const browser = await chromium.launch({ channel: "chrome", headless: true });
  const rows = [];
  for (let i = 1; i <= Number(runsArg); i++) {
    const context = await browser.newContext();
    const page = await context.newPage();
    const cdp = await context.newCDPSession(page);
    await cdp.send("Network.enable");
    await cdp.send("Network.setCacheDisabled", { cacheDisabled: true });
    if (profile !== "local") {
      const [mbps, latency] = profile.split("/").map(Number);
      const bps = (mbps * 1e6) / 8;
      await cdp.send("Network.emulateNetworkConditions", { offline: false, latency, downloadThroughput: bps, uploadThroughput: bps / 4 });
    }
    let wire = 0;
    cdp.on("Network.loadingFinished", (e) => { wire += e.encodedDataLength; });
    const t0 = Date.now();
    await page.goto(U);
    await page.waitForFunction(() => window.__spike && (window.__spike.done || window.__spike.error), null, { timeout: 1800000, polling: 200 });
    const r = await page.evaluate(() => ({ marks: window.__spike.marks, error: window.__spike.error, info: window.__spike.info }));
    const row = { run: i, profile, loadedMs: r.marks.loaded, resumedMs: r.marks.resumed, firstFrameMs: r.marks.seq3,
      wireMB: +(wire / 1048576).toFixed(1), missFetches: r.info.missFetches, error: r.error, wallMs: Date.now() - t0 };
    console.log(JSON.stringify(row));
    rows.push(row);
    await context.close();
  }
  await browser.close();
  const ok = rows.filter((x) => x.firstFrameMs);
  if (ok.length) console.log(`median of ${ok.length}: loaded ${median(ok.map((x) => x.loadedMs))} ms, resumed ${median(ok.map((x) => x.resumedMs))} ms, first frame ${median(ok.map((x) => x.firstFrameMs))} ms, ${median(ok.map((x) => x.wireMB))} MB over the wire`);
})().catch((e) => { console.error(e); process.exit(1); });
