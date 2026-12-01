#!/bin/bash
# Reuse the spread probe's transitions, isolated world and snapshot path.
set -euo pipefail
root="$PWD/build/pag3"
out="$root/pag34/${1:?Pass a fresh cohort label}"
[[ ! -e "$out" ]]
mkdir -p -m700 "$out/runtime"
export XDG_RUNTIME_DIR="$out/runtime" XDG_CACHE_HOME="$out/cache"
export LD_LIBRARY_PATH="${PAG3_CORRECTNESS_PREFIX:-$root/runtime/native/install}/lib"
export WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS=1
export PAG3_SPREAD_BODY_AXIS=1
for fixture in ${PAG3_CORRECTNESS_FIXTURES:-before-page after-page before-column after-column legacy legacy-after legacy-inside inside inside-page widows widows-last left-right nested image svg table fixed positioned positioned-partial partial page-style flow}; do
    for direction in ${PAG3_CORRECTNESS_DIRECTIONS:-ltr}; do
        for variant in body pages columns; do
            mode=c
            unset PAG3_COLUMN_BREAKS
            if [[ $variant == body ]]; then mode=a; fi
            if [[ $variant == columns ]]; then export PAG3_COLUMN_BREAKS=1; fi
            export PAG3_SPREAD_PNG="$out/$fixture-$direction-$variant.png"
            timeout 65 "$root/native-native/wpe-pag3-spreads" "$mode" \
                "$PWD/platforms/webkit/pagination/correctness-probe.js" "$direction" "$fixture" \
                >"$out/$fixture-$direction-$variant.jsonl" \
                2>"$out/$fixture-$direction-$variant.trace"
        done
    done
done
