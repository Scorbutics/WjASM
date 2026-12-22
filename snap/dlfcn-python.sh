#!/usr/bin/env bash
# EMSDK_PYTHON for a MAIN_MODULE link (build.sh): browser-jvm's gen_dlfcn.py runs as dlfcn_dylink.py's,
# anything else (emscripten's own tools) as it is.
if [[ "${1:-}" == */port/gen_dlfcn.py ]]; then exec "$WJASM_PYTHON" "$(dirname "$0")/dlfcn_dylink.py" "$@"; fi
exec "$WJASM_PYTHON" "$@"
