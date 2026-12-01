#!/bin/sh
# Temporary renderer selection for an owned book; never installs a reader package.
set -eu
action=${1:?Pass mount, start, finish, or unmount}
stage=${2:?Pass the owned Forma payload directory}
shift 2
case "$stage" in *[!a-zA-Z0-9/_.-]*) exit 2 ;; esac
case "$stage" in /mnt/onboard/.adds/kobalt/cache/.pag36-*) ;; *) exit 2 ;; esac
app=/mnt/onboard/.adds/kobalt
launcher=$app/wpe/run
backup=$app/wpe/.pag36-original-run
active=$app/active-session.json
diag=$app/diagnostics/events.jsonl
closed() {
    test ! -e "$active"
    ! pidof control native WPEWebProcess WPENetworkProcess >/dev/null
}
case "$action" in
mount)
    closed
    test ! -e "$backup"
    test ! -e "$stage/live-ui"
    ui=$(mktemp -d /tmp/kobalt-pag36-ui.XXXXXX)
    cp "$launcher" "$backup"
    sha256sum "$launcher" >"$ui/original.sha256"
    printf '%s\n' "$ui" >"$stage/live-ui"
    printf '%s\n' "$stage" >"$ui/stage"
    cat >"$ui/live-run" <<'RUN'
#!/bin/sh
set -eu
# The binding lives at the installed pathname; its original remains alongside it.
app=/mnt/onboard/.adds/kobalt
stage=/mnt/onboard/.adds/kobalt/cache/.pag36-69809669
ui=$(cat "$stage/live-ui")
if ! read -r variant layout result profile <"$ui/config"; then
    exec "$app/wpe/.pag36-original-run" "$@"
fi
unset LD_PRELOAD KOBALT_WPE_PHASE_DIR KOBALT_WPE_PHASE_DETAIL KOBALT_WPE_SKIP_ZERO_GAP_FILL
export XDG_RUNTIME_DIR="$profile" XDG_CACHE_HOME="$profile/cache" XDG_CONFIG_HOME="$profile/config" XDG_DATA_HOME="$profile/data" TMPDIR="$profile"
export KOBALT_WPE_PERF=1 KOBALT_WPE_PAGINATION_LENGTH=auto KOBALT_WPE_PAGINATION_PAD=1 KOBALT_WPE_PAGINATION_TRACE=0
export KOBALT_WPE_PAGINATION_COLUMNS=0 KOBALT_WPE_SPREAD_PAGES=1
if [ "$layout" = spread ]; then export KOBALT_WPE_SPREAD_PAGES=2; fi
renderer="$stage/bundle/libexec/native"
case "$variant" in
    control) renderer="$stage/bundle/libexec/control" ;;
    columns) export KOBALT_WPE_PAGINATION_COLUMNS=1 ;;
    optimized) export KOBALT_WPE_SKIP_ZERO_GAP_FILL=1 ;;
    pages) ;;
    *) exit 2 ;;
esac
exec "$renderer" "$@" 2>"$profile/trace.fifo"
RUN
    # Keep the runner relocatable without changing the installed launcher's bytes.
    sed -i "s|^stage=/mnt/onboard/.adds/kobalt/cache/.pag36-69809669$|stage=$stage|" "$ui/live-run"
    chmod 755 "$ui/live-run"
    mount -o bind "$ui/live-run" "$launcher"
    pidof nickel >"$ui/nickel-before"
    ;;
start)
    closed
    label=$1 variant=$2 layout=$3
    case "$label" in ''|*[!a-z0-9-]*) exit 2 ;; esac
    case "$variant" in control|pages|columns|optimized) ;; *) exit 2 ;; esac
    case "$layout" in single|spread) ;; *) exit 2 ;; esac
    ui=$(cat "$stage/live-ui")
    result=$stage/live/$label
    test ! -e "$result"
    mkdir -p "$result"
    profile=$(mktemp -d /tmp/kobalt-pag36-live.XXXXXX)
    chmod 700 "$profile"
    mkfifo "$profile/trace.fifo"
    cat "$profile/trace.fifo" >"$result/trace" 2>"$result/collector-errors" </dev/null &
    printf '%s\n' "$!" >"$result/collector"
    printf '%s\n' "$profile" >"$result/profile"
    wc -l <"$diag" >"$result/diag-offset"
    stat -c '%i' "$diag" >"$result/diag-inode"
    printf '%s %s %s %s\n' "$variant" "$layout" "$result" "$profile" >"$ui/config"
    ;;
finish)
    closed
    ui=$(cat "$stage/live-ui")
    label=$1
    case "$label" in ''|*[!a-z0-9-]*) exit 2 ;; esac
    result=$stage/live/$label
    test -s "$result/trace"
    first=$(( $(cat "$result/diag-offset") + 1 ))
    if [ "$(stat -c '%i' "$diag")" = "$(cat "$result/diag-inode")" ]; then
        tail -n "+$first" "$diag" >"$result/events.jsonl"
    else
        test "$(stat -c '%i' "$diag.previous")" = "$(cat "$result/diag-inode")"
        tail -n "+$first" "$diag.previous" >"$result/events.jsonl"
        cat "$diag" >>"$result/events.jsonl"
    fi
    rm -f "$ui/config"
    test "$(cat "$ui/nickel-before")" = "$(pidof nickel)"
    ;;
unmount)
    closed
    ui=$(cat "$stage/live-ui")
    umount "$launcher"
    sha256sum -c "$ui/original.sha256"
    rm -f "$backup"
    case "$ui" in /tmp/kobalt-pag36-ui.*) find "$ui" -depth -delete ;; *) exit 2 ;; esac
    rm -f "$stage/live-ui"
    ;;
*) exit 2 ;;
esac
