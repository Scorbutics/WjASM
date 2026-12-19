# Sourced by the shell scripts: this machine's paths, from local.env (tools/env.js).
WJ="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
APP=${APP:-$(node "$WJ/tools/env.js" APP)} || exit 2
export APP
CLASSPATH_FILE=$(node "$WJ/tools/env.js" CLASSPATH_FILE) || exit 2
WEBN=$(node "$WJ/tools/env.js" WEBN) || exit 2
export JVM_MOUNTS=${JVM_MOUNTS:-$(node "$WJ/tools/env.js" JVM_MOUNTS)}
