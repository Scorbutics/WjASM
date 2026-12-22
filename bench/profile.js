#!/usr/bin/env node
// Where one workload's time goes: the functions that take it (V8's sampling profiler, over every thread), and
// what compiled code asked of the VM (-Djit.stats). Proportions, not timings: run.js times.
//   node bench/profile.js <site> <ops|programs> <workload regex> [--seconds 3] [--top 25] [--props "..."]
// The VM's own functions have names only in a site linked with SNAP_EXTRA_LDFLAGS=--profiling-funcs; the
// others show as wasm-function[n].
"use strict";
const { spawnSync } = require("child_process"), fs = require("fs"), os = require("os"), path = require("path");
if (process.env.PROFILE_STATS) {  // as jvm-node.js's plugin: the counts, when the program ends
  module.exports = (api) => {
    process.on("exit", () => {
      const M = api.Module, p = M._jit_stats_text(+process.env.PROFILE_STATS) >>> 0, mem = new Uint8Array(M.wasmMemory.buffer);
      let e = p; while (mem[e]) e++;
      fs.writeSync(1, "STATS\n" + Buffer.from(mem.slice(p, e)).toString("utf8"));
    });
  };
  return;
}
const ROOT = path.resolve(__dirname, ".."), argv = process.argv.slice(2), opt = {}, pos = [];
for (let i = 0; i < argv.length; i++) argv[i].startsWith("--") ? (opt[argv[i].slice(2)] = argv[++i]) : pos.push(argv[i]);
const [site, group, only] = pos, top = +(opt.top || 25);
const dir = fs.mkdtempSync(path.join(os.tmpdir(), "jitprof-")), classes = path.join(dir, "classes");
const jdk = process.env.JDK || path.join(ROOT, "deps/jdk-27.0.1.1+4"), src = path.join(ROOT, "bench/src");
if (spawnSync(jdk + "/bin/javac", ["-d", classes, ...fs.readdirSync(src).map((f) => path.join(src, f))], { stdio: "inherit" }).status) process.exit(2);
const props = (opt.props || "").split(/\s+/).filter(Boolean);
const r = spawnSync(process.execPath, ["--cpu-prof", "--cpu-prof-dir=" + dir, "--cpu-prof-interval", "500", path.join(ROOT, "snap/jvm-node.js"), "run", site, classes,
  "-XX:+UseSerialGC", "-Xmx512m", "-Djit=true", "-Daot.off=true", "-Djit.names=true", "-Djit.stats=true", ...props, "-cp", "/work/host", "Bench", group, opt.seconds || "3", only],
  { encoding: "utf8", maxBuffer: 1 << 28, env: { ...process.env, JVM_PLUGIN: __filename, PROFILE_STATS: String(top) } });
const self = new Map(); let total = 0;
for (const f of fs.readdirSync(dir).filter((f) => f.endsWith(".cpuprofile"))) {
  const p = JSON.parse(fs.readFileSync(path.join(dir, f), "utf8")), names = new Map(p.nodes.map((n) => [n.id, n.callFrame.functionName || "(anonymous)"]));
  // Only the threads that ran compiled Java; the rest mostly wait (V8 samples a futex wait as running).
  const java = (p.samples || []).filter((id) => /^J /.test(names.get(id))).length;
  if (java < (p.samples || []).length / 100) continue;
  (p.samples || []).forEach((id, i) => {
    const n = names.get(id), t = p.timeDeltas[i];
    if (/^\((idle|program|root)\)$/.test(n) || t <= 0) return;
    self.set(n, (self.get(n) || 0) + t); total += t;
  });
}
fs.rmSync(dir, { recursive: true, force: true });
console.log((r.stdout || "").replace(/STATS[\s\S]*/, "").trim());
if (r.status !== 0) console.log(`exit ${r.status}\n${(r.stderr || "").slice(-1500)}`);
console.log(`\nself time, ${(total / 1e6).toFixed(1)} s in all`);
for (const [n, t] of [...self].sort((a, b) => b[1] - a[1]).slice(0, top)) console.log(`${(t / total * 100).toFixed(1).padStart(5)}%  ${n}`);
console.log("\n" + ((r.stdout || "").split("STATS\n")[1] || "no counts").trim());
