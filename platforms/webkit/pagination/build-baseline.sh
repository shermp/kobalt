#!/bin/bash
# Run inside the existing WPE tools SDK, with the shared dependency cache mounted.
set -euo pipefail
arch=${1:?Pass native or arm}
root="$PWD/build/pag3"
case "$arch" in
native)
    prefix="$root/runtime/native/install"
    export PKG_CONFIG_PATH="$prefix/lib/pkgconfig"
    options=()
    ;;
arm)
    prefix="$root/runtime/arm/install"
    glib=(/dependency-cache/webkit-fw4-glib-eeb*/install)
    text=(/dependency-cache/webkit-fw4-text-cfeb*/install)
    runtime=(/dependency-cache/webkit-fw4-runtime-7b6*/install)
    export PKG_CONFIG_PATH=
    export PKG_CONFIG_LIBDIR="$prefix/lib/pkgconfig:${runtime[0]}/lib/pkgconfig:${text[0]}/lib/pkgconfig:${glib[0]}/lib/pkgconfig"
    options=(-DCMAKE_TOOLCHAIN_FILE="$PWD/dependencies/webkit/fw4-toolchain.cmake"
        -DKOBALT_WEBKIT_TOOLCHAIN="${glib[0]%/install}/sources/kobov4/arm-kobov4-linux-gnueabihf"
        "-DKOBALT_WEBKIT_PREFIX=$prefix;${runtime[0]};${text[0]};${glib[0]}"
        -DKOBALT_WEBKIT_EMBEDDED_GLIB=ON)
    ;;
*) exit 2 ;;
esac
# Relocate only the private copies of generated pkg-config metadata.
old_prefix=$(sed -n 's/^prefix=//p' "$prefix/lib/pkgconfig/wpe-webkit-2.0.pc")
for pc in "$prefix"/lib/pkgconfig/*.pc; do
    sed -i "s|$old_prefix|$prefix|g" "$pc"
done
for variant in control native; do
    control=ON
    if [[ $variant == native ]]; then control=OFF; fi
    out="$root/$arch-$variant"
    cmake -G Ninja -S platforms/webkit -B "$out" "${options[@]}" \
        -DCMAKE_BUILD_TYPE=Release "-DCMAKE_CXX_FLAGS_RELEASE=-O1 -DNDEBUG" -UKOBALT_WPE_NATIVE_PAGINATION_EXPERIMENT -DKOBALT_WPE_BODY_COLUMN_CONTROL="$control" -DKOBALT_WPE_PAGINATION_CONTROLS=ON \
        >"$root/$arch-$variant-configure.log" 2>&1
    targets=(wpe-book-renderer wpe-footprint-probe)
    if [[ $arch == native && $variant == native ]]; then targets+=(wpe-pag3-summary wpe-pag3-geometry wpe-location-check wpe-renderer wpe-renderer-smoke wpe-retained-fixture); fi
    cmake --build "$out" --parallel 2 --target "${targets[@]}" \
        >"$root/$arch-$variant-build.log" 2>&1
    printf 'Built %s %s\n' "$arch" "$variant"
done
