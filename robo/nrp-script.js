#!/usr/bin/env node
// NRP messages for the Phase 2 run, one per line: hello, then PeopleList mounted with the two seeds
// android-hello's evidence declares (people-list.evidence.ts), built from the app's own sample group
// (app/src/main/res/raw/sample_group.json), then shutdown. FRAME=png asks for a frame (default none:
// semantics only, as Phase 2 asks).
//   node robo/nrp-script.js <android-hello root> [repeat=1] > script.nrp
//   node robo/nrp-script.js <root> warm  > warm.nrp     hello, mount seed 0, then !snapshot
//   node robo/nrp-script.js <root> after > after.nrp    after a restore: seed 1, seed 0, shutdown
"use strict";
const fs = require("fs");
const path = require("path");
const [root, repeat = "1"] = process.argv.slice(2);
const sample = JSON.parse(fs.readFileSync(path.join(root, "app/src/main/res/raw/sample_group.json"), "utf8"));
const target = "dev.example.hello.PeopleListKt.PeopleList";
const seeds = [{ members: sample.members }, { members: sample.members, me: "ben" }];
const frame = process.env.FRAME || "none";
const mount = (seq, seed) => ({ type: "mount", seq, slot: "people", target, seed, frame });
if (repeat === "warm") {
  process.stdout.write([{ type: "hello", seq: 1 }, mount(2, seeds[0])].map((m) => JSON.stringify(m)).join("\n") + "\n!snapshot\n");
  process.exit(0);
}
if (repeat === "after") {
  // Sequence numbers go on from the warm script's.
  process.stdout.write([mount(3, seeds[1]), mount(4, seeds[0]), { type: "shutdown", seq: 5 }].map((m) => JSON.stringify(m)).join("\n") + "\n");
  process.exit(0);
}
let seq = 0;
const out = [{ type: "hello", seq: ++seq }];
for (let r = 0; r < Number(repeat); r++) for (const seed of seeds) out.push(mount(++seq, seed));
out.push({ type: "shutdown", seq: ++seq });
process.stdout.write(out.map((m) => JSON.stringify(m)).join("\n") + "\n");
