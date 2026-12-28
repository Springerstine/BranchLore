#!/usr/bin/env bash
# Incremental BranchLore index for a Cloud Agent workspace.
# Idempotent, fail-soft, and silent on git status: state stays outside the repo.
# Pass --background to start the index and return at once.
set +e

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

mkdir -p "$state" 2>/dev/null
chmod 0700 "$state" 2>/dev/null

write_status() {
  printf '%s\n' "$1" > "$state/index.status.tmp"
  mv "$state/index.status.tmp" "$state/index.status"
}

write_health() {
  printf '%s\n' "$1" > "$state/health.txt.tmp"
  mv "$state/health.txt.tmp" "$state/health.txt"
}

rebuild_if_needed() {
  # This repository's checkout can be newer than the image pin. Other repos skip this.
  [ -f "$root/src/mcp/server.cpp" ] && [ -f "$root/CMakeLists.txt" ] || return 0
  command -v cmake >/dev/null 2>&1 || return 0
  head=$(git -C "$root" rev-parse HEAD 2>/dev/null || true)
  baked=$(cat "$prefix/COMMIT" 2>/dev/null || true)
  [ -n "$head" ] && [ "$head" != "$baked" ] || return 0
  warn "workspace engine $head differs from image $baked; rebuilding"
  build=/tmp/branchlore-workspace-build
  rm -rf "$build"
  export CC="${CC:-gcc}" CXX="${CXX:-g++}"
  export PKG_CONFIG_PATH="$prefix/lib/pkgconfig:${PKG_CONFIG_PATH:-}"
  if cmake -S "$root" -B "$build" -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_INSTALL_PREFIX="$prefix" \
      -DCMAKE_PREFIX_PATH="$prefix" \
      -DBRANCHLORE_LLAMA=OFF \
      -DBRANCHLORE_TREE_SITTER=ON \
      -DBRANCHLORE_GRAMMARS="$prefix/build-deps/grammars" \
      >/tmp/branchlore-rebuild.log 2>&1 \
    && cmake --build "$build" --parallel "$(nproc)" >>/tmp/branchlore-rebuild.log 2>&1 \
    && cmake --install "$build" >>/tmp/branchlore-rebuild.log 2>&1; then
    printf '%s\n' "$head" > "$prefix/COMMIT"
    sudo ldconfig >/dev/null 2>&1 || true
  else
    warn "workspace rebuild failed; keeping the image binary"
    write_health "BranchLore rebuild failed. The image binary may not match this checkout."
  fi
}

run_index() {
  if [ "$background" -eq 0 ]; then
    rebuild_if_needed
  fi

  if [ ! -x "$exe" ]; then
    warn "repomem is missing at $exe; skipping index"
    write_status stale
    write_health "BranchLore setup failed: repomem is missing. Use the CLI after installing the binary. Answers are not from a warm index."
    return 0
  fi

  write_status in_progress
  if command -v flock >/dev/null 2>&1; then
    flock "$state/index.lock" "$exe" index --root "$root" --state-dir "$state" >/tmp/branchlore-index.json 2>/tmp/branchlore-index.err
    index_rc=$?
  else
    "$exe" index --root "$root" --state-dir "$state" >/tmp/branchlore-index.json 2>/tmp/branchlore-index.err
    index_rc=$?
  fi
  if [ "$index_rc" -ne 0 ]; then
    warn "index failed; the agent can still work without a warm index"
    cat /tmp/branchlore-index.err >&2 2>/dev/null
    write_status stale
    write_health "BranchLore index failed. Queries still reread file bytes, but the warm index is incomplete."
  else
    write_status ready
    rm -f "$state/health.txt"
  fi

  if ! "$exe" setup --root "$root" --state-dir "$state" >/tmp/branchlore-setup.json 2>/tmp/branchlore-setup.err; then
    warn "setup check failed"
    cat /tmp/branchlore-setup.err >&2 2>/dev/null
    write_health "BranchLore setup check failed. The agent can still work. See repomem setup."
  else
    cat /tmp/branchlore-setup.json
    if ! grep -q '"state_ready":true' /tmp/branchlore-setup.json 2>/dev/null; then
      write_health "BranchLore setup reports state_ready false. Indexing may be incomplete."
    fi
  fi
}

if [ "$background" -eq 1 ]; then
  write_status in_progress
  ( run_index ) >/tmp/branchlore-boot.log 2>&1 &
  exit 0
fi

run_index
exit 0
