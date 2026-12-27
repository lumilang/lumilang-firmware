#!/usr/bin/env bash
# `npm ci "$@"`, bounded at NPM_CI_BOUND seconds (90) and tried twice, for CI's npm steps (#3066).
# npm's fetch-timeout (build.yml's env) is an idle timeout: a connect whose SYN is dropped waits on the kernel,
# ~127 s a try, ~400 s with npm's retries (portable lab, 2026-10-22). This bound ends it as an error instead.
bound=${NPM_CI_BOUND:-90}
bounded() {
  for try in 1 2; do
    timeout -k 5 "$bound" npm ci "$@"
    rc=$?
    [ "$rc" -eq 124 ] || [ "$rc" -eq 137 ] || return "$rc"
    echo "::error::npm ci $* did not finish in ${bound} s, most likely a stalled registry (try $try of 2)" >&2
  done
  return 124
}
bounded "$@" || exit
# The engine's examples run lumilanglib from the engine's own node_modules: its tools first, then the engine.
if [ $# -eq 0 ] && [ -f lumilang-engine/package.json ]; then
  bounded --prefix lumilang-engine/lumilang-tools && bounded --prefix lumilang-engine || exit
fi
