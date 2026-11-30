#!/bin/bash
# Run in the existing native WPE tools SDK after building wpe-pag3-media.
set -euo pipefail
root="$PWD/build/pag3"
label=${1:-stock}
out="$root/pag31/$label"
[[ ! -e "$out" ]]
mkdir -p -m 700 "$out/runtime"
export XDG_RUNTIME_DIR="$out/runtime" XDG_CACHE_HOME="$out/cache"
export LD_LIBRARY_PATH="${PAG3_MEDIA_PREFIX:-$root/runtime/native/install}/lib"
export WEBKIT_EXEC_PATH="$root/runtime/native/install/libexec/wpe-webkit-2.0"
export WEBKIT_INJECTED_BUNDLE_PATH="$root/runtime/native/install/lib/wpe-webkit-2.0/injected-bundle"
export WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS=1
for variant in ${PAG3_MEDIA_VARIANTS:-a c}; do
    timeout 70 "$root/native-native/wpe-pag3-media" "$variant" \
        "$PWD/platforms/webkit/pagination/media-fixture.xhtml" \
        >"$out/$variant.jsonl" 2>"$out/$variant.trace"
done
