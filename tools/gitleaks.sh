#!/usr/bin/env bash
# The pinned gitleaks, checked against its published SHA-256, once per node in the shared tool cache; prints its directory.
set -euo pipefail
version=8.30.1
sha256=551f6fc83ea457d62a0d98237cbad105af8d557003051f41f3e7ca7b3f2470eb
. "$(dirname "$0")/arc_cache.sh"
arc_cache_take gitleaks "gitleaks-$version" "$HOME/.cache/gitleaks" >&2
if [ -n "$ARC_CACHE_NEW" ]; then
  scratch=$(mktemp -d)
  curl -fsSL -o "$scratch/gitleaks.tar.gz" \
    "https://github.com/gitleaks/gitleaks/releases/download/v$version/gitleaks_${version}_linux_x64.tar.gz"
  echo "$sha256  $scratch/gitleaks.tar.gz" | sha256sum -c - >&2
  tar -xzf "$scratch/gitleaks.tar.gz" -C "$ARC_CACHE_NEW" gitleaks
  rm -rf "${scratch:?}"
  "$ARC_CACHE_NEW/gitleaks" version >&2
  arc_cache_publish >&2
fi
echo "$HOME/.cache/gitleaks"
