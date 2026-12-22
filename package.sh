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
# java.text's and java.time's languages (dates, numbers, currencies). All of the JDK's add 28 MB to every
# page; these are the widely used ones. LOCALES=en,fr,... chooses others.
LOCALES="${LOCALES:-en,ar,bg,bn,ca,cs,da,de,el,es,et,fa,fi,fr,he,hi,hr,hu,id,it,ja,ko,lt,lv,ms,nb,nl,no,pl,pt,ro,ru,sk,sl,sr,sv,th,tr,uk,ur,vi,zh}"
mkdir -p "$OUT"
cp "$S/build/wasm/images/static-jdk/bin/java" "$OUT/java.js"
node "$S/snap/patch-glue.js" "$OUT/java.js" # fixes to the generated glue (see the file)
cp "$S/build/wasm/images/static-jdk/bin/java.wasm" "$OUT/java.wasm"
rm -rf "$IMG"
# java.desktop (java.awt.*, javax.imageio: Android's and other UIs' host classes), which the wasm build does
# not make: the host JDK's classes, configuration and notices, without its natives, as a wasm32 module.
if [[ ",$EXTRA," == *",java.desktop,"* && -z "${JMODS_EXTRA:-}" ]]; then
  D="$S/build/desktop-jmod"; H="$S/build/host/images/jdk/bin"
  if [[ ! -f "$D/java.desktop.jmod" ]]; then
    rm -rf "$D" && mkdir -p "$D/x"
    (cd "$D/x" && "$H/jmod" extract "$S/build/host/images/jmods/java.desktop.jmod")
    "$H/jmod" create --class-path "$D/x/classes" --config "$D/x/conf" --legal-notices "$D/x/legal" \
      --module-version "$("$H/java" -version 2>&1 | sed -n 's/.*version "\([^"]*\)".*/\1/p')" \
      --target-platform linux-wasm32 "$D/java.desktop.jmod"
    rm -rf "$D/x"
  fi
  JMODS_EXTRA="$D"
fi
"$S/build/host/images/jdk/bin/jlink" --module-path "$S/build/wasm/images/jmods${JMODS_EXTRA:+:$JMODS_EXTRA}" \
  --add-modules "$MODULES" --strip-debug --no-man-pages --no-header-files "--include-locales=$LOCALES" \
  --output "$IMG"
python3 "$S/browser-jvm/port/pack_jdk.py" "$IMG" "$OUT/jdk.bundle.gz"
# Checksums (snap/integrity.js), then read back from disk, not the page cache: files written when the
# disk was full read back fine from the cache and damaged from disk later.
(cd "$OUT" && sha256sum java.js java.wasm jdk.bundle.gz > SHA256SUMS && sync java.js java.wasm jdk.bundle.gz SHA256SUMS)
python3 -c 'import os,sys
for f in sys.argv[1:]:
    fd=os.open(f,os.O_RDONLY); os.posix_fadvise(fd,0,0,os.POSIX_FADV_DONTNEED); os.close(fd)' "$OUT"/java.js "$OUT"/java.wasm "$OUT"/jdk.bundle.gz
(cd "$OUT" && sha256sum --quiet -c SHA256SUMS) || { echo "package.sh: $OUT does not read back as written (disk?)" >&2; exit 1; }
ls -la "$OUT"
