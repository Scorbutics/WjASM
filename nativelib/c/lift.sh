#!/usr/bin/env bash
# Option C: translate one arm64 .so into an LLVM bitcode module loadable anywhere in a wasm memory.
#   lift.sh in.so PREFIX LINK [ENTRY_SYMBOL]  ->  $W/PREFIX.lib.bc (and PREFIX.so, PREFIX.funcs, PREFIX.bc)
# LINK: a high, distinctive link address (e.g. 0x7e5700000000); see tools/rebias.cpp.
set -euo pipefail
N=$(cd "$(dirname "$0")" && pwd)
B=$N/../../build/nativelib/c
E=$B/elfconv/build
W=${W:-$B/work}
mkdir -p "$W"
in=$1 p=$2 link=$3 entry=${4:-JNI_OnLoad}
rm -f "$W/$p.bc" "$W/$p.lib.bc"  # a failed lift must not leave an earlier run's output to be used
python3 "$N/rebase.py" "$in" "$W/$p.so" "$link" "$entry"
python3 "$N/funcs.py" "$W/$p.so" > "$W/$p.funcs"
python3 "$N/eh.py" "$W/$p.so" "$W/$p.funcs" > "$W/$p.eh"
span=$(readelf -lW "$W/$p.so" | python3 -c "import sys; print(hex(max(int(l.split()[2],16)+int(l.split()[5],16) for l in sys.stdin if l.split()[:1]==['LOAD']) - $link))")
ECV_LIBRARY=1 ECV_FUNCS="$W/$p.funcs" ECV_REENTRY="$W/$p.eh" "$N/jammy.sh" "$E/lifter/elflift" --arch aarch64 --bc_out "$W/$p.bc" \
  --target_elf "$W/$p.so" --dbg_fun_vma 0 --bitcode_path "$E/backend/remill/lib/Arch/AArch64/Runtime/aarch64.bc" \
  --target_arch x86_64 --float_exception 0 --norm_mode 1 --fork_emulation 0 2>&1 | grep -v '^I[0-9]' || true
"$N/jammy.sh" "$B/tools/rebias" "$W/$p.bc" "$W/$p.lib.bc" "$p" "$link" "$span" "$W/$p.so" "$W/$p.eh"
