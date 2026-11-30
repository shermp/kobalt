#!/bin/bash
# Build through the desktop presets, and stage the prepared SDK runtime for the WPE tools image.
set -euo pipefail
root="$PWD"
common=$(git rev-parse --path-format=absolute --git-common-dir)
sdk=$(sh platforms/sdk-image.sh linux)
cache=${KOBALT_DEPENDENCY_CACHE:?Pass the shared dependency cache path}
preset=${PAG3_HOST_PRESET:-linux}
case "$preset" in linux|linux-sanitize) ;; *) exit 2 ;; esac
build=desktop-$preset
mkdir -p "$root/build/pag3/pag32" "$root/build/pag3/tools"
podman run --rm --pull=never --network=none --userns=keep-id \
    -v "$root:$root:rw" -v "$common:$common:ro" -v "$cache:/dependency-cache:ro" \
    -e KOBALT_DEPENDENCY_CACHE=/dependency-cache -w "$root/platforms/desktop" "$sdk" \
    bash -c 'cmake --preset "$1" && cmake --build "../../build/$2" --target wpe-pag3-margin-host --parallel 2' \
    bash "$preset" "$build"
# Qt is copied, never rebuilt. The image's external runtime closure is staged
# alongside it because the WPE tools image has its own application libraries.
podman run --rm --pull=never --network=none --userns=keep-id -v "$root:$root:rw" -w "$root" "$sdk" \
    bash -c '
    out=build/pag3/pag32/qt-runtime
    mkdir -p "$out/plugins"
    cp -a --reflink=auto "$QT_PATH/lib" "$out/"
    cp -a --reflink=auto "$QT_PATH/plugins/platforms" "$out/plugins/"
    cp -L /usr/bin/zip "$out/zip"
    cp /usr/bin/ninja build/pag3/tools/ninja
    { ldd "build/$1/wpe-pag3-margin-host"; ldd "$QT_PATH/plugins/platforms/libqoffscreen.so"; } >"$out/ldd.txt"
    awk "/=> \\/.* / {print \$3}" "$out/ldd.txt" | sort -u | while read -r library; do
        case "$library" in /opt/Qt/*|*/libc.so.*|*/libm.so.*|*/libstdc++.*|*/libgcc_s.*|*/libpthread.*|*/libdl.*|*/librt.*) continue ;; esac
        cp -L "$library" "$out/lib/${library##*/}"
    done' bash "$build"
podman image inspect "$sdk" --format '{{.Id}} {{.RepoDigests}}' >build/pag3/pag32/qt-runtime/sdk.txt
mkdir -p -m700 build/pag3/pag32/host-runtime
