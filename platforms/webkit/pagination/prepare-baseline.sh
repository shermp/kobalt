#!/bin/bash
# Inputs are preserved PAG evidence and independently supplied patched runtimes.
set -euo pipefail
if [[ $# != 6 ]]; then
    echo "usage: $0 EVIDENCE_TAR NATIVE_INSTALL ARM_INSTALL ARM_BUNDLE STOCK_FW OUTPUT" >&2
    exit 2
fi
archive=$(realpath "$1")
native=$(realpath "$2")
arm=$(realpath "$3")
bundle=$(realpath "$4")
firmware=$(realpath "$5")
output=$6
[[ -f "$native/lib/libWPEWebKit-2.0.so.1" && -f "$arm/lib/libWPEWebKit-2.0.so.1" ]]
[[ -f "$firmware/lib/ld-linux-armhf.so.3" && -d "$bundle/bin" ]]
# Refuse to replace an existing experiment.
[[ ! -e "$output/runtime" && ! -e "$output/recovered" ]]
mkdir -p "$output/recovered" "$output/runtime/native" "$output/runtime/arm"
cp --reflink=auto "$archive" "$output/recovered/pag-evidence.tar.gz"
tar -xzf "$archive" -C "$output/recovered"
cp -a --reflink=auto "$native" "$output/runtime/native/install"
cp -a --reflink=auto "$arm" "$output/runtime/arm/install"
cp -a --reflink=auto "$bundle" "$output/runtime/arm-bundle"
cp -a --reflink=auto "$firmware" "$output/runtime/stock-fw"
# Keep the archived QEMU subprocess launchers aligned with the PAG3 runner.
sed -i 's/PAG1_QEMU/PAG3_QEMU/g' "$output/runtime/arm-bundle/libexec/WPEWebProcess" \
    "$output/runtime/arm-bundle/libexec/WPENetworkProcess"
sha256sum "$archive" "$native/lib/libWPEWebKit-2.0.so.1" \
    "$arm/lib/libWPEWebKit-2.0.so.1" "$bundle/lib/libWPEWebKit-2.0.so.1" \
    >"$output/input-sha256.txt"
# Strip only the authored column-break attribute in a separate comparison corpus.
for fixture in short long images; do
    cp -a --reflink=auto "$output/recovered/pag2/fixtures/$fixture" \
        "$output/recovered/pag2/fixtures/$fixture-flow"
    sed -i 's/ style="break-before:column"//g' "$output/recovered/pag2/fixtures/$fixture-flow/"*.xhtml
done
