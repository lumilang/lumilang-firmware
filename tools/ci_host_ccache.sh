#!/usr/bin/env bash
# ci_host_ccache.sh - a CI job's host compiles (cc, gcc) go through ccache on the node's /ccache volume. @req CI-12
#   bash tools/ci_host_ccache.sh NAME SIZE    in a workflow step: the cache is /ccache/NAME, capped at SIZE; --help prints these lines
#   bash tools/ci_host_ccache.sh --wasm NAME SIZE    tools/wasmsim's wasi-sdk clang instead, keyed by the wasi-sdk pin
set -eu
case "${1:-}" in -h|--help|"") sed -n '2,4p' "$0"; exit 0;; esac
wasm=
if [ "$1" = --wasm ]; then wasm=1; shift; fi
[ -n "${GITHUB_ENV:-}" ] || { echo "ci_host_ccache: not in a workflow step, nothing set"; exit 0; }
directory=/ccache/$1
if ! mountpoint -q /ccache 2>/dev/null || ! mkdir -p "$directory" 2>/dev/null || [ ! -w "$directory" ]; then
  echo "::notice::/ccache is not mounted on this runner, so the host compiles run as before (a cache on this pod's own disk dies with the pod, as the parked trees do, so it would save nothing)."
  exit 0
fi
tools/ci_apt.sh --optional --no-install-recommends ccache
if ! command -v ccache >/dev/null 2>&1; then
  echo "::notice::ccache could not be installed here, so the host compiles run as before."
  exit 0
fi
if [ -n "$wasm" ]; then
  # The pin, not the compiler's content: the wasi-sdk tree on /arc-cache is keyed by it (.github/actions/wasi-sdk).
  pin=$(sed -n 's/^ *V=\([0-9][0-9.]*\)$/\1/p' k8s/esp32-lab/seed-tools.frag | head -1)
  [ -n "$pin" ] || { echo "::error::the wasi-sdk pin could not be read from k8s/esp32-lab/seed-tools.frag"; exit 1; }
  {
    echo "WASMSIM_CCACHE_DIR=$directory"
    echo "WASMSIM_CCACHE_MAXSIZE=$2"
    echo "WASMSIM_CCACHE_COMPILERCHECK=string:wasi-sdk-$pin"
  } >> "$GITHUB_ENV"
  echo "wasi-sdk $pin compiles through $(ccache --version | head -1) in $directory"
  exit 0
fi
shim="$RUNNER_TEMP/ccache-bin"
mkdir -p "$shim"
for name in cc gcc; do ln -sf "$(command -v ccache)" "$shim/$name"; done
echo "$shim" >> "$GITHUB_PATH"
{
  echo "CCACHE_DIR=$directory"
  # The workspace and the checkout of a pod are one path, but an absolute -I is what the hash reads.
  echo "CCACHE_BASEDIR=$GITHUB_WORKSPACE"
  echo "CCACHE_NOHASHDIR=1"
  # The compiler's own bytes, not its size and mtime: a pod unpacks gcc afresh and a republished package must miss.
  echo "CCACHE_COMPILERCHECK=content"
  echo "CCACHE_MAXSIZE=$2"
  # This job's hits and misses, whatever else shares the directory (see the probe job's stats log).
  echo "CCACHE_STATSLOG=$RUNNER_TEMP/ccache-stats.log"
} >> "$GITHUB_ENV"
ccache --version | head -1
du -sh "$directory" || true   # a sibling shard prunes it while du reads: a diagnostic, never a failure
CCACHE_DIR="$directory" ccache -s || true
