// serve.mjs DIR CHROME [FLAG...]: opens DIR/index.html in headless Chrome, keeps what the page posts, ends at "done".
import http from "node:http"; import fs from "node:fs"; import os from "node:os"; import path from "node:path"; import { spawn } from "node:child_process";
const [dir, chrome, ...flags] = process.argv.slice(2), profile = fs.mkdtempSync(path.join(os.tmpdir(), "glprobe-"));
const types = { ".html": "text/html", ".js": "text/javascript", ".wasm": "application/wasm" };
let child;
const end = (code) => { child?.kill(); setTimeout(() => { fs.rmSync(profile, { recursive: true, force: true, maxRetries: 5 }); process.exit(code); }, 500); };
const server = http.createServer((q, s) => {
  const name = path.basename(q.url.split("?")[0]) || "index.html";
  if (q.method === "POST") {
    const b = []; q.on("data", (x) => b.push(x)); q.on("end", () => {
      s.end(); const d = Buffer.concat(b);
      if (name === "log") { console.log(d.toString()); if (/^(done|FAILED|error:|stderr: (pthread_create|Aborted|ecv))/.test(d.toString())) end(d.toString() === "done" ? 0 : 1); }
      else fs.writeFileSync(path.join(dir, name), d);
    }); return;
  }
  const f = path.join(dir, name);
  if (!fs.existsSync(f)) { s.statusCode = 404; s.end(); return; }
  s.writeHead(200, { "content-type": types[path.extname(f)] ?? "application/octet-stream", "cross-origin-opener-policy": "same-origin", "cross-origin-embedder-policy": "require-corp" });
  s.end(fs.readFileSync(f));
}).listen(0, "127.0.0.1", () => {
  child = spawn(chrome, ["--headless=new", `--user-data-dir=${profile}`, "--no-first-run", "--disable-extensions", ...flags, `http://127.0.0.1:${server.address().port}/`], { stdio: "ignore" });
});
setTimeout(() => { console.log("no answer in 60 s"); end(1); }, 60000);
