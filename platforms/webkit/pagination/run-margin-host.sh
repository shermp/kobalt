#!/bin/bash
# Run on the host after the desktop target and private Qt runtime closure are prepared.
set -euo pipefail
root="$PWD"
build=${PAG3_HOST_BUILD:-desktop-linux}
tag=${PAG3_HOST_TAG:-host}
prefix=/dependency-cache/webkit-m0-native-b0ff50682b8215ee178a74943bdaf2648bdd9bd85d646406ee712343fb6b83ec/install
for variant in ${PAG3_HOST_VARIANTS:-body pages columns}; do
    renderer="$root/build/pag3/native-native/wpe-book-renderer"
    if [[ $variant == body ]]; then renderer="$root/build/pag3/native-control/wpe-book-renderer"; fi
    columns=0
    if [[ $variant == columns ]]; then columns=1; fi
    podman run --rm --pull=never --network=none --userns=keep-id \
        -v "$root:$root:rw" -v "$root/build/pag3/pag32/qt-runtime/zip:/usr/bin/zip:ro" \
        -v "$root/build/pag3/runtime/native/install:$prefix:ro" -w "$root" \
        -e KOBALT_WPE_SKIP_ZERO_GAP_FILL -e ASAN_OPTIONS=detect_leaks=0 -e LC_ALL=C.UTF-8 -e QT_QPA_PLATFORM=offscreen -e KOBALT_STRICT_MAIN_THREAD=1 -e G_DEBUG=fatal-criticals \
        -e LD_LIBRARY_PATH="${PAG3_HOST_PREFIX:-$root/build/pag3/runtime/native/install}/lib:$root/build/pag3/pag32/qt-runtime/lib" \
        -e QT_PLUGIN_PATH="$root/build/pag3/pag32/qt-runtime/plugins" \
        -e WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS=1 -e KOBALT_WPE_PAGINATION_LENGTH=auto \
        -e KOBALT_WPE_PAGINATION_PAD=1 -e KOBALT_WPE_PAGINATION_COLUMNS="$columns" \
        -e XDG_RUNTIME_DIR="$root/build/pag3/pag32/host-runtime" \
        662599b1c68c "build/$build/wpe-pag3-margin-host" "$renderer" "$root/build/pag3/pag32/$tag-$variant" \
        >"$root/build/pag3/pag32/$tag-$variant.log" 2>&1
    printf 'Host %s passed\n' "$variant"
done
