// chrome.js SITE FOLDER NAME: FOLDER's warm renderer restored in Chrome and NAME.nrp played; the answers, with their
// live frames, on standard output (lib.sh).
"use strict";
const { spawn } = require("child_process");
const path = require("path");
const S = path.resolve(__dirname, "../../../..");
const { chromium } = require(path.join(S, "tools/env.js")).playwright();
const [site, folder, kind] = process.argv.slice(2);
const url = (p) => "../../" + path.relative(S, path.resolve(p)), at = url(folder) + "/";
const PORT = 8879;
const server = spawn(process.execPath, [path.join(S, "snap/web/serve.js"), String(PORT)], { stdio: ["ignore", "pipe", "inherit"] });
process.on("exit", () => server.kill());
(async () => {
  await new Promise((go, no) => { server.stdout.once("data", go); server.once("exit", (c) => no(new Error("serve.js ended: " + c))); });
  const browser = await chromium.launch({ channel: "chrome", headless: !process.env.HEADED });
  const page = await browser.newPage();
  page.on("console", (m) => console.error(m.text().slice(0, 400)));
  page.on("pageerror", (e) => console.error("page error: " + e));
  // The page keeps no PNG of an answer: take each where it decodes it.
  await page.addInitScript(() => {
    window.pngs = [];
    const real = window.createImageBitmap;
    window.createImageBitmap = async (b, ...more) => {
      if (b instanceof Blob && b.type === "image/png") {
        const at = window.pngs.push(null) - 1, bytes = new Uint8Array(await b.arrayBuffer());
        let s = ""; for (let i = 0; i < bytes.length; i += 32768) s += String.fromCharCode(...bytes.subarray(i, i + 32768));
        window.pngs[at] = btoa(s);
      }
      return real(b, ...more);
    };
  });
  await page.goto(`http://127.0.0.1:${PORT}/snap/web/index.html?mode=restore&site=${url(site)}&snap=${at}warm.snap.gz&files=${at}warm.files&script=${at}${kind}.nrp`);
  await page.waitForFunction(() => window.__spike && window.__spike.done, null, { timeout: 360000 });
  const r = await page.evaluate(() => ({ code: window.__spike.code, error: window.__spike.error, answers: window.__spike.answers || [], pngs: window.pngs, lines: (window.__spike.lines || []).filter((l) => !l.includes("NRP {")).slice(-25) }));
  let n = 0;
  for (const a of r.answers) console.log("NRP " + JSON.stringify(a.pngSha256 ? { ...a, png: r.pngs[n++] } : a));
  console.error([`exit ${r.code} ${r.error || ""}`, ...r.lines].join("\n").slice(0, 6000));
  await browser.close();
  process.exit(r.code ? 1 : 0);
})().catch((e) => { console.error(e); process.exit(1); });
