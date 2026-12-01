#!/bin/bash
set -euo pipefail
root=$(cd "$(dirname "$0")/../../../build/pag3" && pwd)
bundle="${PAG3_ARM_BUNDLE:-$root/runtime/arm-bundle}"
variant=${KOBALT_PAG3_VARIANT:?Pass control or native}
case "$variant" in control|native) ;; *) exit 2 ;; esac
export WEBKIT_EXEC_PATH="$bundle/libexec"
export WEBKIT_INJECTED_BUNDLE_PATH="$bundle/lib"
export FONTCONFIG_FILE="$bundle/fonts.conf"
export GIO_MODULE_DIR=/nonexistent LIBGL_DRIVERS_PATH=/nonexistent __EGL_VENDOR_LIBRARY_FILENAMES=/nonexistent
export QEMU_CPU=cortex-a9 WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS=1
cd "$bundle"
exec "${PAG3_QEMU:-/usr/bin/qemu-arm}" -E LD_LIBRARY_PATH="$bundle/lib" \
    -L "$root/runtime/stock-fw" "${PAG3_RENDERER_ROOT:-$root}/arm-$variant/wpe-book-renderer" "$@"
