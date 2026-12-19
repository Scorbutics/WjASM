// Where things are on this machine: local.env (KEY=VALUE lines, not committed; see local.env.example),
// then the environment, which wins. Used by the Node scripts, and by env.sh (node tools/env.js <key>).
//   APP             the Android app (its unit-test classpath: $APP/motu/android/build/classpath.txt, or CLASSPATH_FILE)
//   CLASSPATH_FILE  that classpath, one entry per line
//   WEBN            fonts and ICU data for native graphics (default: $APP/motu/android/build/web/native)
//   JVM_MOUNTS      host directories the JVM sees, comma-separated (default: computed, see mounts())
//   PLAYWRIGHT      the playwright module (default: require("playwright") from here)
//   CHEERPJ_URL     the CheerpJ page the comparison benches drive
"use strict";
const fs = require("fs");
const path = require("path");
const os = require("os");
const { execFileSync } = require("child_process");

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

const classpathFile = () => load().CLASSPATH_FILE || path.join(need("APP"), "motu/android/build/classpath.txt");
const classpath = () => fs.readFileSync(classpathFile(), "utf8").split("\n").map((l) => l.trim()).filter(Boolean);
const webn = () => load().WEBN || path.join(need("APP"), "motu/android/build/web/native");

// The host directories mounted into the JVM, at the same paths (the classpath and Robolectric's config use
// absolute ones): this repository, the app's repository, ~/.gradle and ~/.m2, and the directory of any
// classpath entry outside those.
function mounts() {
  if (load().JVM_MOUNTS) return process.env.JVM_MOUNTS.split(",").filter(Boolean);
  const app = need("APP");
  let appRoot = app;
  try { appRoot = execFileSync("git", ["-C", app, "rev-parse", "--show-toplevel"], { encoding: "utf8" }).trim(); } catch { /* not a repository */ }
  const roots = [ROOT, appRoot, path.join(os.homedir(), ".gradle"), path.join(os.homedir(), ".m2")];
  for (const e of fs.existsSync(classpathFile()) ? classpath() : []) {
    if (!roots.some((r) => e === r || e.startsWith(r + "/"))) roots.push(path.dirname(e));
  }
  return [...new Set(roots)];
}

function playwright() {
  return require(load().PLAYWRIGHT || "playwright");
}

module.exports = { ROOT, load, need, classpathFile, classpath, webn, mounts, playwright };

// node tools/env.js <APP|CLASSPATH_FILE|WEBN|JVM_MOUNTS|CHEERPJ_URL>: the value, for shell scripts.
if (require.main === module) {
  const key = process.argv[2];
  try {
    const v = key === "JVM_MOUNTS" ? mounts().join(",") : key === "CLASSPATH_FILE" ? classpathFile() : key === "WEBN" ? webn() : need(key);
    process.stdout.write(v + "\n");
  } catch (e) { console.error(e.message); process.exit(2); }
}
