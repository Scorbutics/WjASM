#!/usr/bin/env bash
# build/robo-page.jar (PAGE=1): motu's page transport with its natives in Java (robo/page-patches), so
# frames leave the JVM raw (see PageBridge.java). Separate from robo-direct.jar: rebuilding that one
# would change a file every existing snapshot holds open.
set -euo pipefail
S="$(cd "$(dirname "$0")/.." && pwd)"
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
"$S/build/host/images/jdk/bin/javac" --release 11 -nowarn -d "$T" $(find "$S/robo/page-patches" -name '*.java')
"$S/build/host/images/jdk/bin/jar" --create --date=2010-01-01T00:00:02Z --file "$S/build/robo-page.jar.tmp" -C "$T" .
mv -f "$S/build/robo-page.jar.tmp" "$S/build/robo-page.jar"
unzip -l "$S/build/robo-page.jar" | tail -1
