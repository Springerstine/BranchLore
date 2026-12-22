---
name: bl-build
description: Configure, compile or troubleshoot BranchLore CMake, C++20, SQLite FTS5, libgit2, Boost, OpenSSL, llama.cpp, Tree-sitter, native dependency pins and portability.
---

# Build only BranchLore

Apply the [boundaries](../branchlore/references/boundaries.md). Inspect
[targets](../../../CMakeLists.txt), [local discovery](../../../cmake/Dependencies.cmake)
and [parser linkage](../../../cmake/Structure.cmake). Distinguish missing
headers, configure probes, link errors and runtime library lookup.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release -j 4
ctest --test-dir build -C Release -N
```

For optional dependency changes also configure a separate unused build tree:

```sh
cmake -S . -B build-minimal -DCMAKE_BUILD_TYPE=Release -DBRANCHLORE_LLAMA=OFF -DBRANCHLORE_TREE_SITTER=OFF
cmake --build build-minimal --config Release -j 4
ctest --test-dir build-minimal -C Release --output-on-failure
```

Do not fetch missing libraries as a configuration side effect. For authorized
dependency updates verify source pin, license notice, private prefix and
offline rebuild. Never replace a working prefix to diagnose a missing package.

Report compiler, platform, configuration, registered suites and observed
capabilities. Check `status` for compiled inference and a structure response
for parsed coverage. Neither proves model inference. Flag POSIX filesystem
and terminal assumptions before claiming Windows support.
