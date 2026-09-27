#!/usr/bin/env bash
# Build a second WAMR, identical to the node's except for one line.
#
# $WAMR_HOST is built by the seed-wamr initContainer in
# k8s/esp32-lab/tiny-template.yml with WAMR_BUILD_REF_TYPES 0, and that is a
# deliberate choice, not an oversight: cap_wasm's contract (PLG-12) is that a
# plugin module reaches cap_wasm's import table and nothing else, so the
# runtime it is tested against has no WASI, no libc and no reference types in
# it. Nothing about this spike is a reason to change that mount.
#
# But a module linked against wasi-libc cannot be loaded by it, and not for
# the reason the error message gives. wasi-sdk 34's *prebuilt* libc.a carries
# `call-indirect-overlong` in the code bytes of its own objects: every
# call_indirect in it encodes the table index as `80 80 80 80 00` where the
# MVP wants a single `00`. No compiler flag on our sources changes that, and
# `wasm-ld --features=` only rewrites the feature section, not the code. So a
# hello-world in C is already unloadable, before any of our code is involved.
#
# Hence a second runtime, in this pod's own writable layer, which dies with
# the pod and never touches the node's hostPath - the same reasoning the
# initContainer gives for keeping its build tree out of /wamr.
#
#   ./wamr-reftypes.sh          builds it, prints the path to use as $WAMR_HOST
#
# $WAMR_SRC and $WAMR_REF exist so that the same recipe serves CI, where there
# is no /seed and where the build must land somewhere a cache can carry it.
# CI clones the upstream tag rather than the Espressif component; that is the
# same difference the os-e2e job's header already names for `conform`, and it
# is why this script takes the source as an input rather than finding one.
set -euo pipefail
SRC=${WAMR_SRC:-/seed/panel/managed_components/espressif__wasm-micro-runtime}
OUT=${WAMR_REF:-/tmp/wamr-ref}
B=${WAMR_REF_BUILD:-/tmp/wamr-ref-build}

[ -d "$SRC/core/iwasm" ] || { echo "no WAMR source at $SRC" >&2; exit 1; }
if [ -f "$OUT/lib/libvmlib.a" ]; then echo "$OUT"; exit 0; fi

CM="$(command -v cmake || ls -d /opt/esp/tools/cmake/*/bin/cmake | head -1)"
rm -rf "$B"; mkdir -p "$B/src" "$B/proj"
cp -a "$SRC"/. "$B/src"/
cat > "$B/proj/CMakeLists.txt" <<CMEOF
cmake_minimum_required(VERSION 3.14)
project(vmlib C ASM)
set(WAMR_ROOT_DIR $B/src)
set(WAMR_BUILD_PLATFORM "linux")
set(WAMR_BUILD_TARGET "X86_64")
set(WAMR_BUILD_INTERP 1)
set(WAMR_BUILD_FAST_INTERP 0)
set(WAMR_BUILD_AOT 0)
set(WAMR_BUILD_JIT 0)
set(WAMR_BUILD_LIBC_BUILTIN 0)
set(WAMR_BUILD_LIBC_WASI 0)
set(WAMR_BUILD_MULTI_MODULE 0)
set(WAMR_BUILD_SIMD 0)
set(WAMR_BUILD_LIB_PTHREAD 0)
# The one line that differs from the node's build. Everything else, including
# the classic interpreter, is copied so that a run here is evidence about the
# same interpreter the device uses.
set(WAMR_BUILD_REF_TYPES 1)
set(CMAKE_BUILD_TYPE Release)
include(\${WAMR_ROOT_DIR}/build-scripts/runtime_lib.cmake)
add_library(vmlib STATIC \${WAMR_RUNTIME_LIB_SOURCE})
CMEOF
# Ninja where there is one, make where there is not: a GitHub runner is not
# a lab image and this must not fail on a generator.
GEN=${WAMR_CMAKE_GEN:-}
[ -n "$GEN" ] || { command -v ninja >/dev/null 2>&1 && GEN=Ninja || GEN="Unix Makefiles"; }

( cd "$B/proj" && "$CM" -S . -B build -G "$GEN" >"$B/conf.log" 2>&1 \
  && "$CM" --build build -j "${CMAKE_BUILD_PARALLEL_LEVEL:-$(nproc)}" >"$B/build.log" 2>&1 ) || {
    echo "wamr(ref-types) build failed" >&2; tail -25 "$B"/conf.log "$B"/build.log >&2; exit 1; }

mkdir -p "$OUT/lib" "$OUT/include"
cp "$B/proj/build/libvmlib.a" "$OUT/lib/"
cp "$B/src"/core/iwasm/include/*.h "$OUT/include/"
cp "$B/src"/core/version.h "$OUT/include/" 2>/dev/null || true
sed -n 's/#define WAMR_VERSION_\(MAJOR\|MINOR\|PATCH\) //p' "$B/src/core/version.h" \
  | paste -sd. - > "$OUT/VERSION"
# The 30 MB of objects were the point of using /tmp; do not leave them there.
rm -rf "$B"
echo "$OUT"
