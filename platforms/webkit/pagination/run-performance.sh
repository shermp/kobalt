#!/bin/sh
# Standalone target run: identical ELFs on physical FW4 and the FW4 test host.
# Payload layout is bundle/{lib,fonts,fonts.conf,bin,libexec}, fixtures/, probe.
set -eu
stage=${1:?Pass payload directory}
out=${2:?Pass fresh results directory}
probe=${PAG3_PERFORMANCE_PROBE:-probe}
case "$probe" in probe|probe-isolated) ;; *) exit 2 ;; esac
[ ! -e "$out" ]
mkdir -p "$out"
export WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS=1
export KOBALT_WPE_EARLY_APPEARANCE=text KOBALT_WPE_COLD_SOURCE_BATCH=1 KOBALT_WPE_COLD_FIRST_SOURCE_BATCH=1
export KOBALT_WPE_IMAGE_DECODE=all KOBALT_WPE_COLD_VISIBLE_LINKS=0 KOBALT_WPE_PERF=1
export KOBALT_WPE_PAGINATION_LENGTH=auto KOBALT_WPE_PAGINATION_PAD=1 KOBALT_WPE_PAGINATION_TRACE=0
export KOBALT_WPE_PROBE_LAYOUT_SEQUENCE=1
unset KOBALT_WPE_PHASE_DIR KOBALT_WPE_PHASE_DETAIL
nickel=$(pidof nickel || :)
{ uname -a; cat /proc/meminfo; cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null || :; } >"$out/machine.txt"
printf '%s\n' "$nickel" >"$out/nickel-before"
run() {
    fixture=$1 variant=$2 trial=$3 layout=$4
    caseDir="$out/$fixture-$variant-$trial-$layout"
    mkdir -p "$caseDir"
    scratch=$(mktemp -d /tmp/kobalt-pag36.XXXXXX)
    chmod 700 "$scratch"
    export XDG_RUNTIME_DIR="$scratch" XDG_CACHE_HOME="$scratch/cache"
    export XDG_DATA_HOME="$scratch/data" XDG_CONFIG_HOME="$scratch/config"
    # The probe owns spread geometry in the production wire; keep the old override
    # for historical PAG3 payloads whose probe/renderer pair predates that wire.
    export KOBALT_WPE_PROBE_COLUMNS=auto KOBALT_WPE_PROBE_GAP=24
    export KOBALT_WPE_SPREAD_PAGES=auto KOBALT_WPE_PROBE_LANDSCAPE=0
    if [ "$layout" = spread ]; then export KOBALT_WPE_SPREAD_PAGES=auto KOBALT_WPE_PROBE_LANDSCAPE=1; fi
    export KOBALT_WPE_PAGINATION_COLUMNS=0
    unset KOBALT_WPE_SKIP_ZERO_GAP_FILL
    renderer="$stage/bundle/libexec/native"
    case "$variant" in
        control) renderer="$stage/bundle/libexec/control" ;;
        columns) export KOBALT_WPE_PAGINATION_COLUMNS=1 ;;
        optimized) export KOBALT_WPE_SKIP_ZERO_GAP_FILL=1 ;;
    esac
    mkfifo "$scratch/pipe"
    cat "$scratch/pipe" >"$caseDir/trace" &
    collector=$!
    status=0
    timeout 180 "$stage/bundle/libexec/$probe" "$renderer" --cold "$stage/fixtures/$fixture" --source-pages >"$caseDir/log" 2>"$scratch/pipe" || status=$?
    wait "$collector"
    rm -f "$scratch/pipe"
    printf '%s\n' "$status" >"$caseDir/status"
    # Delete only this run's isolated tmpfs profile; retain all failure evidence.
    case "$scratch" in /tmp/kobalt-pag36.*) find "$scratch" -depth -delete ;; *) exit 2 ;; esac
    printf '%s %s %s %s status=%s\n' "$fixture" "$variant" "$trial" "$layout" "$status"
    [ "$status" = 0 ]
}
for trial in ${PAG3_PERFORMANCE_TRIALS:-1 2 3}; do
    case "$trial" in
        1) order='control pages columns optimized' ;;
        2) order='columns optimized control pages' ;;
        3) order='optimized columns pages control' ;;
    esac
    for layout in ${PAG3_PERFORMANCE_LAYOUTS:-single spread}; do
        for fixture in ${PAG3_PERFORMANCE_FIXTURES:-long-flow alice moby-dick}; do
            for variant in ${PAG3_PERFORMANCE_VARIANTS:-$order}; do
                run "$fixture" "$variant" "$trial" "$layout"
            done
        done
    done
done
printf '%s\n' "$(pidof nickel || :)" >"$out/nickel-after"
[ "$(cat "$out/nickel-after")" = "$nickel" ]
