// chrome.js SITE FOLDER NAME: FOLDER's warm renderer restored in Chrome and NAME.nrp played; the answers, with their
// live frames, on standard output (lib.sh). MEM_LOG=1: the wasm memory's size and the
// number of answers, each second, in the messages, which then start with the time in seconds. STOP_AT=TEXT:
// the run ends at the first message with TEXT in it (no answers then).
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
  let stop; const stopped = new Promise((go) => { stop = go; });
  page.on("console", (m) => { if (process.env.STOP_AT && m.text().includes(process.env.STOP_AT)) stop(true); });
  if (process.env.MEM_LOG) await page.addInitScript(() => {
    const Real = WebAssembly.Memory;
    WebAssembly.Memory = function (d) { const m = new Real(d); setInterval(() => console.log(`[mem] ${m.buffer.byteLength >> 20} MB, ${(window.__spike?.answers || []).length} answers`), 1000); return m; };
    WebAssembly.Memory.prototype = Real.prototype;
  });
  page.on("console", (m) => console.error((process.env.MEM_LOG ? (performance.now() / 1000).toFixed(2) + " " : "") + m.text().slice(0, process.env.GL_TRACE ? 4000 : 400)));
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
  if (process.env.GL_TRACE) await browser.contexts()[0].route("**/java.js", async (route) => {
    const r = await route.fetch();
    const { "content-length": _, "content-encoding": __, ...headers } = r.headers();
    // ("//": java.js begins with a "#!" line, which is only one at the very start.)
    await route.fulfill({ status: r.status(), headers, body: Buffer.concat([require("fs").readFileSync(path.join(__dirname, "gltrace.js")), Buffer.from("//"), await r.body()]) });
  });
  await page.goto(`http://127.0.0.1:${PORT}/snap/web/index.html?mode=restore&site=${url(site)}&snap=${at}warm.snap.gz&files=${at}warm.files&script=${at}${kind}.nrp`);
  const done = page.waitForFunction(() => window.__spike && window.__spike.done, null, { timeout: 360000 });
  if (await Promise.race([done.then(() => false), stopped])) { done.catch(() => {}); await browser.close(); process.exit(0); }
  const r = await page.evaluate(() => ({ code: window.__spike.code, error: window.__spike.error, answers: window.__spike.answers || [], pngs: window.pngs, lines: (window.__spike.lines || []).filter((l) => !l.includes("NRP {")).slice(-25) }));
  let n = 0;
  for (const a of r.answers) console.log("NRP " + JSON.stringify(a.pngSha256 ? { ...a, png: r.pngs[n++] } : a));
  console.error([`exit ${r.code} ${r.error || ""}`, ...r.lines].join("\n").slice(0, 6000));
  await browser.close();
  process.exit(r.code ? 1 : 0);
})().catch((e) => { console.error(e); process.exit(1); });
