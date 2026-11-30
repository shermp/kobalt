#!/bin/bash
# Native WPE tools SDK; the private runtime must also be mounted at its compiled helper prefix.
set -euo pipefail
root="$PWD/build/pag3"
export LD_LIBRARY_PATH="${PAG3_MARGIN_PREFIX:-$root/runtime/native/install}/lib"
export WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS=1 G_DEBUG=fatal-criticals
for strategy in ${PAG3_MARGIN_STRATEGIES:-viewport css clone}; do
    for variant in ${PAG3_MARGIN_VARIANTS:-a c}; do
        out="$root/pag32/$strategy-$variant${PAG3_MARGIN_LABEL_SUFFIX:-}"
        [[ ! -e "$out" ]]
        mkdir -p -m700 "$out/runtime"
        export XDG_RUNTIME_DIR="$out/runtime" XDG_CACHE_HOME="$out/cache"
        export PAG3_MARGIN_STRATEGY=$strategy
        timeout 70 "$root/native-native/wpe-pag3-media" "$variant" \
            "$PWD/platforms/webkit/pagination/margins-fixture.xhtml" \
            "$PWD/platforms/webkit/pagination/margins-probe.js" \
            >"$out/data.jsonl" 2>"$out/trace.log"
        printf '%s %s complete\n' "$strategy" "$variant"
    done
done
