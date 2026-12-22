// PipeProbe's plugin (JVM_PLUGIN of snap/jvm-node.js): at "ready", a snapshot (mode snapshot) or its line.
"use strict";
module.exports = (api) => ({
  stdin: true,
  start() { if (api.mode === "restore") api.push("go\n"); },
  line(text) {
    if (text.trim() !== "ready") return;
    if (api.mode === "snapshot") api.snapshot().then(() => api.exit(0), (e) => { console.error(e); api.exit(1); });
    else api.push("go\n");
  },
});
