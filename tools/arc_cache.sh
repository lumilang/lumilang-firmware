# @req CI-12 - a pinned tool tree shared by every CI job on a node: built once per pin, never seen half written.
#   . tools/arc_cache.sh; arc_cache_take <name> <pin> <link>; [ -n "$ARC_CACHE_NEW" ] || exit 0
#   <fill "$ARC_CACHE_NEW">; arc_cache_publish
# Call take plainly, never in a condition: errexit is off inside a function called from one.
# The tree is read-only by contract; a hit whose listing changed since publish is rebuilt.
# `bash tools/arc_cache.sh selftest` covers the race, an interrupted build and the drift.

arc_cache_root() {
  if [ -d /arc-cache ] && [ -w /arc-cache ]; then echo /arc-cache/ci; else echo "$HOME/.cache/arc-cache"; fi
}

arc_cache_listing() {   # path, size and mtime of every entry, so an added, removed or rewritten file shows
  ( cd "$1" && find . -path ./.listing -prune -o -printf '%p %s %T@\n' | LC_ALL=C sort | md5sum | cut -d' ' -f1 )
}

arc_cache_point() {   # <tree> <link>: <link> becomes a symlink to <tree>, replacing a directory left by an older layout
  mkdir -p "$(dirname "$2")"
  if [ -d "$2" ] && [ ! -L "$2" ]; then rm -rf "$2"; fi
  ln -sfn "$1" "$2"
}

arc_cache_sound() {   # <tree>: complete (its listing was written last) and unchanged since
  [ -f "$1/.listing" ] && [ "$(cat "$1/.listing")" = "$(arc_cache_listing "$1")" ]
}

arc_cache_take() {
  local name=$1 pin=$2 link=$3 root tree
  ARC_CACHE_NEW=
  root=$(arc_cache_root)
  ARC_CACHE_NAME=$name ARC_CACHE_PIN=$pin ARC_CACHE_LINK=$link ARC_CACHE_DIR=$root/$name
  tree=$ARC_CACHE_DIR/$pin
  if [ -L "$tree" ] && arc_cache_sound "$tree/"; then
    touch -h "$tree" 2>/dev/null || true   # the pin's last use, read by the prune in publish
    arc_cache_point "$(readlink -f "$tree")" "$link"
    echo "on this node: $name $pin ($(readlink -f "$tree"))"
    return
  fi
  mkdir -p "$ARC_CACHE_DIR" "$root/locks"
  exec 9>"$root/locks/$name"
  flock -w 900 9 || { echo "the lock for $name stayed held for 900 s - see $root/locks/$name" >&2; exit 1; }
  # Another job may have built it while this one waited.
  if [ -L "$tree" ] && arc_cache_sound "$tree/"; then
    exec 9>&-
    arc_cache_point "$(readlink -f "$tree")" "$link"
    echo "on this node: $name $pin, built by another job meanwhile"
    return
  fi
  if [ -e "$tree" ]; then
    echo "::warning::$name $pin on this node is incomplete or was written into after its build; building it again"
  fi
  # Under the lock nothing else builds, so a .new.* here is a dead job's half tree.
  rm -rf "$ARC_CACHE_DIR"/.new.*
  ARC_CACHE_NEW=$(mktemp -d "$ARC_CACHE_DIR/.new.XXXXXX")
  [ -d "$ARC_CACHE_NEW" ]
  echo "not on this node: $name $pin - building it into $ARC_CACHE_NEW"
}

arc_cache_publish() {
  local generation tree=$ARC_CACHE_DIR/${ARC_CACHE_PIN:?}
  [ -d "${ARC_CACHE_NEW:?}" ]
  arc_cache_listing "$ARC_CACHE_NEW" > "$ARC_CACHE_NEW/.listing"
  # The tree is renamed to a name of its own, then the pin's symlink swapped in one rename, so a job
  # still reading an older tree of this pin keeps it until the prune below.
  generation=$ARC_CACHE_DIR/$ARC_CACHE_PIN.${ARC_CACHE_NEW##*/.new.}
  chmod 755 "$ARC_CACHE_NEW"   # mktemp makes it 0700; jobs of another user read it too
  mv -T "$ARC_CACHE_NEW" "$generation"
  ln -sfn "$(basename "$generation")" "$tree.link"
  mv -T "$tree.link" "$tree"
  # A pin no job used for a week goes, then a tree no pin points at, untouched for a day: bumps and rebuilds leave them.
  local entry live
  find "$ARC_CACHE_DIR" -mindepth 1 -maxdepth 1 -type l ! -name "$ARC_CACHE_PIN" -mmin +10080 -delete 2>/dev/null || true
  live=$(for link in "$ARC_CACHE_DIR"/*; do if [ -L "$link" ]; then readlink "$link"; fi; done)
  for entry in "$ARC_CACHE_DIR"/*; do
    [ -L "$entry" ] && continue
    grep -qxF "$(basename "$entry")" <<<"$live" && continue
    find "$entry" -maxdepth 0 -mmin +1440 -exec rm -rf {} + 2>/dev/null || true
  done
  exec 9>&-
  arc_cache_point "$generation" "$ARC_CACHE_LINK"
  echo "built and kept on this node: $ARC_CACHE_NAME $ARC_CACHE_PIN ($generation)"
}

arc_cache_selftest() {
  set -euo pipefail
  local scratch
  scratch=$(mktemp -d)
  trap 'rm -rf "$scratch"' RETURN
  [ -z "${ARC_CACHE_KEEP:-}" ] || trap - RETURN
  export HOME=$scratch/home
  local root=$HOME/.cache/arc-cache
  fill() { mkdir -p "${1:?}/bin"; sleep "${2:-0}"; echo tool > "$1/bin/tool"; }
  # Four jobs at once: one builds, three wait and take its tree; all four see a whole tree.
  for job in 1 2 3 4; do
    ( . "$0"; arc_cache_take demo v1 "$scratch/link$job"; if [ -n "$ARC_CACHE_NEW" ]; then fill "$ARC_CACHE_NEW" 1; arc_cache_publish; fi
      [ "$(cat "$scratch/link$job/bin/tool")" = tool ] && echo whole ) > "$scratch/job$job.out" 2>&1 &
  done
  wait
  [ "$(grep -l '^whole$' "$scratch"/job*.out | wc -l)" = 4 ] || { echo "FAIL: a job saw no whole tree"; cat "$scratch"/job*.out; return 1; }
  [ "$(grep -l 'building it' "$scratch"/job*.out | wc -l)" = 1 ] || { echo "FAIL: not exactly one build"; cat "$scratch"/job*.out; return 1; }
  # A job killed half way leaves a .new.* and no pin: the next job builds, and removes the half tree.
  ( . "$0"; arc_cache_take demo v2 "$scratch/linkk"; mkdir "$ARC_CACHE_NEW/half"; exit 3 ) > /dev/null || true
  ( . "$0"; arc_cache_take demo v2 "$scratch/linkk"; if [ -n "$ARC_CACHE_NEW" ]; then fill "$ARC_CACHE_NEW"; arc_cache_publish; fi ) > /dev/null
  [ -z "$(ls -A "$root/demo" | grep '^\.new\.')" ] || { echo "FAIL: a dead job's half tree stayed"; return 1; }
  [ "$(cat "$scratch/linkk/bin/tool")" = tool ] || { echo "FAIL: no tree after an interrupted build"; return 1; }
  # A job that writes into the tree: the next take sees the drift and builds a fresh one.
  echo poison > "$scratch/link1/bin/tool"
  ( . "$0"; arc_cache_take demo v1 "$scratch/linkd"; if [ -n "$ARC_CACHE_NEW" ]; then fill "$ARC_CACHE_NEW"; arc_cache_publish; fi ) > "$scratch/drift.out" 2>&1
  grep -q 'written into after its build' "$scratch/drift.out" || { echo "FAIL: drift not seen"; cat "$scratch/drift.out"; return 1; }
  [ "$(cat "$scratch/linkd/bin/tool")" = tool ] || { echo "FAIL: drifted tree reused"; return 1; }
  # A pin unused for a week loses its link and, once a day old, its tree, at the next publish.
  touch -h -d '8 days ago' "$root/demo/v2"; touch -d '2 days ago' "$(readlink -f "$root/demo/v2")"
  ( . "$0"; arc_cache_take demo v3 "$scratch/link3"; fill "$ARC_CACHE_NEW"; arc_cache_publish ) > /dev/null
  [ ! -e "$root/demo/v2" ] && [ -z "$(ls "$root/demo" | grep '^v2\.')" ] || { echo "FAIL: an unused pin stayed"; ls -la "$root/demo"; return 1; }
  [ -L "$root/demo/v1" ] || { echo "FAIL: a pin in use was pruned"; return 1; }
  # A plain directory where the link goes (a runner whose home outlives its jobs) is replaced.
  mkdir -p "$scratch/olddir/stale"
  ( . "$0"; arc_cache_take demo v1 "$scratch/olddir"; [ -z "$ARC_CACHE_NEW" ] ) > /dev/null
  [ -L "$scratch/olddir" ] || { echo "FAIL: an old directory blocked the link"; return 1; }
  echo "arc_cache selftest: ok"
}

if [ "${BASH_SOURCE[0]}" = "$0" ] && [ "${1:-}" = selftest ]; then arc_cache_selftest; fi
