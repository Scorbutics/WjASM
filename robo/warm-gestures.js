#!/usr/bin/env node
// What every page does and a recorded tour may lack, added to a snapshot's tour, so that its classes are
// loaded (Robolectric rewrites each one as it loads) and its code compiled before the snapshot: a drag up
// and down and a fling once the app has settled, and at the end the app launched again over the running
// one, as a page does when it opens, with the same gestures. Nothing here depends on the app.
//   node robo/warm-gestures.js <tour.nrp> > <tour with gestures.nrp>      env SIZE=720x1280 (the display)
"use strict";
const fs = require("fs");
const [W, H] = (process.env.SIZE || "720x1280").split("x").map(Number);
const lines = fs.readFileSync(process.argv[2], "utf8").split("\n").filter((l) => l.trim());
const last = lines.length && lines[lines.length - 1].startsWith("!") ? lines.pop() : null; // !snapshot
const tour = lines.map((l) => JSON.parse(l));
const at = tour.findIndex((m) => m.type === "app" && m.action === "launch");
if (at < 0) { console.error("no launch in the tour: nothing added"); process.exit(1); }
const launch = tour[at];
let settled = at + 1;
while (settled < tour.length && tour[settled].type === "tick") settled++;
const times = tour.map((m) => m.t).filter((t) => t !== undefined);
const observe = launch.observe ? { observe: launch.observe } : {};
const tick = (dtMs) => ({ type: "tick", dtMs, slot: launch.slot });

// One finger from y0 to y1 in `steps` frames of 16 ms, then `rest` frames.
function drag(t, y0, y1, steps, rest) {
  const x = Math.round(W / 2), y = (i) => Math.round(y0 + ((y1 - y0) * i) / steps), out = [];
  const finger = (m, at) => out.push({ type: "app", action: "pointer", ...m, t: at, ...observe, slot: launch.slot });
  finger({ phase: "down", id: 1, x, y: y(0) }, t);
  for (let i = 1; i <= steps; i++) { finger({ phase: "move", pointers: [{ id: 1, x, y: y(i) }] }, t + 16 * i); out.push(tick(16)); }
  finger({ phase: "up", id: 1, x, y: y(steps) }, t + 16 * steps);
  for (let i = 0; i < rest; i++) out.push(tick(16));
  return out;
}
const gestures = (t) => [...drag(t, H * 0.7, H * 0.35, 40, 20), ...drag(t + 1500, H * 0.35, H * 0.7, 40, 20), ...drag(t + 3000, H * 0.7, H * 0.4, 6, 60)];
const G = 6000; // ms a set of gestures takes
const shifted = tour.slice(settled).map((m) => (m.t === undefined ? m : { ...m, t: m.t + G }));
const t0 = times.length ? Math.min(...times) : G, t1 = times.length ? Math.max(...times) + G : 2 * G;
const all = [...tour.slice(0, settled), ...gestures(t0), ...shifted, ...Array.from({ length: 4 }, () => tick(100)),
  { ...launch }, ...Array.from({ length: 12 }, () => tick(16)), ...gestures(t1 + 2000), { type: "app", action: "state", picture: true, ...observe, slot: launch.slot }];
all.forEach((m, i) => { delete m.seq; m.seq = i + 1; });
process.stdout.write(all.map((m) => JSON.stringify(m)).join("\n") + "\n" + (last ? last + "\n" : ""));
