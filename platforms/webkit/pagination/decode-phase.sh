#!/bin/sh
# Decode a stopped little-endian WPE WebProcess's mmap log.
set -eu
test "$#" = 1
input=$1
test "$(wc -c <"$input")" -eq 524288
printf 'process\tevent\tnavigation\tthread\tdepth\tstart_us\tend_us\tcpu_or_detail_elapsed_us\tvalue\n'
pid=${input##*/phase.}
pid=${pid%.bin}
od -An -v -tu8 -w64 "$input" | awk -v pid="$pid" '
BEGIN {
    split("ProcessReady NavigationStart SchemeRequest SchemeResponse SchemeData SchemeComplete LoadCommitted LoadFinished XHTMLInput DOMContentLoaded DocumentClose CSSParse StyleResolve RenderTreeCommit FrameLayout FullLayout SubtreeLayout FullLayoutScheduled SubtreeLayoutScheduled MulticolLayout ColumnHeight PaginationRelayout ImageDecode RenderingUpdate Snapshot SnapshotPaint LayoutDependencyRetry IntermediatePaint ColumnOverflow MediaQueries PageStyle PaginationSet PaginationBackground", names, " ")
    split("InlineLayout LinePagination WidowRestart TextWidth FontSelection HarfBuzz", detail, " ")
    for (i in detail)
        names[i + 39] = detail[i]
}
$1 != 0 {
    if (NF != 8 || !($1 in names) || $5 > $6)
        exit 2
    printf "%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n", pid, names[$1], $2, $3, $4, $5, $6, $7, $8
    ++loaded
}
END {
    if (!loaded || loaded == 8192)
        exit 3
}'
