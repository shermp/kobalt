#!/bin/bash
# Run in the existing native WPE tools SDK, with the private helper prefix mounted.
set -euo pipefail
root="$PWD/build/pag3"
out="${PAG3_SPREAD_OUTPUT:-$root/pag33/${1:-stock}}"
[[ ! -e "$out" ]]
mkdir -p -m 700 "$out/runtime"
export XDG_RUNTIME_DIR="$out/runtime" XDG_CACHE_HOME="$out/cache"
export LD_LIBRARY_PATH="${PAG3_SPREAD_PREFIX:-$root/runtime/native/install}/lib"
export WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS=1
for fixture in ${PAG3_SPREAD_FIXTURES:-fixed flow}; do
    for direction in ${PAG3_SPREAD_DIRECTIONS:-ltr rtl vertical-rl vertical-lr}; do
        for variant in ${PAG3_SPREAD_VARIANTS:-body pages columns}; do
            mode=c
            unset PAG3_COLUMN_BREAKS
            if [[ $variant == body ]]; then mode=a; fi
            if [[ $variant == columns ]]; then export PAG3_COLUMN_BREAKS=1; fi
            export PAG3_SPREAD_PNG="$out/$fixture-$direction-$variant.png"
            timeout 65 "$root/native-native/wpe-pag3-spreads" "$mode" \
                "$PWD/platforms/webkit/pagination/spreads-probe.js" "$direction" "$fixture" \
                >"$out/$fixture-$direction-$variant.jsonl" \
                2>"$out/$fixture-$direction-$variant.trace"
        done
    done
done
