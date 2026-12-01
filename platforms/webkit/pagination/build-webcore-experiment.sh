#!/bin/bash
# Run inside the WPE tools SDK with the private recovered runtime mounted at its original build prefix.
set -euo pipefail
entry=/dependency-cache/webkit-m0-native-b0ff50682b8215ee178a74943bdaf2648bdd9bd85d646406ee712343fb6b83ec
case ${1:-screen-margins} in
screen-margins)
    name=wpe-screen-page-margins-experiment
    other=wpe-pagination-invalidation-experiment
    output=/work/build/pag3/pag31/margins-runtime
    ;;
zero-gap-background)
    name=wpe-zero-gap-background-experiment
    other=wpe-pagination-profile-experiment
    output=/work/build/pag3/pag35/zero-gap-native-untraced
    ;;
pagination-profile)
    name=wpe-pagination-profile-experiment
    other=wpe-screen-page-margins-experiment
    output=/work/build/pag3/pag35/profile-native
    ;;
pagination-invalidation)
    name=wpe-pagination-invalidation-experiment
    other=wpe-screen-page-margins-experiment
    output=/work/build/pag3/pag34/fragments-runtime
    ;;
*) exit 2 ;;
esac
output=${PAG3_WEBKIT_OUTPUT:-$output}
if [[ $name == wpe-pagination-profile-experiment || $name == wpe-zero-gap-background-experiment ]]; then
    if [[ -e $output ]]; then
        echo 'Preserve the existing runtime; select a fresh PAG3_WEBKIT_OUTPUT' >&2
        exit 2
    fi
fi
patch_file=/work/dependencies/webkit/patches/$name.patch
other_patch=/work/dependencies/webkit/patches/$other.patch
if patch --dry-run -R -p1 -d "$entry/sources/wpewebkit" < "$other_patch" >/dev/null 2>&1; then
    echo 'Use a private source state with only the selected WebCore experiment' >&2
    exit 2
fi
# The recovered build already includes the PAG2 API patch. Keep proofs independent.
if patch --dry-run -R -p1 -d "$entry/sources/wpewebkit" < "$patch_file" >/dev/null 2>&1; then
    echo "$name already applied"
else
    patch --forward -p1 -d "$entry/sources/wpewebkit" < "$patch_file"
fi
targets=(WebKit)
if [[ $name == wpe-pagination-profile-experiment ]]; then targets+=(WebProcess NetworkProcess); fi
cmake --build "$entry/webkit" --parallel 2 --target "${targets[@]}"
mkdir -p "$output"
if [[ ! -d "$output/lib" ]]; then cp -a --reflink=auto "$entry/install/lib" "$output/"; fi
cp -a --reflink=auto "$entry/webkit/lib/"libWPEWebKit-2.0.so* "$output/lib/"
sha256sum "$entry/install/lib/libWPEWebKit-2.0.so.1" "$output/lib/libWPEWebKit-2.0.so.1"
