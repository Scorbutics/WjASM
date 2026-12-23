#!/usr/bin/env node
// snap/web/ahead.js in a browser, against a slow server: every page read must be the file's, however far the
// background fetching has come, and each case must have gone the way it says (a few seconds).
//   node snap/test-ahead/run.js
"use strict";
const http = require("http"), fs = require("fs"), path = require("path"), assert = require("assert");
const { chromium } = require(process.env.PLAYWRIGHT || "playwright");
const PG = 4096, SIZE = 641 * PG - 3000; // the last page is not whole
const file = Buffer.alloc(SIZE); for (let i = 0; i < SIZE; i++) file[i] = (i * 31 + (i >> 12) * 7) & 0xff;
const pageOf = (n) => Buffer.concat([file.subarray(n * PG, n * PG + PG)], PG);
let delay = 0, asked = [], open = 0, most = 0, broken = 0, short = false;
const server = http.createServer((req, res) => {
  const head = { "Cross-Origin-Opener-Policy": "same-origin", "Cross-Origin-Embedder-Policy": "require-corp" };
  if (req.url === "/") return res.writeHead(200, { ...head, "Content-Type": "text/html" }).end('<!DOCTYPE html><script src="/ahead.js"></script>');
  if (req.url === "/ahead.js") return res.writeHead(200, { ...head, "Content-Type": "text/javascript" }).end(fs.readFileSync(path.join(__dirname, "../web/ahead.js")));
  const m = /^\/list\/part\.(\d+)$/.exec(req.url);
  if (!m) return res.writeHead(404, head).end();
  asked.push(+m[1]); most = Math.max(most, ++open);
  setTimeout(() => {
    open--;
    if (broken-- > 0) return res.destroy();
    const bytes = Buffer.concat(parts[m[1]].runs.flatMap(([, first, n]) => Array.from({ length: n }, (_, i) => pageOf(first + i))));
    res.writeHead(200, head).end(short ? bytes.subarray(1) : bytes);
  }, delay);
});
// Two runs a part, from both ends of the file.
const parts = Array.from({ length: 20 }, (_, i) => ({ url: "part." + i, runs: [[0, i * 16, 16], [0, 625 - i * 16, 16]] }));

(async () => {
  await new Promise((r) => server.listen(0, "127.0.0.1", r));
  const browser = await chromium.launch(), page = await browser.newPage(), url = `http://127.0.0.1:${server.address().port}`;
  // Starts on a fresh page, waits `after` ms, reads the pages in one synchronous stretch, as a program held by a read does.
  const run = async (name, { after = 0, read, untilDone = false, patience, breakWorker = false }) => {
    asked = []; most = 0;
    await page.goto(url);
    const got = await page.evaluate(async ({ parts, size, after, read, untilDone, patience, breakWorker }) => {
      if (breakWorker) { const W = Worker; window.Worker = function () { return new W("/none.js"); }; }
      const a = HostAhead.start({ files: [{ path: "/a/b.jar", size }], parts }, location.origin + "/list/x.json", { parallel: 4, patience });
      await new Promise((r) => setTimeout(r, after));
      while (untilDone && a.info.doneAt === null) await new Promise((r) => setTimeout(r, 5));
      const pages = read.map((n) => { const p = a.page("/a/b.jar", n); return p && Array.from(p); });
      return { pages, own: a.info.asked, info: a.info, other: a.page("/a/other.jar", 0), beyond: a.page("/a/b.jar", 5000) };
    }, { parts, size: SIZE, after, read, untilDone, patience, breakWorker });
    assert.equal(got.other, null); assert.equal(got.beyond, null);
    got.right = got.pages.filter((p, i) => Array.isArray(p) && Buffer.from(p).equals(pageOf(read[i]))).length;
    got.none = got.pages.filter((p) => p === null).length;
    console.log(`${name}: ${got.right} of ${read.length} pages right, ${got.own} asked by the page, ${got.info.waits} waited for (${got.info.waitMs} ms), at most ${most} requests at once`);
    return got;
  };
  const every = Array.from({ length: 641 }, (_, i) => i).filter((n) => n !== 320); // the one page in no part
  delay = 20;
  let r = await run("all of it here already", { read: every, untilDone: true });
  assert.deepEqual([r.right, r.own, r.info.waits, most, asked.length], [640, 0, 0, 4, 20]); // in parallel, each once
  assert.equal((await run("a page of no part", { read: [320] })).none, 1);
  delay = 300;
  r = await run("read while it is coming", { after: 100, read: [0, 17, 640] });
  assert.equal(r.right, 3); assert.equal(r.own, 0); assert.ok(r.info.waits >= 1);
  r = await run("read before it is begun", { after: 100, read: [300, 340] });
  assert.equal(r.right, 2); assert.equal(r.own, 1); assert.equal(asked.filter((p) => p === 18).length, 1); // both in one part
  r = await run("no byte for longer than the page waits", { after: 100, read: [0, 17], patience: 50 });
  assert.equal(r.none, 2); assert.equal(r.info.waits, 1); // null: the caller asks for its pages as it did before
  delay = 0; broken = 3;
  r = await run("three connections broken off", { read: every, untilDone: true });
  assert.equal(r.right + r.none, 640); assert.ok(r.none <= 32); // never a wrong page
  short = true;
  assert.equal((await run("parts that are not what the list says", { read: [0, 300], untilDone: true })).none, 2);
  short = false;
  r = await run("no worker", { after: 200, read: [0, 300], breakWorker: true });
  assert.equal(r.right, 2); assert.equal(r.own, 2);
  await browser.close(); server.close();
  console.log("ahead: every page the file's");
})().catch((e) => { console.error(e); process.exit(1); });
