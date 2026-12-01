#!/bin/bash
# Called through profile.cmake's cross-worktree performance lock.
set -euo pipefail
label=${1:?Pass a fresh label}
arch=${2:?Pass native or arm}
root="$PWD/build/pag3"
out="$root/${PAG3_PROFILE_STAGE:-pag35}/$label"
[[ ${PAG3_PROFILE_STAGE:-pag35} =~ ^pag3[56]$ ]]
skipDefault=${KOBALT_WPE_SKIP_ZERO_GAP_FILL:-}
[[ ! -e "$out" ]]
probe=${PAG3_PROFILE_PROBE:-$root/native-control/wpe-footprint-probe}
[[ -x "$probe" ]]
mkdir -p "$out"
exec 9>"$root/benchmark.lock"
flock -n 9
export WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS=1
export KOBALT_WPE_EARLY_APPEARANCE=text KOBALT_WPE_COLD_SOURCE_BATCH=1 KOBALT_WPE_COLD_FIRST_SOURCE_BATCH=1
export KOBALT_WPE_IMAGE_DECODE=all KOBALT_WPE_COLD_VISIBLE_LINKS=0 KOBALT_WPE_PERF=1
export KOBALT_WPE_PAGINATION_LENGTH=auto KOBALT_WPE_PAGINATION_PAD=1 KOBALT_WPE_PAGINATION_TRACE=0
export LD_LIBRARY_PATH="${PAG3_PROFILE_NATIVE_PREFIX:-$root/pag35/profile-native}/lib"
export WEBKIT_EXEC_PATH="${PAG3_PROFILE_NATIVE_PREFIX:-$root/pag35/profile-native}/libexec/wpe-webkit-2.0"
export WEBKIT_INJECTED_BUNDLE_PATH="$root/runtime/native/install/lib/wpe-webkit-2.0/injected-bundle"
export PAG3_ARM_BUNDLE="${PAG3_ARM_BUNDLE:-$root/runtime/arm-profile-bundle}"
printf 'arch=%s cpus=%s\n' "$arch" "${KOBALT_PERF_CPUS:-unknown}" >"$out/method.txt"
run() {
    local fixture=$1 variant=$2 trial=$3 mode=$4
    local caseDir="$out/$fixture-$variant-$trial-$mode"
    mkdir -p -m700 "$caseDir/runtime" "$caseDir/phases"
    export XDG_RUNTIME_DIR="$caseDir/runtime" XDG_CACHE_HOME="$caseDir/cache"
    unset KOBALT_WPE_PHASE_DIR KOBALT_WPE_PHASE_DETAIL KOBALT_WPE_SKIP_ZERO_GAP_FILL
    if [[ -n $skipDefault ]]; then export KOBALT_WPE_SKIP_ZERO_GAP_FILL=$skipDefault; fi
    if [[ $mode == fill ]]; then unset KOBALT_WPE_SKIP_ZERO_GAP_FILL; fi
    if [[ $mode == skip ]]; then export KOBALT_WPE_SKIP_ZERO_GAP_FILL=1; fi
    if [[ $mode != off ]]; then export KOBALT_WPE_PHASE_DIR="$caseDir/phases"; fi
    if [[ $mode == detail ]]; then export KOBALT_WPE_PHASE_DETAIL=1; fi
    export KOBALT_PAG3_VARIANT=native KOBALT_WPE_PAGINATION_COLUMNS=0
    local renderer="${PAG3_RENDERER_ROOT:-$root}/$arch-native/wpe-book-renderer"
    if [[ $variant == control ]]; then
        renderer="${PAG3_RENDERER_ROOT:-$root}/$arch-control/wpe-book-renderer"
        export KOBALT_PAG3_VARIANT=control
    fi
    if [[ $variant == optimized ]]; then export KOBALT_WPE_SKIP_ZERO_GAP_FILL=1; fi
    if [[ $variant == columns ]]; then export KOBALT_WPE_PAGINATION_COLUMNS=1; fi
    if [[ $arch == arm ]]; then renderer="$PWD/platforms/webkit/pagination/arm-renderer.sh"; fi
    mkfifo "$caseDir/pipe"
    cat "$caseDir/pipe" 9>&- >"$caseDir/trace" &
    local collector=$! status=0
    local arguments=(--cold "${PAG3_PROFILE_FIXTURE_ROOT:-$root/recovered/pag2/fixtures}/$fixture" --source-pages)
    if [[ ${PAG3_PROFILE_SCENARIO:-cold} == preview ]]; then
        arguments=(long); export KOBALT_WPE_PROBE_FLOW=1
    fi
    timeout 120 "$probe" "$renderer" "${arguments[@]}" \
        9>&- >"$caseDir/log" 2>"$caseDir/pipe" || status=$?
    wait "$collector"
    unlink "$caseDir/pipe"
    printf '%s\n' "$status" >"$caseDir/status"
    printf '%s %s status=%s\n' "$arch" "${caseDir##*/}" "$status"
    [[ $status == 0 ]]
    if [[ $mode != off ]]; then
        shopt -s nullglob
        local files=("$caseDir"/phases/phase.*.bin)
        local expected=1 first=1
        if [[ ${PAG3_PROFILE_SCENARIO:-cold} == preview ]]; then expected=3; fi
        [[ ${#files[@]} == "$expected" ]]
        : >"$caseDir/webkit.tsv"
        for file in "${files[@]}"; do
            bash platforms/webkit/pagination/decode-phase.sh "$file" >"$file.tsv"
            if [[ $first == 1 ]]; then cat "$file.tsv" >>"$caseDir/webkit.tsv"; first=0
            else tail -n +2 "$file.tsv" >>"$caseDir/webkit.tsv"; fi
        done
    fi
}
for trial in $(seq 1 "${PAG3_PROFILE_TRIALS:-3}"); do
    order=(control pages columns)
    if [[ ${PAG3_PROFILE_STAGE:-pag35} == pag36 ]]; then
        order=(control pages columns optimized)
        if [[ $trial == 2 ]]; then order=(columns optimized control pages); fi
        if [[ $trial == 3 ]]; then order=(optimized columns pages control); fi
    else
        if [[ $trial == 2 ]]; then order=(pages columns control); fi
        if [[ $trial == 3 ]]; then order=(columns control pages); fi
    fi
    read -r -a modes <<< "${PAG3_PROFILE_MODES:-off coarse}"
    if [[ $trial == 2 ]]; then
        reversed=(); for ((index=${#modes[@]}-1; index>=0; --index)); do reversed+=("${modes[index]}"); done
        modes=("${reversed[@]}")
    fi
    for fixture in ${PAG3_PROFILE_FIXTURES:-short-flow long-flow}; do
        for variant in ${PAG3_PROFILE_VARIANTS:-${order[*]}}; do
            for mode in "${modes[@]}"; do run "$fixture" "$variant" "$trial" "$mode"; done
        done
    done
done
