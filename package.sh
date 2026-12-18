#!/usr/bin/env bash
# Packages a wasm JDK build as browser-jvm's //:site does, for run-node.js:
#   out/<name>/java.js, java.wasm, jdk.bundle.gz
# The jlink module set and options are those of browser-jvm's //:jdk_image.
#   package.sh <name> [extra modules,comma,separated]
set -euo pipefail
S="$(cd "$(dirname "$0")" && pwd)"
NAME="$1"; EXTRA="${2:-}"
OUT="$S/out/$NAME"; IMG="$S/build/image-$NAME"
MODULES=java.base,java.compiler,java.instrument,java.logging,java.management,java.naming,java.net.http,java.prefs,java.scripting,java.sql,java.sql.rowset,java.transaction.xa,java.xml,java.xml.crypto,jdk.charsets,jdk.compiler,jdk.crypto.ec,jdk.httpserver,jdk.jartool,jdk.jdeps,jdk.jshell,jdk.localedata,jdk.net,jdk.unsupported,jdk.zipfs
[[ -n "$EXTRA" ]] && MODULES="$MODULES,$EXTRA"
mkdir -p "$OUT"
cp "$S/build/wasm/images/static-jdk/bin/java" "$OUT/java.js"
cp "$S/build/wasm/images/static-jdk/bin/java.wasm" "$OUT/java.wasm"
rm -rf "$IMG"
"$S/build/host/images/jdk/bin/jlink" --module-path "$S/build/wasm/images/jmods${JMODS_EXTRA:+:$JMODS_EXTRA}" \
  --add-modules "$MODULES" --strip-debug --no-man-pages --no-header-files --include-locales=en \
  --output "$IMG"
python3 "$S/browser-jvm/port/pack_jdk.py" "$IMG" "$OUT/jdk.bundle.gz"
ls -la "$OUT"
