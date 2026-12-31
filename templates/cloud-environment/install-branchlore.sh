#!/usr/bin/env bash
# Copy to .cursor/install-branchlore.sh in the target repository.
# Incremental BranchLore index for a Cloud Agent workspace.
# Idempotent, fail-soft, and silent on git status: state stays outside the repo.
# Pass --background to start the index and return at once.
set +e
umask 077

background=0
if [ "${1:-}" = "--background" ]; then
  background=1
fi

prefix="${BRANCHLORE_PREFIX:-/opt/branchlore}"
exe="${BRANCHLORE_BIN:-$prefix/bin/repomem}"
root="${BRANCHLORE_ROOT:-}"
state="${BRANCHLORE_STATE_DIR:-${HOME}/.local/share/branchlore}"

if [ -z "$root" ]; then
  if root=$(git rev-parse --show-toplevel 2>/dev/null); then
    :
  else
    root=$(pwd)
  fi
fi

export BRANCHLORE_GRAMMARS="${BRANCHLORE_GRAMMARS:-$prefix/build-deps/grammars}"

warn() { printf 'branchlore-install: %s\n' "$*" >&2; }

if [ -L "$state" ]; then
  warn "state directory is a symlink; refusing to use it"
  exit 0
fi

mkdir -p "$state" 2>/dev/null
chmod 0700 "$state" 2>/dev/null

canon=$(python3 -c 'import os,sys; print(os.path.realpath(sys.argv[1]))' "$root" 2>/dev/null || printf '%s' "$root")
digest=$(printf '%s' "$canon" | sha256sum | awk '{print $1}')
proj="$state/$digest"
mkdir -p "$proj" 2>/dev/null
chmod 0700 "$proj" 2>/dev/null

logdir=$(mktemp -d "$state/boot.XXXXXX") || exit 0

write_atomic() {
  dest="$1"
  value="$2"
  tmp=$(mktemp "$proj/.tmp.XXXXXX") || return 0
  printf '%s\n' "$value" > "$tmp"
  mv -f "$tmp" "$dest"
}

write_status() { write_atomic "$proj/index.status" "$1"; }
write_health() { write_atomic "$proj/health.txt" "$1"; }

# Exclusive non-blocking lock on fd 9. The flock command is util-linux.
# macOS has flock(2) but not that command, so Python takes the same lock
# that repomem uses on index.lock.
can_lock() {
  command -v flock >/dev/null 2>&1 || command -v python3 >/dev/null 2>&1
}

lock_fd9() {
  if command -v flock >/dev/null 2>&1; then
    flock -n 9
    return $?
  fi
  if command -v python3 >/dev/null 2>&1; then
    python3 -c 'import fcntl, sys
try:
    fcntl.flock(9, fcntl.LOCK_EX | fcntl.LOCK_NB)
except OSError:
    sys.exit(75)
'
    return $?
  fi
  return 1
}

indexer_running() {
  [ -f "$proj/index.pid" ] || return 1
  pid=$(cat "$proj/index.pid" 2>/dev/null) || return 1
  [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null
}

index_busy() {
  grep -q 'storage_busy' "$logdir/index.err" "$logdir/index.json" 2>/dev/null
}

run_index_with_retry() {
  delay=1
  tries=0
  while [ "$tries" -lt 6 ]; do
    "$exe" index --root "$root" --state-dir "$state" >"$logdir/index.json" 2>"$logdir/index.err"
    index_rc=$?
    if [ "$index_rc" -eq 0 ]; then
      return 0
    fi
    if index_busy; then
      tries=$((tries + 1))
      sleep "$delay"
      delay=$((delay * 2))
      continue
    fi
    return "$index_rc"
  done
  return 1
}

run_locked() {
  write_atomic "$proj/index.pid" "$BASHPID"
  write_status in_progress

  if [ ! -x "$exe" ]; then
    warn "repomem is missing at $exe; skipping index"
    write_status stale
    write_health missing_binary
    rm -f "$proj/index.pid"
    return 0
  fi

  run_index_with_retry
  index_rc=$?
  if [ "$index_rc" -ne 0 ]; then
    warn "index failed; the agent can still work without a warm index"
    cat "$logdir/index.err" >&2 2>/dev/null
    write_status stale
    write_health index_failed
  else
    write_status ready
    rm -f "$proj/health.txt"
  fi

  if ! "$exe" setup --root "$root" --state-dir "$state" >"$logdir/setup.json" 2>"$logdir/setup.err"; then
    warn "setup check failed"
    cat "$logdir/setup.err" >&2 2>/dev/null
    write_health setup_failed
  else
    cat "$logdir/setup.json"
    if ! grep -q '"state_ready":true' "$logdir/setup.json" 2>/dev/null; then
      write_health state_not_ready
    fi
  fi
  rm -f "$proj/index.pid"
}

run_index() {
  delay=1
  tries=0
  while [ "$tries" -lt 6 ]; do
    if [ -L "$proj/index.lock" ]; then
      warn "index lock is a symlink; refusing to use it"
      write_status stale
      return 0
    fi
    if can_lock; then
      (
        lock_fd9 || exit 75
        run_locked
      ) 9>"$proj/index.lock"
      rc=$?
      if [ "$rc" -ne 75 ]; then
        return 0
      fi
    else
      warn "cannot take index.lock; refusing to index without a lock"
      write_status stale
      return 0
    fi
    tries=$((tries + 1))
    sleep "$delay"
    delay=$((delay * 2))
  done
  warn "index lock stayed busy"
  if ! indexer_running; then
    write_status stale
  fi
}

if [ "$background" -eq 1 ]; then
  # Take the lock before the fork. A start that cannot get the lock must not
  # touch status or PID. Only the lock-holding child writes the PID and the
  # final state.
  if [ -L "$proj/index.lock" ]; then
    warn "index lock is a symlink; refusing to use it"
    exit 0
  fi
  if ! can_lock; then
    warn "cannot take index.lock; refusing to start a background index"
    exit 0
  fi
  exec 9>"$proj/index.lock" || exit 0
  if ! lock_fd9; then
    exec 9>&-
    exit 0
  fi
  write_status in_progress
  ( run_locked ) >"$logdir/boot.log" 2>&1 &
  exec 9>&-
  exit 0
fi

run_index
exit 0
