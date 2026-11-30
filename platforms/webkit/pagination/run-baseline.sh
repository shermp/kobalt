#!/bin/bash
# Baseline reproduction; run serially in the WPE tools SDK.
set -euo pipefail
mode=${1:?Pass correctness, geometry or performance}
arch=${2:?Pass native or arm}
root="$PWD/build/pag3"
fixtures="$root/recovered/pag2/fixtures"
out="$root/results/$mode-$arch"
if [[ -e "$out" ]]; then
    echo "Preserve or move existing results before rerunning: $out" >&2
    exit 2
fi
mkdir -p "$out"
# Prevent concurrent timing sessions in this worktree.
exec 9>"$root/benchmark.lock"
flock -n 9
export WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS=1
export KOBALT_WPE_EARLY_APPEARANCE=text KOBALT_WPE_COLD_SOURCE_BATCH=1 KOBALT_WPE_COLD_FIRST_SOURCE_BATCH=1
export KOBALT_WPE_IMAGE_DECODE=all KOBALT_WPE_COLD_VISIBLE_LINKS=0 KOBALT_WPE_PERF=1
export LD_LIBRARY_PATH="$root/runtime/native/install/lib"
export WEBKIT_EXEC_PATH="$root/runtime/native/install/libexec/wpe-webkit-2.0"
export WEBKIT_INJECTED_BUNDLE_PATH="$root/runtime/native/install/lib/wpe-webkit-2.0/injected-bundle"
export XDG_CACHE_HOME="$out/cache"
export XDG_RUNTIME_DIR="$out/runtime"
mkdir -p -m 700 "$XDG_RUNTIME_DIR"
failed=0
run() {
    local fixture=$1 variant=$2 trial=$3 pad=${4:-1} status=0
    local fifo="$out/trace-pipe"
    local renderer="$root/$arch-control/wpe-book-renderer" label="$fixture-$variant-$trial-pad$pad"
    export KOBALT_PAG3_VARIANT=control KOBALT_WPE_PAGINATION_COLUMNS=0
    if [[ $variant != control ]]; then
        renderer="$root/$arch-native/wpe-book-renderer"
        export KOBALT_PAG3_VARIANT=native
    fi
    if [[ $variant == columns ]]; then export KOBALT_WPE_PAGINATION_COLUMNS=1; fi
    if [[ $arch == arm ]]; then renderer="$PWD/platforms/webkit/pagination/arm-renderer.sh"; fi
    export XDG_CACHE_HOME="$out/cache-$label" XDG_RUNTIME_DIR="$out/runtime-$label"
    mkdir -p -m 700 "$XDG_RUNTIME_DIR"
    mkfifo "$fifo"
    cat "$fifo" 9>&- >"$out/$label.trace" &
    local collector=$!
    KOBALT_WPE_PAGINATION_LENGTH=auto KOBALT_WPE_PAGINATION_PAD=$pad \
        KOBALT_WPE_PAGINATION_TRACE=$([[ $mode == performance ]] && echo 0 || echo 1) \
        timeout 60 "$root/native-control/wpe-footprint-probe" "$renderer" \
        --cold "$fixtures/$fixture" --source-pages 9>&- >"$out/$label.log" 2>"$fifo" || status=$?
    wait "$collector"
    unlink "$fifo"
    printf '%s %s %s status=%s\n' "$mode" "$arch" "$label" "$status" | tee -a "$out/status.txt"
    # Unpadded positioned-overflow failure is the known PAG2 negative control.
    if [[ $pad == 1 && $status != 0 ]]; then failed=1; fi
    if [[ $pad == 0 ]] && { [[ $status != 1 ]] || ! grep -q 'Scroll position or script policy mismatch' "$out/$label.trace"; }; then
        failed=1
    fi
}
case "$arch" in native|arm) ;; *) exit 2 ;; esac
case "$mode" in
performance)
    for trial in 1 2 3; do
        order=(control pages columns)
        if [[ $trial == 2 ]]; then order=(pages columns control); fi
        if [[ $trial == 3 ]]; then order=(columns control pages); fi
        for fixture in ${PAG3_FIXTURES:-short long images}; do
            for variant in "${order[@]}"; do run "$fixture" "$variant" "$trial"; done
        done
    done
    ;;
correctness)
    for fixture in long rtl links images tail-ltr tail-rtl; do
        for variant in control pages columns; do run "$fixture" "$variant" 1; done
    done
    run tail-ltr pages 1 0
    run tail-rtl pages 1 0
    ;;
geometry)
    [[ $arch == native ]] || exit 2
    for fixture in forced-page-ltr partial-ltr tail-ltr wide-overflow vertical-rl-ltr; do
        file="$root/recovered/pag2/geometry/fixtures/$fixture.xhtml"
        if [[ $fixture == tail-ltr ]]; then file="$fixtures/$fixture/chapter0.xhtml"; fi
        for variant in control pages columns; do
            arm=c
            if [[ $variant == control ]]; then arm=a; fi
            PAG3_RTL=$([[ $fixture == vertical-rl-ltr ]] && echo 1 || echo 0) \
                PAG3_COLUMN_BREAKS=$([[ $variant == columns ]] && echo 1 || echo 0) \
                timeout 25 "$root/native-native/wpe-pag3-geometry" "$arm" "$file" 1440 1920 9>&- \
                >"$out/$fixture-$variant.json" 2>"$out/$fixture-$variant.count" || failed=1
        done
    done
    ;;
*) exit 2 ;;
esac
exit "$failed"
