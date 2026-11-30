#!/bin/bash
# Run inside the WPE tools SDK with the private recovered runtime mounted at its original build prefix.
set -euo pipefail
entry=/dependency-cache/webkit-m0-native-b0ff50682b8215ee178a74943bdaf2648bdd9bd85d646406ee712343fb6b83ec
patch_file=/work/dependencies/webkit/patches/wpe-screen-page-margins-experiment.patch
# A recovered build already includes the PAG2 API patch. Apply only the page-style proof.
if patch --dry-run -R -p1 -d "$entry/sources/wpewebkit" < "$patch_file" >/dev/null 2>&1; then
    echo 'Page-style proof already applied'
else
    patch --forward -p1 -d "$entry/sources/wpewebkit" < "$patch_file"
fi
cmake --build "$entry/webkit" --parallel 2 --target WebKit
output=/work/build/pag3/pag31/margins-runtime
mkdir -p "$output"
if [[ ! -d "$output/lib" ]]; then cp -a --reflink=auto "$entry/install/lib" "$output/"; fi
cp -a --reflink=auto "$entry/webkit/lib/"libWPEWebKit-2.0.so* "$output/lib/"
sha256sum "$entry/install/lib/libWPEWebKit-2.0.so.1" "$output/lib/libWPEWebKit-2.0.so.1"
