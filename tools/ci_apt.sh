#!/usr/bin/env bash
# ci_apt.sh - install the packages dpkg lacks, bounded and over IPv4, for every apt step of CI. @req CI-51
usage() {
  cat <<'USAGE'
usage: tools/ci_apt.sh [--optional] [apt-get install flags] PACKAGE...

Installs the PACKAGEs dpkg does not have; with none missing it calls nothing. On the CI runner image
(LUMILANG_RUNNER_IMAGE) it never installs: a missing package is exit 1 at once, --optional too. Otherwise it writes
/etc/apt/apt.conf.d/99ci-apt once (IPv4 only, three retries, a ten-second timeout, and the runner volume's
/runner/.aptcache when it exists), ends an apt-get older than three bounds (a killed step's leftover, which keeps
apt's lock) and finishes a dpkg that step left half done, runs `apt-get update`, then
`apt-get install`, each ended after CI_APT_SECONDS (80). An update that does not finish leaves the install to
the cache alone (--no-download). Exit 0 installed or nothing to do; 1 the mirror did not serve them in time,
after one `::error::runner fault, not code` line; 2 usage. --optional: a failure is a ::warning:: and exit 0.
CI_APT_CONF and CI_APT_CACHE move the snippet and the cache directory.
USAGE
}
case "${1:-}" in -h|--help) usage; exit 0 ;; "") usage >&2; exit 2 ;; esac
optional=0 flags=() wanted=()
for argument in "$@"; do
  case "$argument" in --optional) optional=1 ;; -*) flags+=("$argument") ;; *) wanted+=("$argument") ;; esac
done
[ "${#wanted[@]}" -gt 0 ] || { usage >&2; exit 2; }
missing=()
for package in "${wanted[@]}"; do
  dpkg-query -W -f='${db:Status-Abbrev}\n' "$package" 2>/dev/null | grep -q '^ii' || missing+=("$package")
done
[ "${#missing[@]}" -gt 0 ] || exit 0
# Installing here would hide that the image lacks a package.
if [ -n "${LUMILANG_RUNNER_IMAGE:-}" ]; then
  echo "::error::the CI runner image lacks ${missing[*]}: add it to k8s/ci-runners/Dockerfile.ubuntu-runner and roll the image out (k8s/ci-runners/README.md)" >&2
  exit 1
fi

SUDO=""
command -v sudo >/dev/null 2>&1 && SUDO=sudo
conf=${CI_APT_CONF:-/etc/apt/apt.conf.d/99ci-apt}
cache=${CI_APT_CACHE:-/runner/.aptcache}
settings='Acquire::ForceIPv4 "true";
Acquire::Retries "3";
Acquire::http::Timeout "10";
Acquire::https::Timeout "10";'
if [ -d "$cache" ]; then
  $SUDO mkdir -p "$cache/archives/partial" "$cache/lists/partial"
  settings+="
Dir::Cache::archives \"$cache/archives\";
Dir::State::lists \"$cache/lists\";"
fi
if [ "$(cat "$conf" 2>/dev/null)" != "$settings" ]; then
  printf '%s\n' "$settings" | $SUDO tee "$conf" >/dev/null || echo "ci_apt: cannot write $conf; apt keeps its defaults" >&2
fi
bound=${CI_APT_SECONDS:-80}
# An apt-get that outlived its killed step holds apt's lock for every later job on the pod (2 h on cp-4, 2026-11-19); ours end within the bound.
stale=$(ps -eo pid=,etimes=,stat=,comm= 2>/dev/null | awk -v limit="$((3 * ${bound%.*}))" '$4 == "apt-get" && $3 !~ /^Z/ && $2 > limit { print $1 }')
[ -z "$stale" ] || { echo "ci_apt: ending apt-get $stale, which a killed step left running" >&2; $SUDO kill -9 $stale; }
# CI-9 SIGKILLs a step mid-unpack and the pod keeps /var/lib/dpkg: finish what it left.
[ -z "$(dpkg --audit 2>/dev/null)" ] || $SUDO dpkg --configure -a || echo "ci_apt: dpkg --configure -a failed" >&2

bounded_apt_get() { $SUDO timeout -k 5 "$bound" apt-get -o DPkg::Lock::Timeout=60 "$@"; }
offline=()
bounded_apt_get update -qq || { offline=(--no-download); echo "ci_apt: apt-get update did not finish; installing from the cache only" >&2; }
log=$(mktemp)
trap 'rm -f "$log"' EXIT
bounded_apt_get install -y -qq "${offline[@]}" "${flags[@]}" "${missing[@]}" 2>&1 | tee "$log"
status=${PIPESTATUS[0]}
[ "$status" -ne 0 ] || exit 0
# Only a mirror that did not answer is a runner fault: a misspelt package must stay a red the author reads as theirs.
case $status in 124|137) cause="did not finish in $bound s" ;; *) grep -Eq 'Failed to fetch|Could not connect|Could not resolve|Temporary failure|Network is unreachable|Could not get lock' "$log" && cause="could not get its files or the apt lock" || cause="" ;; esac
level=error
[ "$optional" -eq 0 ] || level=warning
if [ -n "$cause" ]; then
  echo "::$level::runner fault, not code: apt-get install ${missing[*]} $cause on ${RUNNER_NAME:-this host}; the package mirror is unreachable or slow" >&2
else
  echo "::$level::apt-get install ${missing[*]} failed with exit $status" >&2
fi
exit $((1 - optional))
