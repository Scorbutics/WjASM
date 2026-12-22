#!/usr/bin/env node
// The engine against HotSpot, and one build of it against another, on plain Java: no Android, no motu, no app.
// What the JIT is tuned on, so that nothing it does is for one program. See bench/README.md.
//
//   node bench/run.js [site]                          each workload on HotSpot (C1) and on the site
//   node bench/run.js <site> --vs <site2>             two builds, runs alternating
//   node bench/run.js <site> --vs-props "-Djit.x=…"   one build, with and without those properties
//     --group ops|programs (both)  --only <regex>  --rounds <n> (3)  --seconds <s> per workload (1)
//     --host c1,c2,int (c1)  --props "<properties for every engine run>"  --json <file>
//
// Every workload's checksum must be HotSpot's: a wrong answer fails the run (exit 1), whatever its speed.
// Exit 2: a run did not finish. Times are medians over the rounds; "±" is their half spread, and "*" marks a
// difference between two engines of more than twice that (and 5%).
"use strict";
const { spawnSync } = require("child_process"), fs = require("fs"), path = require("path");
const ROOT = path.resolve(__dirname, "..");
const argv = process.argv.slice(2), opt = {}, sites = [];
for (let i = 0; i < argv.length; i++) argv[i].startsWith("--") ? (opt[argv[i].slice(2)] = argv[++i]) : sites.push(argv[i]);
const site = path.resolve(sites[0] || path.join(ROOT, "out/snap-plain"));
const ROUNDS = +(opt.rounds || 3), SECONDS = opt.seconds || "1", GROUPS = (opt.group || "ops,programs").split(",");
// The host JVM: $JDK, else the build's own, else the boot JDK (the same release).
const JDK = path.join(process.env.JDK || ["build/host/images/jdk", "deps/jdk-27.0.1.1+4"].map((d) => path.join(ROOT, d)).find((d) => fs.existsSync(d + "/bin/javac")) || (console.error("no JDK 27: set JDK"), process.exit(2)), "bin"), CLASSES = path.join(ROOT, "build/bench");
const words = (s) => (s || "").split(/\s+/).filter(Boolean);
const median = (a) => { const s = [...a].sort((x, y) => x - y), m = s.length >> 1; return s.length % 2 ? s[m] : (s[m - 1] + s[m]) / 2; };

fs.rmSync(CLASSES, { recursive: true, force: true }); fs.mkdirSync(CLASSES, { recursive: true });
const src = fs.readdirSync(path.join(__dirname, "src")).map((f) => path.join(__dirname, "src", f));
if (spawnSync(path.join(JDK, "javac"), ["-d", CLASSES, ...src], { stdio: "inherit" }).status !== 0) process.exit(2);

const HOST = { c1: ["-XX:TieredStopAtLevel=1"], c2: [], int: ["-Xint"] };
const VM = ["-XX:+UseSerialGC", "-Xmx512m", "-Duser.language=en", "-Duser.country=US"];
const configs = [];
for (const h of (opt.host || "c1").split(",")) {
  if (!HOST[h]) { console.error(`--host: ${h}? (${Object.keys(HOST)})`); process.exit(2); }
  configs.push({ name: "HotSpot " + h.toUpperCase(), host: true, cmd: (g) => [path.join(JDK, "java"), [...HOST[h], ...VM, "-cp", CLASSES, "Bench", g, SECONDS]] });
}
const engine = (name, dir, props) => configs.push({ name, cmd: (g) => [process.execPath, [path.join(ROOT, "snap/jvm-node.js"), "run", dir, CLASSES, ...VM, "-Djit=true", "-Daot.off=true", ...words(opt.props), ...props, "-cp", "/work/host", "Bench", g, SECONDS]] });
engine(opt.vs ? path.basename(site) : "WjASM", site, []);
if (opt.vs) engine(path.basename(path.resolve(opt.vs)), path.resolve(opt.vs), []);
if (opt["vs-props"]) engine("with " + opt["vs-props"], site, words(opt["vs-props"]));

const got = {}, order = [], sums = {}; let bad = 0, failed = 0;  // got[config][workload] = { first: [], warm: [] }
for (let r = 0; r < ROUNDS; r++) for (const g of GROUPS) {
  // Alternating, and in the other order every other round: what drifts on the machine falls on all alike.
  for (const c of r % 2 ? [...configs].reverse() : configs) {
    const [cmd, args] = c.cmd(g);
    const out = spawnSync(cmd, [...args, ...(opt.only ? [opt.only] : [])], { encoding: "utf8", maxBuffer: 1 << 28, timeout: 30 * 60e3 });
    if (out.status !== 0) { failed++; console.error(`${c.name} ${g}: exit ${out.status ?? out.signal}\n${(out.stderr || "").split("\n").slice(-12).join("\n")}`); }
    for (const [, name, sum, first, warm] of (out.stdout || "").matchAll(/^BENCH (\S+) (\S+) (\S+) (\S+)/gm)) {
      const k = `${g}/${name}`;
      if (!order.includes(k)) order.push(k);
      ((sums[k] ??= {})[sum] ??= new Set()).add(c.name);
      const e = ((got[c.name] ??= {})[k] ??= { first: [], warm: [] });
      e.first.push(+first); e.warm.push(+warm);
    }
  }
}
for (const k of order) if (Object.keys(sums[k]).length > 1 || sums[k].UNSTABLE) { bad++; console.error(`WRONG ANSWER ${k}: ` + Object.entries(sums[k]).map(([s, c]) => `${s} (${[...c].join(", ")})`).join(" · ")); }

const names = configs.map((c) => c.name), base = names[0], mine = names[configs.findIndex((c) => !c.host)], other = configs.length > configs.findIndex((c) => !c.host) + 1 ? names[names.length - 1] : null;
const fmt = (x) => x === undefined ? "-" : x >= 100 ? x.toFixed(0) : x >= 10 ? x.toFixed(1) : x.toFixed(2);
const spread = (a) => (Math.max(...a) - Math.min(...a)) / 2 / median(a) * 100;
const result = {};
for (const g of GROUPS) for (const what of ["warm", "first"]) {
  const unit = what === "first" ? "ms" : g === "ops" ? "ns" : "ms", scale = what === "warm" && g === "programs" ? 1e6 : 1, logs = { [mine]: [], ...(other ? { [other]: [] } : {}) };
  const rows = [];
  for (const k of order.filter((k) => k.startsWith(g + "/"))) {
    const v = names.map((n) => got[n]?.[k]?.[what]), t = v.map((a) => a && median(a) / scale), at = names.indexOf(mine);
    if (t[0] && t[at]) logs[mine].push(Math.log(t[at] / t[0]));
    if (other && t[at] && t.at(-1)) logs[other].push(Math.log(t.at(-1) / t[at]));
    const noise = Math.max(...v.filter(Boolean).map(spread));
    rows.push([k.split("/")[1], ...t.map(fmt), t[0] && t[at] ? (t[at] / t[0]).toFixed(1) + "x" : "-", ...(other ? [((d) => (d > 0 ? "+" : "") + d.toFixed(0) + "%" + (ROUNDS > 1 && Math.abs(d) > Math.max(5, 2 * noise) ? " *" : ""))((t.at(-1) / t[at] - 1) * 100)] : []), ROUNDS > 1 ? "±" + noise.toFixed(0) + "%" : "-"]);
    ((result[k] ??= {})[what] = Object.fromEntries(names.map((n, i) => [n, t[i]])));
  }
  if (what === "warm") rows.sort((a, b) => parseFloat(b[names.length + 1]) - parseFloat(a[names.length + 1]));
  const geo = (a) => a.length ? Math.exp(a.reduce((x, y) => x + y, 0) / a.length) : NaN;
  console.log(`\n${g}, ${what === "warm" ? `warm (${unit}${g === "ops" ? " per operation" : " per run"})` : "first run (ms), from the interpreter"}`);
  const head = ["", ...names, `${mine} / ${base}`, ...(other ? [`${other} / ${mine}`] : []), "noise"], w = head.map((h, i) => Math.max(h.length, ...rows.map((r) => r[i].length)));
  for (const r of [head, ...rows]) console.log(r.map((c, i) => i ? c.padStart(w[i]) : c.padEnd(w[i])).join("  "));
  const d = other && (geo(logs[other]) - 1) * 100;
  console.log(`geometric mean: ${mine} takes ${geo(logs[mine]).toFixed(1)}x ${base}'s time` + (other ? `; ${other} takes ${Math.abs(d).toFixed(1)}% ${d > 0 ? "more" : "less"} than ${mine}` : ""));
}
if (opt.json) fs.writeFileSync(opt.json, JSON.stringify({ date: new Date().toISOString(), rounds: ROUNDS, seconds: +SECONDS, configs: names, result }, null, 1));
if (failed) { console.error(`\n${failed} run(s) did not finish`); process.exit(2); }
console.log(bad ? `\n${bad} workload(s) with a WRONG ANSWER` : `\n${order.length} workloads, every answer HotSpot's`);
process.exit(bad ? 1 : 0);
