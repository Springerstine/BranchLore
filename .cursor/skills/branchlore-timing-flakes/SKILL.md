---
name: branchlore-timing-flakes
description: Diagnose and permanently eliminate timing-dependent test flakes in BranchLore (async write races, lock-holder startup races, mtime granularity, wall-clock bounds under ctest load, and time.time deadlines) without weakening assertions.
---

# Eliminate BranchLore Timing Flakes

Use this skill whenever a BranchLore test flakes, times out under `ctest`, or when you write a new test that involves subprocesses, locks, async stats writes, file watchers, or timestamps.

## 1. Classify the root cause first

Never "fix" a flake by increasing a `time.sleep()` value or deleting an assertion. Identify which mechanism caused it:

1. **Bare `time.sleep()` waiting for async side effects** (for example `tests/stats.py` waiting for post-response stat writes).
2. **Lock-holder or server startup race** (for example `tests/cloud_mcp.py` launching a background process without waiting for a readiness signal).
3. **Wall-clock duration assertion under parallel `ctest` load** (for example `assertLess(elapsed, 2)` failing when shared VMs are CPU-bound).
4. **Filesystem timestamp granularity** (relying on wall-clock time to change `mtime` instead of setting `mtime` explicitly).
5. **Non-monotonic deadline** (using `time.time()` instead of `time.monotonic()`, as in `tests/junction_race.py`).

## 2. Apply deterministic fixes

- **Poll state, never sleep blindly:** Replace fixed `time.sleep(x)` waits with a bounded helper that polls the actual condition (DB row count, file presence, JSON field, or exit code) every 10–25 ms using `time.monotonic()` up to a generous deadline of 5–30 s. Use about 5 s for fast local state, and up to 30 s for interactive or PTY waits. Fail with the last observed state on timeout.
- **Assert counters, never speed:** Follow `tests/content_checks.py` — verify skips, hits, and cache behavior through `BRANCHLORE_PROFILE` counters or persisted stats/DB rows, never by asserting that an operation finished in fewer than N milliseconds.
- **Signal readiness explicitly:** When a helper subprocess holds a lock or starts an MCP server, make it write a readiness byte to a pipe or create a marker file *after* acquiring the lock, and wait for that signal before launching the contending process.
- **Control `mtime` with `os.utime(..., ns=...)`:** Never sleep to advance file timestamps. Set exact nanosecond `atime`/`mtime` values deterministically.
- **Always use `time.monotonic()`:** Use `time.monotonic()` for every deadline and timeout loop. Never use `time.time()` for elapsed checks.
- **Isolate parallel `ctest` runs:** Give every test its own temp directory and SQLite database. Never share ports, lock files, or global state across tests. Use CMake `RUN_SERIAL` or `RESOURCE_LOCK` only for tests that intentionally saturate CPU/IO, never to mask a real product race.

## 3. Prove the flake is gone

Before reporting a fix done:
1. Run the fixed test in a stress loop. Cap repeats at 5 for slow tests (`>30s`) and at 20 for fast tests:
   `ctest --test-dir build -R <test_name> --repeat until-fail:20 --output-on-failure`
   For a slow test such as `impact`, use `--repeat until-fail:5`.
2. Run the full suite in parallel (`ctest --test-dir build -j$(nproc) --output-on-failure`) to verify no regression under contention.
3. Report the exact repeat count (`20/20 pass`) and full `ctest` result in the PR body. Never skip, weaken, or delete a failing assertion.
