#!/bin/sh
# Run inside the WPE tools SDK after building wpe-pag3-spreads.
set -eu
baseline=${1:?Pass baseline runtime prefix}
candidate=${2:?Pass candidate runtime prefix}
out=${3:?Pass a fresh output directory}
test ! -e "$out"
mkdir -m 700 "$out"
export WEBKIT_EXEC_PATH="$candidate/libexec/wpe-webkit-2.0"
export WEBKIT_INJECTED_BUNDLE_PATH="$candidate/lib/wpe-webkit-2.0/injected-bundle"
export WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS=1 PAG4_PAINT_PROBE=1
unset KOBALT_WPE_SKIP_ZERO_GAP_FILL
for treatment in baseline candidate; do
    prefix=$baseline
    if [ "$treatment" = candidate ]; then prefix=$candidate; fi
    export LD_LIBRARY_PATH="$prefix/lib"
    for alpha in opaque transparent; do
        unset PAG4_TRANSPARENT_VIEW
        if [ "$alpha" = transparent ]; then export PAG4_TRANSPARENT_VIEW=1; fi
        for fixture in opaque dark transparent translucent opacity transform clip legacyClip reflection mask filter radius hidden blend contain image textClip short; do
            label=$treatment-$alpha-$fixture
            run=$(mktemp -d "$out/profile.XXXXXX")
            export XDG_RUNTIME_DIR="$run" XDG_CACHE_HOME="$run/cache"
            # The probe changes viewport, page length, gap and first/final spread.
            timeout 65 build/pag3/native-native/wpe-pag3-spreads c \
                "$PWD/platforms/webkit/pagination/paint-probe.js" ltr "$fixture" \
                >"$out/$label.jsonl" 2>"$out/$label.trace"
            # Only the mktemp profile created by this run is removed.
            find "$run" -depth -delete
        done
    done
done
