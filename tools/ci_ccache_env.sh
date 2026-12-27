#!/usr/bin/env bash
# ci_ccache_env.sh - the compiler cache of CI's ESP-IDF jobs (probe, panel), appended to $GITHUB_ENV.
#   bash tools/ci_ccache_env.sh      in a workflow step; --help prints these lines
set -eu
case "${1:-}" in -h|--help) sed -n '2,3p' "$0"; exit 0;; esac
# The node's esp32-lab-ccache volume, live between jobs; `ci` below it keeps CI's working set out of the labs' eviction.
if mkdir -p /ccache/ci 2>/dev/null && [ -w /ccache/ci ]; then
    directory=/ccache/ci size=6G
else
    directory="$HOME/.ccache" size=2G   # cold, never wrong; a hosted runner's disk is small
    echo "::warning::/ccache is not mounted on this runner, so this build falls back to a container-local compiler cache and starts cold. The result is correct; it is only slow."
fi
echo "compiler cache: $directory"
{
    echo "CCACHE_DIR=$directory"
    # -ggdb hashes the working directory and IDF puts the build directory on the command line: a set dir of its own misses without both.
    echo "CCACHE_BASEDIR=$GITHUB_WORKSPACE"
    echo "CCACHE_NOHASHDIR=1"
    # IDF writes sdkconfig.h the second before compiling, which the ctime/mtime guard refuses; no time_macros: an image carries __DATE__.
    echo "CCACHE_SLOPPINESS=include_file_ctime,include_file_mtime"
    # The gcc release behind the esp wrapper (`content` hashed the wrapper alone); direct mode stays on, the namespace follows the vendor versions (tools/ccache_namespace.cmake).
    echo "CCACHE_COMPILERCHECK=%compiler% -v"
    # CI's working set was 1.9 GB with constant cleanups on 2026-12-09, before the shipped esp32s3 set joined it; room for old and new objects at a toolchain bump.
    echo "CCACHE_MAXSIZE=$size"
    # This job's own hits and misses on the shared directory (`ccache --show-log-stats`); outside the workspace, so no build finds it.
    echo "CCACHE_STATSLOG=$RUNNER_TEMP/ccache-stats.log"
} >> "$GITHUB_ENV"
