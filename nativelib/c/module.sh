#!/usr/bin/env bash
# Option C: a lifted library (lift.sh's PREFIX.lib.bc) as a WebAssembly module that rt/modules.inc loads while the program runs.
#   module.sh PREFIX OUT.wasm BITCODE...    (a large library in the parts split.cpp or pieces.cpp made; -O2, OPT: another level;
#                                            JOBS: 3)
# SO: the .so it was translated from, recorded in the module (stamp.py): the loader refuses it beside another one.
# IMAGE: the rebased .so (lift.sh's PREFIX.so), for a module without its ELF (tools/pieces.cpp): stamp.py records the difference.
# COLD=MAIN.wasm: the bitcode is a cold module of pieces.cpp, whose main module is MAIN.wasm.
# What it may import is rt/exports.txt: the program exports those, whatever the libraries; a cold module, also the main
# module's variables (GOT.mem).
set -euo pipefail
command -v emcc > /dev/null || source "$HOME/emsdk/emsdk_env.sh" > /dev/null 2>&1
LD=$(dirname "$(dirname "$(command -v emcc)")")/bin/wasm-ld
N=$(cd "$(dirname "$0")" && pwd)
p=$1 out=$2 x=() o=(); shift 2
if [[ -n ${COLD:-} ]]; then
  x+=("--export=${p}_ecv_cold_vmas" "--export=${p}_ecv_cold_ptrs")
else
  for s in base elf elf_size link ecv_fun_vmas ecv_fun_ptrs ecv_block_address_{array_size,ptrs_array,vmas_array,size_array,fn_vma_array}; do x+=("--export=${p}_$s"); done
  x+=("--export-if-defined=${p}_ecv_cov")  # (tools/rebias with ECV_COVERAGE=1)
fi
make_object() { [[ $2 -nt $1 ]] || emcc -pthread "${OPT:--O2}" -fPIC -Wno-override-module -c "$1" -o "$2"; }
export -f make_object; export OPT
for bc; do o+=("$out.${#o[@]}.o"); done
for ((i = 1; i <= $#; i++)); do printf '%s\0' "${!i}" "${o[i - 1]}"; done | xargs -0 -n 2 -P "${JOBS:-3}" bash -c 'make_object "$@"' _
"$LD" --experimental-pic -shared -Bsymbolic --no-entry --shared-memory --import-memory --unresolved-symbols=import-dynamic "${x[@]}" "${o[@]}" -o "$out"
node - "$out" "$N/rt/exports.txt" "${COLD:+${p}_}" <<'JS'
const fs = require('fs'), [file, list, main] = process.argv.slice(2), given = new Set(fs.readFileSync(list, 'utf8').split(/\s+/));
const own = ['memory', '__indirect_function_table', '__memory_base', '__table_base'];
const bad = WebAssembly.Module.imports(new WebAssembly.Module(fs.readFileSync(file)))
  .filter((i) => !(main && i.module == 'GOT.mem' && i.name.startsWith(main))).map((i) => i.name)
  .filter((n) => !own.includes(n) && !given.has(n));
if (bad.length) { console.error(`${file}: needs ${bad.join(', ')}: not in rt/exports.txt`); process.exit(1); }
JS
[[ -z ${SO:-} ]] || python3 "$N/stamp.py" "$out" "$SO" ${IMAGE:+--image "$IMAGE"} ${COLD:+--main "$COLD"}
