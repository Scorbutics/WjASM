// Where things are on this machine: local.env (KEY=VALUE lines, not committed; see local.env.example),
// then the environment, which wins. Used by the Node scripts, and by shell ones (node tools/env.js <key>).
//   JVM_MOUNTS      host directories the JVM sees, comma-separated (default: this checkout, ~/.gradle, ~/.m2)
//   PLAYWRIGHT      the playwright module (default: require("playwright") from here)
"use strict";
const fs = require("fs");
const path = require("path");
const os = require("os");

const ROOT = path.resolve(__dirname, "..");

function load() {
  const f = path.join(ROOT, "local.env");
  if (fs.existsSync(f)) {
    for (const line of fs.readFileSync(f, "utf8").split("\n")) {
      const m = /^\s*([A-Z_][A-Z0-9_]*)\s*=\s*(.*?)\s*$/.exec(line);
      if (m && process.env[m[1]] === undefined) process.env[m[1]] = m[2].replace(/^["']|["']$/g, "").replace(/^~(?=\/)/, os.homedir());
    }
  }
  return process.env;
}

function need(key) {
  const v = load()[key];
  if (!v) throw new Error(`${key} is not set: put it in ${path.join(ROOT, "local.env")} (see local.env.example)`);
  return v;
}

// The host directories mounted into the JVM, at the same paths (a classpath names absolute ones): this
// checkout, and the build tools' caches of jars, unless JVM_MOUNTS says. What runs on it adds its own.
function mounts() {
  if (load().JVM_MOUNTS) return process.env.JVM_MOUNTS.split(",").filter(Boolean);
  return [ROOT, path.join(os.homedir(), ".gradle"), path.join(os.homedir(), ".m2")];
}

function playwright() {
  return require(load().PLAYWRIGHT || "playwright");
}

module.exports = { ROOT, load, need, mounts, playwright };

// node tools/env.js <JVM_MOUNTS|other key>: the value, for shell scripts.
if (require.main === module) {
  const key = process.argv[2];
  try {
    const v = key === "JVM_MOUNTS" ? mounts().join(",") : need(key);
    process.stdout.write(v + "\n");
  } catch (e) { console.error(e.message); process.exit(2); }
}
