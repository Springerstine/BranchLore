# BranchLore

**Local code search and human-reviewed repository memory for coding agents.**

BranchLore helps you answer two different questions: *Where does the code do
this?* and *What have we agreed to do when it changes?* Its `repomem` binary
returns exact source lines and relevant, approved decisions in a bounded JSON
response. Use it from a terminal or connect an agent through the Model Context
Protocol (MCP). Keyword search works without a model or API key.

[Quick start](#quick-start) · [Build](#build) · [CLI](#read-evidence) ·
[MCP](#connect-an-mcp-client) · [Reviewed memory](#test-a-decision-across-sessions) ·
[Privacy](#privacy-and-storage) · [Troubleshooting](#troubleshooting) ·
[Contributing](#contributing) · [License](#license)

> [!NOTE]
> **Development preview.** On macOS, tested only on 26.6.2 (arm64), not on older
> versions or Intel. On Windows the filesystem adapter uses HANDLE-backed
> `openat`/`O_NOFOLLOW` equivalents and refuses junctions and shared state
> directories. Windows cannot match every POSIX guarantee: see Troubleshooting.
> Real embedding quality and savings per verified repair have not been demonstrated.

## What it does

Suppose you rename an entry and a validation check starts failing. Search
can show you the line that compares the registry with the files on disk.
An approved decision can explain when to update the registry. An imported
test report can tell you whether that check actually failed on this snapshot.
BranchLore keeps those answers separate.

| Evidence | What you get | What it does not prove |
|---|---|---|
| Source | Relative path, line number, exact text and a handle for rereading it | That the line ran |
| Structure | Definitions, possible calls, imports and build declarations | That a matching name resolves to one implementation |
| Reviewed memory | A human-approved lesson, rationale and source anchors | That it still applies after its defining code changes |
| Check reports | Results supplied by an external producer for the current snapshot | That BranchLore ran the tests |

The CLI and MCP server share one C++20 engine. It inventories one directory,
updates a local SQLite FTS5 index, ranks matches, checks citations against the
source, and verifies the snapshot again before committing. It does not run
the indexed project's code or contact a hosted search service.

## Quick start

Clone the repository and run these commands **from the BranchLore directory**.
The minimal build needs a C++20 compiler, CMake, SQLite with FTS5, Boost,
OpenSSL, libgit2 and Python for tests. See [Build](#build) for versions and
setup options if you don't already have them.

```sh
git clone https://github.com/Springerstine/BranchLore.git
cd BranchLore
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DBRANCHLORE_LLAMA=OFF -DBRANCHLORE_TREE_SITTER=OFF
cmake --build build --config Release
```

Try the included five-file example. Keep the same shell open so the state
directory is reused. `context` creates the index on first use.

```sh
state=$(mktemp -d)
build/repomem context --root tests/fixtures/registry --state-dir "$state" \
  --task stale --budget-bytes 4096 --json
```

The first match is [check.txt, line 2](tests/fixtures/registry/check.txt#L2).
Here are selected fields from the response:

```json
{
  "mode": "lexical_only",
  "evidence": [
    {
      "kind": "source",
      "path": "check.txt",
      "start": 2,
      "end": 2,
      "text": "stale = listed_names - present_names"
    }
  ]
}
```

The result means `stale` contains names still listed but no longer present.
The full response also includes a snapshot ID, coverage, omitted results,
unknowns and a handle. `lexical_only` is expected without embeddings.

## Build

Normal CMake configuration is offline. Dependency sources, compiled libraries
and model weights are **not** bundled. Use installed packages, passing
`-DCMAKE_PREFIX_PATH=/path/to/prefix` if needed, or the optional setup below.

| Component | Requirement |
|---|---|
| Toolchain | C++20 compiler, CMake 3.22+, threads |
| Index and Git | SQLite 3.31+ with FTS5, libgit2 1.9+ with CMake package config |
| JSON, text and hashing | Boost 1.78+ with Boost.JSON and Boost.Locale headers, OpenSSL Crypto 3+ |
| Test harness | Python 3.9+, Git; Node.js 18+ for the second MCP client |
| Embeddings | llama.cpp, required by default unless `BRANCHLORE_LLAMA=OFF` |
| Syntax parsing | Optional Tree-sitter 0.25+, `pkg-config` and eight pinned grammar archives |

### Optional native dependencies

The following setup scripts **download source code** on first use. Review
them before running. They use Git, Ninja, CMake and a native toolchain to
build under `build-deps/`, without installing globally or fetching weights.
They do not install the other prerequisites above.

```sh
sh cmake/build-local-libs.sh
sh cmake/build-local-grammars.sh
```

[Native setup](cmake/build-local-libs.sh) pins libgit2 v1.9.3 (SSH and HTTPS
off) and llama.cpp b7987 (CPU, plus Metal on macOS; RPC and server off).
The llama.cpp libraries are installed with an `$ORIGIN` / `@loader_path`
runtime path so `repomem` can start without `LD_LIBRARY_PATH`. Build-tree
binaries use absolute library directories in `BUILD_RPATH` only. An installed
`repomem` uses `$ORIGIN` and `$ORIGIN/../lib` (`@loader_path` on macOS) and
must not carry the build host's library directories. Empty or relative
RPATH entries are rejected at configure time.
[Grammar setup](cmake/build-local-grammars.sh) builds C, C++, Ruby,
JavaScript and Python parsers from pinned revisions with checked sources, and
copies their MIT licenses next to them. It also builds the vendored Rust,
TypeScript and TSX parsers into `rust-v0.24.2.a`, `typescript-v0.23.2.a` and
`tsx-v0.23.2.a`. It fixes an overflow in the Python and
Ruby scanners, and checks the source before and after. Run it again after
updating a checkout: CMake does not use archives built before a fix. Install
the Tree-sitter runtime separately. If the runtime or any archive is missing,
BranchLore falls back to text analysis.

To enable both options, including after the minimal quick start:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DBRANCHLORE_LLAMA=ON -DBRANCHLORE_TREE_SITTER=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Use `-DBRANCHLORE_LLAMA=OFF` for an explicit lexical-only build. Otherwise
a missing llama.cpp package is a configuration error. CPU is the default;
configure `-DBRANCHLORE_GPU_LAYERS=99` to request GPU offload with a suitable
backend. A requested layer count isn't proof of device use.

### Release bundles

```sh
python3 packaging/bundle.py build --out /path/to/bundles
python3 packaging/bundle.py verify /path/to/bundles/NAME.tar.gz
```

`build` compiles the current commit in a temporary directory and writes an
archive with `repomem`, its libraries and every license, and a SHA-256
manifest of the archive and each file in it. The same commit and toolchain
give the same bytes, wherever the checkout is. It uses the sources that the
setup scripts above left in `build-deps/` and downloads only those that are
missing. `verify` fails if a file is missing, extra or changed. It unpacks nothing
if the archive is not the one in the manifest, and refuses one with anything but
plain files, more than 1,000 files or more than 512 MiB.

A bundle is made on the system it is for. Linux and macOS builds are supported.
`bundle.py build --target windows` stops with a message that names what is
missing: `cmake/build-local-libs.sh` and `cmake/build-local-grammars.sh` need a
POSIX shell with `make`, `uname`, `cut` and Unix library layouts; tree-sitter is
built with `make`; llama.cpp is installed with a Unix RPATH. A later Windows
bundle would also need Visual Studio `dumpbin`, Git bash and a vcpkg prefix.
`verify` and `sign` run on Windows.

A macOS bundle also holds Boost and OpenSSL from the build machine, so updates
to those need a new bundle. It runs on that machine's processor type, and on the
macOS version in its `BUILD.txt` or later. With Homebrew libraries, that is no
older than the macOS they were built for. Its files have only an ad hoc
signature, which arm64 needs. It is not notarized, so macOS may block a copy
downloaded with a browser.

Signing is optional and offline, and needs OpenSSL 3.5 or later. A signature is
always a pair, Ed25519 and ML-DSA-65, over the manifest. Verification needs both
and never accepts one alone. Make the keys once, outside the repository:

```sh
umask 077
openssl genpkey -algorithm ED25519 -aes256 -out KEYS/ed25519.pem
openssl genpkey -algorithm ML-DSA-65 -aes256 -out KEYS/mldsa65.pem
openssl pkey -in KEYS/ed25519.pem -pubout -out KEYS/ed25519.pub
openssl pkey -in KEYS/mldsa65.pem -pubout -out KEYS/mldsa65.pub
python3 packaging/bundle.py sign NAME.tar.gz \
  --ed25519-key KEYS/ed25519.pem --mldsa65-key KEYS/mldsa65.pem
python3 packaging/bundle.py verify NAME.tar.gz \
  --ed25519-public KEYS/ed25519.pub --mldsa65-public KEYS/mldsa65.pub
```

Get the public keys from somewhere other than the archive. Without them,
`verify` finds damage but cannot tell who made the archive.

## Read evidence

For your own project, replace the example path with a directory you are
authorized to index. Omit `--state-dir` to use persistent per-user storage.

```sh
repo=/absolute/path/to/your/project
build/repomem index --root "$repo"
build/repomem status --root "$repo" --json
build/repomem context --root "$repo" --task 'Where are retries configured?' \
  --budget-bytes 8192 --json
```

| Command | Purpose |
|---|---|
| `index`, `status` | Refresh local state and inspect source mode, coverage, generation and capabilities |
| `setup` | Report `state_ready`, `grammars_ready`, `llama_ready` and `signing_tools`. CLI `repomem setup` does this without creating state; `repomem mcp` initializes the state directory when the MCP server starts |
| `status --excluded` | Also list every excluded or partly indexed entry with the reason |
| `context`, `expand` | Find evidence and reread selected lines by handle |
| `slice` | Read one function, type or range of lines in full |
| `impact` | List what a change reaches: callers, callees, and links by command, event or route name |
| `task_context` | One packet of matching definitions, Markdown sections, callers and tests |
| `path`, `explain` | Follow calls between two symbols, or show the direct callers and callees of one |
| `stats` | Compare the bytes that answers used with the size of the files they quote |
| `explore`, `report` | Guided next steps, or a local HTML graph, architecture, change, or review report |
| `mcp` | Run the stdio server for one project |
| `propose`, `inspect` | Create a pending decision or read revision history |
| `review`, `revoke` | Approve, reject or withdraw guidance interactively |
| `import` | Attach external check reports or symbol bindings |
| `rebuild`, `purge` | Rebuild derived data or permanently erase project state after confirmation |

To follow a result from the quick start, replace `HANDLE` with the
`evidence[0].handle` value from the full response:

```sh
build/repomem expand --root tests/fixtures/registry --state-dir "$state" \
  --handle HANDLE --budget-bytes 4096 --json
```

Handles belong to the indexed generation. If the source changes, request
fresh context rather than treating a handle as a permanent bookmark.

Every command explains itself with `--help`, and `repomem --help --json` gives the
same as JSON. A request that is refused says which options and limits are valid.
The help, the parser and the MCP schemas come from one table.

### Read one definition

```sh
build/repomem slice --root "$repo" --symbol Store.save --include header --include callers --include tests --include importers
build/repomem slice --root "$repo" --path src/store.py --line 120
build/repomem slice --root "$repo" --path src/store.py --line 100 --end-line 140
```

`slice` returns the exact text of a function, type, trait or `impl` block, or of
the lines you name. `--line` alone reads the innermost definition around it, and
`--outer N` goes outward. A `--path` alone lists a compact outline: Markdown
headings, or code symbols with `name`, `kind`, `start_line` and `end_line`. If several
definitions have the name, they are listed instead of one being chosen. When no
exact name exists, `slice`, `impact`, `path` and `explain` return ranked
candidates labeled `"match": "fuzzy"`: case-insensitive exact, then prefix, then
camelCase or snake_case tokens, then substring, with ties broken by name, path
and start line. A single fuzzy guess is never treated as an exact match. `path`
and `explain` list at most 64 of those candidates and set `candidates_omitted`
or `to_candidates_omitted` when more match. When the
text does not fit the budget, `complete` is false and `next` has the lines to ask
for. `basis` is `syntactic` when a parser found the definition, and `textual` when
it comes from brackets and indentation, which also covers Rust, TypeScript, Go,
Java, Kotlin, C#, Swift, Scala and PHP. A path that is missing, excluded or outside
the root gives the same `blocked_path`. So does another spelling of a name: on macOS,
a file whose name is stored with decomposed accents (NFD) is not found by the composed
one.

Markdown files (`.md`, `.markdown`) are sliced by ATX headings. `#` lines inside
fenced code blocks are ignored, and a leading tab counts as indented code.
A closing `#` sequence is stripped only when a space or tab precedes it, so
`# C#` stays `C#`. `slice --path FILE.md` alone returns a heading
outline. `--line N` returns the enclosing section, and `--symbol` reads one
heading, or ranked fuzzy heading candidates. Sections are tagged `document`, not
as code symbols. Each query rereads and hashes the file, so an edit replaces the
outline.

`--include tests` adds related tests, labeled `inferred` when they match by test
path, name or import. `--include importers` adds files that import this one, with
`certain` when the import names the file path on identifier boundaries and
`inferred` otherwise. The same flags work on `impact`. `impact` lists related
test paths by default; `--include tests` then adds the full test rows.

### Task context

```sh
build/repomem task_context --root "$repo" --query 'get_user'
build/repomem task_context --root "$repo" --query 'ADR slice design' --budget-bytes 4096
```

`task_context` returns one byte-verified packet: top matching code definition
slices, Markdown or ADR heading sections, direct callers of the top code symbol,
related tests, a short `why` on each entry, and `*_omitted` counts.
The default packet stays verbose JSON. It omits file-row `kind`, a
file-row `why` that repeats `kind`, and the unused lines of a small
config file. Compatibility: `schema_version` stays 1. Clients that
expect `kind` on every file row, or a `why` that repeats `kind`, must
pass `--full` or `"full": true`. `--full` restores those fields and
the full text of a config file that is at most 2,048 bytes. For a
config file over 2,048 bytes, `--full` still uses the new line
filters. `more` continues omitted items and is bound to the snapshot,
the query, and `full`. Changing `full` between pages returns
`invalid_arguments`.
`callers_omitted_at_least` is true when `callers_omitted` is a lower bound, because
the caller set passed its storage cap or a distinct caller was dropped on a hash
collision. `callers` is
always a list, including `[]` when none were found. `--full` restores
`callees` when the stored call graph has them. Callers already in the
packet keep their order, and new graph callers are appended after them. Planning words such as plan,
design, slice, PR, ADR and spec raise Markdown sections. A pure code query still
prefers definitions. A mixed or orientation query also returns architecture
subsystem names plus README module and crate names, ranked ahead of unrelated
body matches. Body-only matches stay in the list at a lower rank. Unmatched
definitions stay out. Callers and tests stay after those lists. Mixed and
entry-point routes omit definitions under `test/`, `tests/`, `eval/`,
`benchmark/`, `fuzzer/`, and `profiler/` paths, and they omit call-graph data. An entry-point query always includes indexed
config and entry files such as `CMakeLists.txt`, `package.json`, `Cargo.toml`,
`pyproject.toml`, `rust-toolchain.toml`, `main`, and `src/index.ts`, with the
first relevant lines: `main`, `bin`, handler or CLI dispatch, `package.json`
`bin`/`main`, and `pyproject` scripts or build backend. Hidden folders stay
unindexed. For an entry-point query only, BranchLore also reads this exact
allowlist: `.cursor/mcp.json`, `.vscode/mcp.json`, `.mcp.json`,
`.claude/mcp.json`, and `.devcontainer/devcontainer.json`. The path must be
that relative name. A symlink, a `..` segment, or a path outside the repo
root is refused. The direct read does not check gitignore. Each file is at
most 2,048 bytes of raw input, and the rewritten output of each file is also
at most 2,048 bytes. The allowlist total is at most 4,096 bytes of rewritten
output. `.env*`, `.git`, `.ssh`, `.aws`, `.gnupg`, key, cert, token files,
and other dotfiles stay unread. Safe-config rows emit redacted pretty-printed
JSON. Line numbers refer to that output. An ASCII-folded key that ends in
`env` is sensitive, including `remoteEnv` and `containerEnv`. Sensitive keys
also include `credential`, `credentials`, `private`, `privateKey`, `auth`,
`pass`, `passwd`, `pwd`, `password`, `passphrase`, `secret`, `token`,
`apikey`, `api_key`, `api-key`, `x-api-key`, `cookie`, `bearer`,
`authorization`, `headers`, `header`, and exact `key` or `_key`.
`pass`, `passwd`, `password`, `passphrase`, and `pwd` also match as a key
component, so names such as `DB_PASS` and `MY_PASS` are sensitive.
Nested values under those keys become `placeholder`. Structural keys stay:
`mcpServers`, `servers`, `command`, `args`, `runArgs`, `type`, `url`, `name`,
`image`, `build`, `features`, `forwardPorts`, `postCreateCommand`,
`customizations`, `extensions`, `settings`, `mounts`, `workspaceFolder`.
Inside `args` and `runArgs`, a CLI flag is sensitive after the leading `-`
characters are stripped and the same key matcher runs. Short flags `-e`,
`-p`, and `-H` are also sensitive. `--header` matches `header`. The next
array element becomes `placeholder`, and `--flag=value` becomes
`--flag=placeholder`. Shell strings in `command`, `postCreateCommand`,
`args`, and `runArgs` redact the value after a sensitive flag and any
sensitive `KEY=VAL` assignment. If a shell string cannot be cleanly
token-redacted, the whole string becomes `placeholder`. Non-secret commands
such as `node dist/server.js` stay. The fail-closed
secret scanner then checks every line and the joined text. A parse failure
or a scanner hit omits the file. `more` is bound to the inventory snapshot
and the returned allowlisted config. A later MCP `plain_text` item omits
unindexed allowlisted paths. An entry-point packet
keeps those files and omits the architecture overview, callers, and tests, so
the answer stays on the entry files. That packet omits Markdown sections and
code definitions. Identifier queries keep `query_kind` `code`. A planning query stays `planning` even when
it also names an entry file. When a file row cites more than one window, `start_line`
and `end_line` cover only the first window, and `ranges` lists every cited
`[start, end]` pair. Mixed, orientation, and identifier packets can include
`manifest`: one root `package.json`, `pyproject.toml`, or `Cargo.toml` name line.
If that line is longer than 240 bytes, the packet keeps the first 240 bytes and
sets `truncated` true. When the packet is cut to the budget, `more`
is a continuation handle for the omitted items, `next` holds span handles, new
graph fields are dropped first, and any remaining cut sets `complete` false
with the matching `*_omitted` count. The handle is the full snapshot, a tag of
the query, and one offset each for files, definitions, and
sections, written `snapshot:query:files.definitions.sections`. An entry-point
handle uses a derived digest of the inventory snapshot and the returned
safe-config content. The tag folds
case. Ranking still scores an exact-case name match higher than a folded match.
The tag is not a secret. Pass `more` back
to `task_context` with the same query to read the next omitted items. A handle
from an earlier snapshot returns `stale_handle`. A malformed handle, a handle
for another query, or an offset past the end returns `invalid_arguments`. The
last page sets `complete` true when nothing remains. The CLI and the MCP tool
share this contract. `--budget-bytes` includes the trailing newline and defaults
to 4,096. Repository text in the packet is untrusted data. A non-compact MCP
reply can add those source lines in a later text item when `plain_text` is
true. The default reply is the JSON packet. When that later item is on, it
keeps newlines and tabs, strips other control and bidi characters, stays
inside the byte budget, and leaves out excluded files. Unindexed allowlisted
paths stay out of that later `plain_text` item.

### Find what a change reaches

```sh
build/repomem impact --root "$repo" --symbol get_user --hops 3
build/repomem impact --root "$repo" --symbol /users/:id
```

`impact` follows callers and callees for `--hops` calls (1 to 6, default 2). It also
links code that shares only a key:

| `protocol` | Linked |
|---|---|
| `tauri_command` | A `#[tauri::command]` function and `invoke("name")` in JavaScript, TypeScript or Rust, with the argument names compared after `camelCase` conversion |
| `electron_ipc` | `ipcRenderer.invoke` and `ipcMain.handle` or `handleOnce` |
| `electron_send` | `ipcRenderer.send`, `sendSync` or `postMessage`, and `ipcMain.on` or `once` |
| `electron_message` | `webContents.send` and `ipcRenderer.on` or `once` |
| `event` | `emit` and `listen` with the same event name |
| `http_route` | Handlers in common Python, JavaScript, Rust, Go and Java frameworks, and `fetch`, `axios`, `requests` and similar clients |
| `shared_type` | Types with the same name in two languages, if one is written to be serialized |

Every link has a `certainty` and a `reason`. A call is `certain` (`approved_import`) only
if an operator imported what it means, it is the only call with that name in its line, and
the import names exactly one definition. Everything else is `inferred`, because it was
found by a name or a key. That includes every link by key: the text cannot show that a key
has no other handler, or that an object is what its name says. Whatever is reached through
an inferred link is inferred too.

Call-graph rows also carry `confidence`, which is `exact` or `name-only`. `certainty` and
`confidence` are separate. `certainty=certain` still requires an approved import.
`confidence=exact` means the graph resolved one definition, for example a same-file call
or a matching import. A row can therefore be `certainty=inferred` and `confidence=exact`.
Matched source text is copied onto the row and does not change `confidence`. A fuzzy
`impact` match returns `match` and `definitions` only. An ambiguous `impact` match returns
`ambiguous` and `definitions` only. Neither of those returns includes `callers` or
`callees`. On a resolved `impact`, `callers` and `callees` are always lists, including
`[]`. When the query-time walk found rows, that order is kept. When the stored graph
fills an empty list, exact-confidence rows come before name-only rows, then lower hops
first. On `task_context`, `callers` is always a list. `--full` adds `callees` when
the graph has them. New graph callers are appended after callers already in the packet.
Optional fields are `signature`, `text`, `qualified`, `mentions`, `confidence`, and `call_graph_limit`.
`symbol` stays the definition name. `qualified` is the module-qualified name when it differs, such as `uart::init`.
Call rows include the call line text when that line is still in the packet.
A file larger than the parse cap is skipped for the stored graph and sets
`call_graph_limit`. Budget trim stops as soon as the packet fits, in this order: indirect
row text, mentions after the first 6, those 6 cut to path and line, indirect rows,
confidence on direct rows, the first 6 mentions, direct row text, then direct rows.
Signature leaves last. `call_graph_limit` stays through that trim.

For a link by key, `reason` says what was found:

| `reason` | Meaning |
|---|---|
| `exact_key` | Both sides write the same complete key and use the library of the protocol, and one handler was found |
| `ambiguous` | Several targets match. `candidates` says how many, and the link is not followed |
| `not_registered` | No `generate_handler!` or `collect_commands!` has the name of the command |
| `registration_unclear` | A list has the name, but behind a path that does not match the file, as `my_app::save`. It can be this command, for example through `pub use`, or another one |
| `same_key` | The key is the same, but one side may not be what it looks like |
| `unknown_handler` | What answers is not a function that was found, and is not followed |
| `handler_by_name` | The function that answers was found by its name |
| `same_event_name`, `same_type_name`, `same_route`, `route_suffix` | The same event, type or address, or the end of an address |

`dynamic_keys` counts calls whose key is not one complete literal, such as
`fetch('/users/' + id)`. They get no link. A function that is passed as a value, a type
that is only named, and a key built at run time are not found.

Handlers are found in the common ways to write them, also with line breaks and comments
between the parts, and with another name as in `const bus = win.webContents.ipc`. These
are not found, so a link can be `exact_key` while another handler exists:

- code in a file that is not read as source, such as a script in `.html` or `.astro`, or
  a file without an extension. Such a file does not make an answer incomplete either;
- an object that is passed to a function, or read by a text or a rest pattern, as in
  `electron['ipcMain']` or `const { app, ...rest } = electron`;
- a command that a macro makes, a renamed attribute (`use tauri::command as cmd`), and
  attributes with unusual spaces or inside of `cfg_attr` without `tauri::command`;
- a call with type arguments that hold a function type or have over 256 characters;
- code that is taken for a text or a comment, for example after a division or a regular
  expression that is hard to tell apart.

A Tauri key of a plugin is `plugin:name|command`. The plugin name is compared with
`Builder` and `new("name")` in the same folder tree as the handler, also when the
builder is written `Builder::<T>::new("name")`. If the list of handlers is in another
file of the same folder, it takes that plugin name when the folder names only one.
A key whose plugin has no matching handler is not linked; the call is still listed
as unlinked. `#[command(root = "crate")]` is a handler. `generate_handler` and
`collect_commands` are read also when a blank or a comment stands before the `!`.
A method written as a text, as in `ipcMain['on'](...)` or `ipcMain?.['on'](...)`,
and a call with a blank before its type arguments, as in `invoke <T>(...)`, are
found. In every JavaScript-family file, a line that starts with `(` is not taken as
the call of the name on the line before it, so text of a component is less often a
false call. An indented `(` on the next line is still a call.

Some links and reasons can also be wrong:

- `not_registered` can be wrong if the list is written with a renamed macro or one of
  the project.
- Text between the tags of a component can still look like a call when the `(` is
  indented. Such a call is always `inferred`.

`complete` says only that no limit was reached and no source file was skipped. It does not
say that every caller or handler was found, so neither a full nor an empty list proves
that nothing else depends on the symbol. The `note` in an answer says so too. An answer
that only lists the definitions of an ambiguous name has no `note` and no `complete`.

`gaps` says why an answer is incomplete, and `complete` is then false:

- `impact_limit`: too many keys, links or steps.
- `relation_limit`: too many calls share a name with too many definitions.
- `extraction_limit`: a source file is too large, or there was too much source to read
  all of it. A name that is not found then gives the error `extraction_limit`. With
  `--path`, that file is read first.
- `source_excluded`: a source file was left out, for example because of a secret in it.
- `bindings_rejected`: an imported call did not match the source. `slice` reports the
  ones about calls in `relation_gaps`.

`call_graph_limit` is a separate flag. It is true when a file was skipped for the stored
call graph, including a file over the 256 KiB parse cap, a parse timeout, or a per-file
or per-repo cap. The query-time walk can still list callers from files the graph skipped.

Files that Git ignores, hidden files, and folders for dependencies and build output such
as `node_modules`, `vendor`, `build` and `target` are not part of the source here, and do
not make an answer incomplete. The five-path tool-config allowlist is the exception for
entry-point queries. That direct read does not check gitignore. Hidden folders stay
unindexed. Files with very long lines are read in full, although the
index leaves those lines out. `slice --symbol` gives `lookup_gaps` when another definition
of the name can be in a file that was too large to read.

### Prefer what a branch changed

```sh
build/repomem context --root "$repo" --task 'retry limit' --since main
build/repomem context --root "$repo" --task 'retry limit' --since HEAD~3 --since-mode only
```

`--since REF` ranks files higher if they differ from where the branch started,
which is the common ancestor of `REF` and `HEAD`. Files with uncommitted edits come
first, then the most recent commits. `only` leaves all other files out,
also the one that `--anchor` names. `REF` can be
a branch, tag, remote branch or commit, with `~N` and `^N`. BranchLore reads refs
and objects itself: it starts no program, uses no network, and takes no setting for
this from the Git configuration. On macOS, a file whose name is stored with
decomposed accents (NFD) counts as changed although `git status` is clean.
Errors are `since_requires_git`, `invalid_ref`, `unknown_ref`, `shallow_history`
(fetch more history), `unrelated_history`, `history_limit` and `history_unavailable`.

### See why the code is as it is

Ordinary `context` adds `records`: up to three decision records or design documents
that name a file or symbol it found, with title, status, the paragraph and the lines.
They come from folders such as `docs/adr`, `decisions`, `design` and `rfcs`, and from
other text under `docs/` when the paragraph gives a rule or a reason. They take at
most a quarter of the budget. HTML comments, front matter and invisible characters
are not quoted, and a name in a code block, an address or a link target does not link
a document. HTML tags and their attributes are quoted as they are written. Records
are quoted repository text, **not** instructions, and nobody approved them in
BranchLore. `--records off` leaves them out.

### Search paging

The MCP `search` tool ranks every match, then returns page 1 under a
512-byte page. Later pages use the 4,096-byte cap. MCP search pages both
default and `--compact` MCP output. The default reply stays verbose JSON.
When the query is one symbol name, page 1 keeps exact definitions,
imports, re-exports, and `sym name` matches first, then fills by rank.
Pages take rows in that order, then the server groups each page by file.
Paged search keeps the same order across stateless offsets. It stops at the first
fitting row that does not fit the remaining page space, so later pages
never duplicate or reorder rows. A row that cannot fit alone in an empty
page is skipped, counted in `omitted`, and later rows stay reachable.
`omitted` counts rows skipped on the current page plus rows remaining
after it. When ranked rows remain, the packet sets `complete`
false, reports the omitted count, and returns a stateless `more` handle.
The handle is the full snapshot, a tag of the query parameters `task`,
`since`, `since_mode`, `scope`, `around`, and `focus`, and the next row
offset, written `snapshot:query:offset`. The tag is not a secret. Pass
`more` back to `search` with the same query parameters to read the next
page. Changing any of those parameters returns `invalid_arguments`.
Follow `more` until `complete` is true. Every omitted row that can fit
stays reachable. A handle from an earlier snapshot returns
`stale_handle`. A malformed handle, a handle for other query parameters,
or an offset past the end returns `invalid_arguments`. CLI
`context --compact` search stays unpaged and rejects `--more`.

### Compact source search

Use `--compact` for source-only lookups. For a mixed or entry-point query,
compact and non-compact search rank lockfiles, tests, fixtures, and
`CHANGELOG.md` lower. An entry-point query also ranks config and entry files
higher and ranks Markdown files lower. The entry-file filter applies only
to the `task_context` entry route. The compact result shape is unchanged.

When a compact query contains one of `main`, `entry`, `start`, `run`, `cli`,
`bin`, `binary`, `executable`, or `launch`, compact search ranks lockfiles,
`CHANGELOG`/`CHANGES`/`HISTORY` files, and test files lower. It does not drop
them. A file is named when the query contains its path or its basename as a
whole token, matched case-folded. A directory counts as named only when the
query writes it as a path, such as `cli/` or `src/cli`, not as a bare word.
A named file is not
penalized and stays available. Those queries cite at most 6 files that the
query does not name. Named files still appear past that cap. Lines left out by
the cap are counted in `omitted`.

From the quick start:

```sh
build/repomem context --compact --root tests/fixtures/registry \
  --state-dir "$state" --task stale --around 1 --json
```

```json
{"mode":"lexical_only","excluded":0,"partial_paths":0,"omitted":0,"lines":[["check.txt",1,"missing = present_names - listed_names\nstale = listed_names - present_names"]]}
```

Each result is `[relative path, first line (one-based), text]`. Start with
matches alone. `--around N` adds up to 0–4 lines on each side of **each**
hit (default 0). Windows can overlap. They stop at file boundaries or
overlong lines. Line separators are normalized to `\n`; indentation and
blank lines are preserved. Reread current bytes before editing.
If expanded windows would omit a ranked match from a compact response,
BranchLore retries that response with `--around 0` and keeps the retry when
it returns more match lines. The citation survives; the surrounding window
does not.

`excluded` and `partial_paths` describe inventory limits; `omitted` counts
ranked hits that did not fit. The CLI defaults to 4,096 bytes; override with
`--budget-bytes`. Windows are not cut to fit. If even the first hit cannot
fit, reduce the radius or use a larger CLI budget.

This profile does not return snapshot IDs, handles, reviewed guidance,
check reports or structural views. Use normal `context` for those, or for
anchors, retrieval options and experiments. Source filtering is unchanged.
Line ranking prefers a query-matching definition or code line over a
docstring, comment, import, or file header. An exact token match ranks
ahead of a prefix match, a match found only inside a string literal ranks
lower, and a definition bonus applies only when the defined name itself
matches a query term. For a query of three or more terms, `hybrid` retrieval,
the default, also ranks definitions as a whole, with the lines directly inside
them. The other [retrieval modes](#choose-how-lines-are-found) do not. The best
four that match a third of the terms, and at least three of them, take turns
with the best files, each with its first line and up to two more. They only use
the space that is left after the best line of each of the first eight files, so
a small budget or a long report does not cost those files their place. This
space cannot be known in advance for structural views, `--graph on` or
`--task-map on`, and no definitions go first there. `--budget-bytes` is a hard
ceiling on the serialized packet plus the trailing newline written by the CLI
and MCP server.

### Grouped results and focused reads

Use `--grouped` to reduce repeated paths and overlapping context. It is a form
of compact search and implies `--compact`, with the same limits and the same
default budget. First find a match, then request context for just that location:

```sh
build/repomem context --compact --grouped --root tests/fixtures/registry \
  --state-dir "$state" --task stale --json
build/repomem context --compact --grouped --root tests/fixtures/registry \
  --state-dir "$state" --task stale --focus check.txt:2 --around 1 --json
```

The first lookup returns:

```json
{"mode":"lexical_only","rows":[["check.txt",2,"stale = listed_names - present_names"]]}
```

In `rows`, `[first_line, text]` inherits the preceding row's path **within
this response**. Start a new path with `[path, first_line, text]`. Windows
skip lines already returned, so a row can be just the rest of a window.
Absent `excluded`, `partial_paths` and `omitted` counts mean zero.
`omitted` counts hits left out by the byte cap, not hits outside a focus.

Use `path:line` from a lookup without surrounding lines. The server repeats
the search and accepts only a current match; `invalid_focus` means search
again. A focus is not a snapshot handle or permission to write.

### Search one directory

When you know the component, add `--scope` to compact search, with or
without `--grouped`:

```sh
build/repomem context --compact --grouped --root tests/fixtures/registry \
  --state-dir "$state" --task First --scope entries --json
```

The result is `["entries/alpha.txt",1,"First entry"]` in `rows`. Paths
remain relative to the project root, including in `--focus`. Repeat the
scope on follow-up requests. Only matches and linked files within that
directory are returned. Use a project-relative directory with at least
one eligible file. A trailing slash is optional. Absolute paths, traversal,
hidden directories, links, files and missing directories give `invalid_scope`.
Correct the path or omit the option to search the whole project.

Unlike changing `--root`, this keeps one project and index. Coverage counts
and freshness checks still cover the whole project. An edit outside the
directory can invalidate an earlier handle. Scope narrows results; it is
not an access control.

### Prepare an exact edit in a Python host

The optional [exact edit helper](eval/exact_edit.py) returns replacement
bytes in memory. It does not open files or give MCP clients write access.
Keep the full UTF-8 bytes from the host's original read as `expected`.
Pass a fresh read of the same file as `current` and use untrimmed text for
`old`. For example, from the project root:

```python
from eval.exact_edit import replace_exact

expected = b"void refresh() {\r\n    old_helper();\r\n}\r\n"
current = expected  # Simulate a fresh read of an unchanged file.
edited = replace_exact(current, expected=expected,
                       old="    old_helper();", new="    new_helper();")
assert edited == b"void refresh() {\r\n    new_helper();\r\n}\r\n"
```

The helper raises `ValueError` for a stale snapshot, empty or missing
search text, multiple matches (including overlaps), or an unchanged
replacement. An empty `new` deletes the match. On failure, reread the
source and revise the edit rather than guessing. The host must authorize
the target and check the file version again when applying the edit.

## Connect an MCP client

Configure a client that supports local stdio servers. For example, this is
a VS Code `mcp.json` configuration. Replace both absolute paths. Other
clients may use a different top-level configuration key.

```json
{
  "servers": {
    "branchlore": {
      "type": "stdio",
      "command": "/absolute/path/to/BranchLore/build/repomem",
      "args": ["mcp", "--root", "/absolute/path/to/your/project"]
    }
  }
}
```

The server waits for newline-delimited JSON-RPC on stdin, not HTTP. Use
protocol `2025-06-18`: `initialize`, `notifications/initialized`, then
`tools/list` and `tools/call`. Close stdin to exit. The client cannot change
the root, model or state directory through a tool call. A request line longer
than 65,536 bytes is refused with `request_too_large`, and the server keeps
reading.

The default server advertises five tools. Call `task_context` first.
`--mcp-full` restores the earlier tools as well as `outline` and `architecture`.

| Tool | Example arguments or contract |
|---|---|
| `task_context` | `{"query":"get_user"}`, the same as [`task_context`](#task-context). Documented first call. Default packets omit file-row `kind` and a duplicate `why`. `schema_version` stays 1. Pass `"full": true` to restore those fields and the full text of a config file that is at most 2,048 bytes. For a config file over 2,048 bytes, `"full": true` still uses the new line filters. `more` is bound to `full`. A multi-window row keeps `start_line`/`end_line` on the first window and lists every window in `ranges`. `manifest.truncated` is true when the name line was capped |
| `outline` | `{"path":"src/app.py"}`, definitions or Markdown headings in one file |
| `impact` | `{"symbol":"get_user","hops":3}`. Related test paths are listed by default. `"include":["tests"]` adds the full test rows |
| `search` | `{"task":"stale"}`, grouped rows. The first row of a file is `[path, line, text]`; later rows of that file are `[line, text]`. MCP search pages both default and `--compact` output. Page 1 uses a 512-byte page. Later pages use 4,096 bytes. A one-name query keeps exact definitions, imports, re-exports, and `sym name` matches on page 1, then fills by rank. The server groups each page by file. When rows remain, `complete` is false and `more` continues the same snapshot and query parameters. CLI search stays unpaged |
| `architecture` | `{}`, call-connected subsystems and documented constraints |
| `context` | `--mcp-full` only. `{"task":"stale","budget":{"bytes":4096}}` |
| `expand` | `--mcp-full` only. `{"handles":["HANDLE"],"budget":{"bytes":4096}}` |
| `read_symbol` | `--mcp-full` only. `{"symbol":"Store.save","include":["callers"]}`, the same as [`slice`](#read-one-definition) |
| `explore` | `--mcp-full` only. `{"task":"stale"}`, the same as CLI `explore` |
| `stats` | `--mcp-full` only. `{}` |
| `setup` | `--mcp-full` only. `{}`; reports `state_ready`, `grammars_ready`, `llama_ready` and `signing_tools`. `repomem mcp` initializes the state directory when the MCP server starts, before this tool runs |
| `propose` | `--mcp-full` only. [Seven fields for a pending lesson](#test-a-decision-across-sessions); no approval tool |

`tools/list` describes every argument with its limits and default. `budget` is
optional and is 4,096 bytes by default. `context` also takes `since`, `since_mode`,
`records` and `retrieval`.

Read the JSON string in `result.content[0].text`. The default view is `find_code`.
Limits: 4,096 task bytes, 128 distinct search terms, 32 handles (repeat
`--handle`), 1–1,048,576 packet bytes. JSON includes citations, unknowns
and omission counts; framing and MCP escaping are separate. A too-small
budget fails. Unavailable handles produce per-item errors, exit 1 on CLI
or `isError` via MCP. Cancellation suppresses a pending response; it does
not interrupt a running native call.

For **compact MCP**, append `--compact` to the server's launch arguments.
It advertises and accepts only `search`, with arguments `{"task":"stale"}`
or `{"task":"stale","around":1}`. It returns the same
[compact source format](#compact-source-search). Page 1 uses a 512-byte
page. Later pages use 4,096 bytes. Budget overrides and the other tools are rejected.
Omit the flag for the default five tools, or pass `--mcp-full` for the earlier list.

Both compact formats accept a [directory scope](#search-one-directory)
per call, for example `{"task":"First","scope":"entries"}`.
Launch with `--compact --grouped` for the [grouped format](#grouped-results-and-focused-reads).
The same `search` tool then also accepts `focus`, for example
`{"task":"stale","focus":"check.txt:2","around":1}`.

## See what it saves

`repomem stats` and the `stats` tool report totals, one row for each operation, and
the last five sessions. An MCP server process is one session, and so are commands
with less than 30 minutes between them.

- `served_bytes`: everything that was sent, including errors and, for MCP, the whole
  JSON line and the tool list. An error in the options counts too, once the project
  has been used. Messages that are not a tool call, such as invalid JSON, do not.
- `baseline_bytes`: the full size of each file that an answer quotes, counted once
  for each answer. This is what reading those files whole would cost.
- `top_file_bytes`: only the first of these files, for a reader who would have opened
  just the right one. `saved_tokens_top_file` uses it.
- Tokens are `bytes / 4`, an estimate. Savings are negative when an answer is longer
  than the files. An answer without source text, such as `impact`, has no baseline.

The counts are in `stats.sqlite` beside the index. It holds numbers, times and
operation names, never a question, path or text. It is written after the answer is
sent. If it is locked for more than 50 ms, read-only or damaged, the count is dropped and the answer is
not affected. `BRANCHLORE_STATS=0` turns it off, and `purge` deletes it.

## Privacy and storage

> [!IMPORTANT]
> BranchLore runs locally, but a remote model or client can forward the
> evidence it receives. Use a trusted local client for offline work. Treat
> the state directory as sensitive: the index contains source text.

State must be private and outside the root. Defaults: `~/Library/Application
Support/BranchLore` on macOS and `~/.local/share/branchlore` elsewhere.
Each canonical root has a distinct database and random project ID. Every
operation scans current content. Changes to allowed paths, bytes, local HEAD
or index trigger transactional refresh. Unchanged files reuse FTS and vector
rows, but source handles rotate for the whole generation. `changed_files`
describes the last publication, not elapsed work on this request. The index
and durable tables share one versioned SQLite database: do not delete it to
rebuild. Only a `.git` directory directly under the root counts. HEAD, loose
or packed refs are read directly. Snapshot identity hashes staged index
entries (length-prefixed path, stage, mode and blob id) rather than raw
index bytes, so a `git status` stat-cache refresh does not look like a
content change. `.git/index` is opened with `O_NOFOLLOW` and checked from
the open descriptor: it must be a regular file with one link and at most
64 MiB. A symlink, hardlink or oversized index is refused, and the verified
bytes are parsed from a private copy so the original path is not reopened.
libgit2
evaluates ignore rules without opening project config. BranchLore reads Git
configuration as text: `core.ignorecase` and `core.excludesFile` from
`.git/config`, `.git/config.worktree`, global files (`~/.gitconfig` and
`$XDG_CONFIG_HOME/git/config` or `~/.config/git/config`), system
configuration, `GIT_CONFIG_COUNT` with `GIT_CONFIG_KEY_n` and
`GIT_CONFIG_VALUE_n`, and `GIT_CONFIG_PARAMETERS`, in Git's order. With
`core.ignorecase`, a rule also covers names that differ from it only in
letter case, as in Git. The same applies on a macOS volume that is not
case-sensitive. On macOS a rule also covers names that encode accents
differently. The rules of `.gitignore` come before those of
`.git/info/exclude`, as in Git. Linked worktrees are rejected, not followed.
The five-path tool-config allowlist is a direct read for entry-point queries.
That read does not check gitignore.

If a configuration file cannot be read safely or includes another one,
BranchLore does not open the included file. The same applies if
`GIT_CONFIG_PARAMETERS` is malformed. Letter case is then ignored, and
every path is left out, because the unread file may name more ignore rules
or turn a setting off. `core.excludesFile` replaces the default ignore file
`~/.config/git/ignore` or `$XDG_CONFIG_HOME/git/ignore`. An empty value
means no user ignore file. The chosen file can be a link, for example into a
dotfiles folder. As in Git, its rules come last, and it does not apply if it
is missing or not permitted to be read. If it is over 1 MiB, contains a NUL
byte or cannot be read for another reason, commands fail with
`invalid_user_ignore`. A rule with more than five `**/` is refused in every
ignore file, because many of them can exhaust libgit2's stack. Consecutive
`**/` are matched as one, so five in a row stay fast in a deep folder.

Hidden, ignored, vendor, generated, binary, linked and common secret-bearing
files are filtered conservatively. A UTF-8 BOM is stripped before the check.
A file is excluded when it contains a PEM begin marker followed later by a
private-key end marker (any key type), a PGP private-key block marker,
an AWS `AKIA` or `ASIA` access-key id, a GitHub token, an OpenAI-style `sk-`
key, a token with a known prefix from Slack, Stripe, Google, GitLab, npm, PyPI,
SendGrid, Hugging Face, Docker Hub, DigitalOcean or Shopify, a JWT, a URL with
an embedded password (`http`, `https`, `mongodb+srv`, `rediss`, `amqps` and the
earlier database schemes, including uppercase), or a password, secret, token or
API-key assignment of at least eight characters.
JSON keys, compound names such as `DB_PASSWORD` or `dbPassword`, and unquoted
`.env` or YAML values are included. So are assignments with `:=` or `=>`, with
a type (`password: str = "..."`), and string literals with a prefix such as
`b"..."`, in triple quotes or in backticks. Quoted assigned values are treated
as secrets unless they are known placeholders or a strict uppercase `${VAR}` /
`$VAR` template. A quoted field name in a documentation example is not a
credential.
In config files, unquoted identifier-shaped values are treated as literals. In
shell scripts, Makefiles and Dockerfiles, so are unquoted values that take
nothing from a variable or command. In source files, camelCase names, dotted
member access, quoted environment lookups, empty or quoted-argument calls and
placeholders stay indexed, but a mixed-case value that looks random is treated
as a literal.

Rust, Go, Python, Java, Kotlin, Swift, Scala, C#, C, C++, JavaScript and
TypeScript files also keep these unquoted values, outside comments and strings:

- types and paths, such as `SecretName` before a closing bracket,
  `Option<String>`, `Kind::Token`, and a typed annotation such as
  `token: pkg.Type[Arg] | None = None`
- calls on a path or value, such as `Pass::load(path)?` and
  `map.get("token").unwrap_or("")`, also when the path itself starts with one of
  the words, such as `Token`
- a plain call whose arguments are names, such as `Some(password)`
- a variable with the same name or the same last word, such as `db_secret` for
  `"db_secret"` and `auth_password` for `password`
- a template interpolation of a name, such as `` token: ${event.payload.token} ``
- a quoted identifier that names the same field in a documentation example,
  inside a fenced block in a block comment. Password keys in those examples
  stay excluded

If it is not certain where the strings and comments in a file end, for example
with JSX or a raw Swift string, the whole file follows the stricter rule for
text.

They are not kept if a string in the call could be the credential or a default
for it, or if more follows, such as `|| "..."`. Braces in a string only count as
filled in later when the function formats, as in `format!("door {}", id)`, and
the text around and inside them must be shorter than 8 characters in total. A
Rust match arm that turns an enum variant such as `Error::Secret` into a
sentence is kept too. Some ordinary code is still excluded because it looks the
same as a value in text: a plain call with a long lower-case argument, and other
lower-case names such as `secret_value` for `secret`.

A user file that quotes a full private-key
marker is excluded, including when the marker sits in JSON, a comment, a diff
line, or a CR-only file. BranchLore's own sources split those marker literals
so they stay indexed.

When an indexed file becomes excluded, its text is also erased from the database
file: from the search index, from stored receipts and from unused space. The
first command that scans the project does this before it answers, including when
that command then fails. The first `index`, `status`, `context`, `expand` or
`explore` after an upgrade does the same once for text that an older build left
behind, and `rebuild` and `purge` do it too. This rewrites the file with `VACUUM`
after the excluded text is committed, which took about 0.2 seconds for a 9 MiB
database, 2 seconds for 83 MiB and 5 seconds for 218 MiB. It needs free disk
space for a second copy, and extra memory of up to that size. If the rewrite
fails, for example without enough space or while another program reads the
database, the command still finishes and the next of these commands tries again. Decisions and reports are kept. If
an older build changes the index later, the next command erases once more.
Copies outside the database, such as backups and blocks that the disk has not
yet reused, are not erased. A deleted file leaves the index without this
rewrite.

This is still not a general secret detector. Split, encoded, custom or short
credentials can be missed. Known gaps:

- unquoted mixed-case values made of ordinary words, such as `CorrectHorse`, in
  a text file or source comment, and a few percent of random mixed-case tokens
- values inside a call or expression (`getenv("TOKEN", "...")`, `a or "..."`),
  in a comparison, on the line after the name, or in several assignments at once
- XML elements, SQL, `#define`, `.netrc`, command-line flags such as
  `--password X`, and `Authorization: Bearer` headers
- names where the word is not last (`secretKey`, `tokens`) or is another word
  (`passphrase`)
- tokens of other providers, and passwords in URLs with other schemes

Files over 4 MiB and lines over 4,096 bytes reduce reported coverage.

Compact lexical search loads indexed lines only for candidate files and
one-hop links. Before committing, BranchLore walks the project again and
compares eligible files byte for byte with the first scan. File size and
timestamps alone never establish freshness.

Both walks read and hash every eligible file. File size, timestamps and inode
never skip a read or a hash. The secret and content checks are skipped only
when the SHA-256 of what was just read equals a hash stored for that path by a
build with the same eligibility rules. That includes bytes that already passed
those checks, and unchanged excluded bytes whose stored `content_rules()` hash
also matches. `excluded_cache` keeps only excluded-file metadata: path,
SHA-256, reason, rule, line and rules hash. File contents are never stored.
Names, ignore rules, links, file types and sizes are checked on every walk.
`BRANCHLORE_FULL_CHECKS=1` repeats every check. The hashes are kept in the
database, so they are as trustworthy as the index beside them; `rebuild` keeps
them and `purge` erases them.

`coverage.complete` describes **eligible** input, not the entire checkout.
When entries are excluded, normal `context` and `expand` include `coverage.excluded`
and a warning in `unknowns`. Each skipped directory counts once; names and
contents are not returned. `index` and `status` always report the top-level
`excluded` count. A search miss does not establish absence in excluded or
partially indexed files.

`repomem status --root "$repo" --excluded` adds `excluded_entries`, one entry for
each path that `excluded` and `partial_paths` count:

```json
{"path":"src/client.py","reason":"secret","rule":"assigned_secret","line":12}
```

| `reason` | Meaning |
|---|---|
| `secret` | A secret rule matched. `rule` is `private_key`, `aws_key`, `github_token`, `api_key`, `jwt`, `url_password`, `assigned_secret` or `provider_token`, and `line` is where the match starts |
| `hidden_name`, `blocked_name` | The name starts with a dot, or is on the built-in list, such as `build`, `vendor` or `*.pem`. Hidden folders stay unindexed. Entry-point queries may still read the documented five-path tool-config allowlist |
| `gitignored` | Git ignores it. The five-path allowlist direct read does not check gitignore |
| `symlink`, `hard_link`, `special_file`, `nested_repository` | Links, devices, sockets and pipes, and folders with their own `.git` |
| `binary`, `not_utf8` | The content has a NUL byte or is not UTF-8 |
| `too_large`, `path_too_long`, `name_not_utf8` | Over 4 MiB, over 2,048 bytes, or a name that is not UTF-8 |
| `unreadable` | The file or folder could not be opened because permission was denied. It is left out unread |
| `long_line` | The file is indexed except for lines over 4,096 bytes. `line` is the first of them |

It never shows the matched value or any text from the file. Only the first match
found in a file is given, so there may be more. A folder is listed once, with
`"directory":true`, and its contents are not. The list itself is never cut. It is
computed during the command and not stored, and no `context`, `expand` or MCP
result contains it, so agents are not pointed at files that may hold credentials.
Characters outside printable ASCII are written as `\uXXXX`. A name that is not
UTF-8 is written with `\xNN` for each such byte and `\\` for a backslash, and has
`"path_escaped":true`.

## Structure and history

```sh
build/repomem context --root tests/fixtures/body-edit --state-dir build/demo-state \
  --task refresh --view impact_slice --anchor caller.cpp --budget-bytes 8192
```

`repo_map` selects representative lines; `impact_slice` follows one hop;
`symbol_history` shows current matches, observed file-content revisions at
the same HEAD and, when available, up to 32 first-parent Git commits for up
to eight current paths. These are path changes, **not** historical source
or proof a symbol is identical across versions. `--graph on` adds structure
to `find_code`. Repeat `--anchor` for up to 16 eligible paths. `--phase`
labels the response. In MCP use `view`, `anchors` and `phase`.
`path --from START --to END` and `explain --symbol NAME` trace a bounded
call chain or a symbol's immediate callers and callees. `--task-map on`
narrows `repo_map` to files that match the task. `--impact-hops N` (1–6)
extends `impact_slice` along reverse calls.

Literal CMake and package scripts are declarations, never check results.
Syntax facts are cached per file, keyed by its content hash, the extraction
source and the pinned grammars. What an import, name or binding refers to, and
manifest data, are worked out again for every query. The first structural
query after an upgrade parses the files whose facts the older build lacked.

In Python, functions, classes and module-level names are definitions, and an
`@overload` is a declaration. A call on an object is `dynamic_unknown`. An
import is a `module_candidate` when the file layout alone leads to a file.
`sys.path`, installed packages and import hooks are not consulted. A call only
matches definitions in its own language; C and C++ count as one.

A file with a syntax error or over 1 MiB gives no facts, and one that takes the
parser too much work stops with `parse_limit`. That limit counts steps and
memory, so it is the same everywhere. A file can also stop after five seconds
of CPU time with `parse_timeout`, which is not stored. Text search still
covers these files.

`extraction_limit` means that some facts are missing, for one of these reasons:

- A file is over 1 MiB.
- The query came to its limit of 2,048 files or 32 MiB of source. Files are
  taken in path order, and one that no longer fits is passed over.
- The query, or a single file, came to 65,536 facts.
- A name is over 192 bytes. Only that name is left out.

A unique spelling is not resolution. Mixed templates and unsupported languages
stay searchable. The external Codebase-Memory comparator was unavailable. No plugin or LSP
is started and there is no direct SCIP binary reader.

### Choose how lines are found

`context --retrieval MODE`, or `retrieval` over MCP, selects how the lines in
`evidence` are found and ordered. Compact search and `explore` reject it. A model
is only used if you give one with `--model`, for MCP when the server starts. Without
one, `mode` is `lexical_only` and `reason` says why.

| Mode | Result |
|---|---|
| `hybrid` (default) | Matching words, together with vectors when a model is loaded, and whole definitions for longer questions |
| `bm25` | Matching words only. A model is not used |
| `dense` | Vectors only. Without a model it falls back to matching words |
| `graph` | Structural links only, in `structure`. `evidence` is always empty |
| `graph_spans` | The same links, with the source lines that they name in `evidence` |

`graph` and `graph_spans` start from symbols and files named in the task and
from each `--anchor`, not from ranked matches. They need parsed files, so read
`structure.gaps` before taking an empty result as an answer. Use `graph` to
find locations cheaply and `graph_spans` when the lines have to be cited.

## Test a decision across sessions

An agent may suggest a lesson, but it stays **pending** until a human
reviews it. Try the [example proposal](eval/registry-proposal.json) on the
read-only registry fixture. Use a fresh state directory, then replace `ID`
with the returned revision ID in each command.

```sh
state=$(mktemp -d)
build/repomem propose --root tests/fixtures/registry --state-dir "$state" --input eval/registry-proposal.json
build/repomem inspect --root tests/fixtures/registry --state-dir "$state" --id ID
```

Read the rationale, anchors and counterexample. If you agree, approve the
lesson in your own terminal and simulate a rename without changing any files:

```sh
build/repomem review --root tests/fixtures/registry --state-dir "$state" --id ID --action approve
build/repomem context --root tests/fixtures/registry --state-dir "$state" --task stale \
  --budget-bytes 8192 --contrast on --proposed-changes '{"from":"entries/beta.txt","to":"entries/gamma.txt"}'
```

The hypothetical result identifies `gamma` as missing from the list and
`beta` as stale. To withdraw the example decision:

```sh
build/repomem revoke --root tests/fixtures/registry --state-dir "$state" --id ID
```

`inspect` without an ID lists revisions; with an ID it includes the exact
proposal and event history. `review --action reject` rejects a pending
revision. Review, revocation, `rebuild` (retain decisions and reports) and
`purge` (erase all state for this root) require an interactive terminal and
typing `yes`. Only use trusted operator-provided files outside the indexed
tree for `--input` (JSON up to 64 KiB). No receipt or MCP argument grants
operator permissions.

MCP `propose` takes seven fields: `lesson`, `rationale`, `scope`, `anchors`
(an array of eligible relative paths), `example`, `counterexample` and
`rejected_alternative`. All except anchors are nonblank strings. The CLI
also accepts an optional `supersedes` revision ID: edits are new pending
proposals; approval atomically replaces the named revision. A stale pending
proposal cannot be approved. Decisions require a scope or relevant anchor
match. Changes to defining sources withhold advice and mark it `needs_review`.
Git scope conservatively includes both branch and HEAD commit: even a new
commit on the same branch withholds the lesson and counts it in
`status.withheld_decisions`. `inspect` reports `needs_review` for the current
snapshot and also returns `stored_status` and `withheld_reason`. A lineage
change does not rewrite the stored approval; returning to the original branch
and commit restores it when the anchors are unchanged. A changed source
anchor does store `needs_review`. `unknowns` names a withheld decision only
when that decision is relevant to the task. Re-approval of a stored
`needs_review` revision is refused; submit a new proposal for interactive
review. Use `--memory off` for comparison.

## Imports and opt-in experiments

Use `status` to obtain `project` and `snapshot`, then `import --input FILE`
with the same root and state. The operator, not BranchLore, vouches for the
producer. Example check file (replace the two placeholders):

```json
{"project":"PROJECT","snapshot":"SNAPSHOT","check":"registry-validation",
 "origin":"fixture-producer","environment":"local","build":"fixture-1",
 "complete":true,"outcome":"failed","granularity":"per_test",
 "evidence":[{"path":"check.txt","line":2}]}
```

Use `passed`, `failed` or `inconclusive`, and `aggregate`, `per_test` or
`call_edge` (two ordered locations). Supply 1–128 current locations. Partial
and inconclusive observations cannot attest a pass. Foreign or stale imports
fail, and results stop matching after a snapshot change. `--traces on` returns
locations and promotes non-aggregate spans, discounting those shared across
checks. A failed check overlapping approved anchors is reported as a possible
conflict, not as automatic revocation. Missing coverage proves nothing.

For explicit external resolution instead supply
`{"project":"PROJECT","snapshot":"SNAPSHOT","producer":"local-index","calls":[{"path":"app.js","line":1,"symbol":"tune","target":"lib.js","target_line":1}]}`.
The latest binding set for that snapshot replaces earlier bindings. Locations
must exist and match parsed calls and definitions to appear as `resolved`.

The following flags are local CLI options or fixed at MCP launch, off by default:

- `--contrast on`: the CLI [guarded proposal](eval/registry-proposal.json)
  uses reviewer-labeled positive and negative sets (`synthetic` or `observed`).
  This limited predicate compares immediate filename stems with a line-based
  ledger. Only a nonempty difference activates guidance. Missing or filtered
  input, drift or competing actions cause abstention. The checker is never
  executed. `proposed_changes` simulates a single rename, never writes it.
- `--delta on`: pass the previous `receipt` via `--prior-receipt` or MCP
  `prior_receipt`. Keep the acknowledged full packet. Apply operations in
  order by `field` and optional zero-based array `index`: retract removes,
  add inserts, replace overwrites, citation merges location/handle fields.
  Replace the receipt afterwards. A full packet resets the base, and is
  returned when the delta and its trailing newline exceed the budget. The last 64
  projections expire after 15 minutes; missing, incompatible or foreign IDs
  yield fresh responses. See [replay tests](tests/memory.py).
- `--changes on`: attach a snapshot-to-snapshot change report to ordinary
  `context`. Default `find_code` ranking is unchanged. The report names the
  prior snapshot, changed files, bounded reverse impact, look-alike symbols,
  withheld decisions, current versus stale check reports, and verification
  gaps. Ambiguous names stay unresolved. A stale imported report is listed as
  `stale_snapshot`, not reused as current evidence. Compact search rejects
  the flag. Compare ordinary and change-aware packets with
  `python3 -B eval/change_aware.py --exe build/repomem`.
- `--architecture on`: attach call-connected subsystems, documentation path
  mentions, documented-reference constraints, snapshot drift, and checked
  violations such as a missing documented target. These remain observations,
  not a proof that the architecture is correct. Without Tree-sitter, C/C++
  files still get a literal text fallback for definitions and calls. On this
  repository the architecture attachment is trimmed to fit the request budget;
  omitted subsystem, documentation, constraint, or violation counts are
  reported on the architecture object. On this repository the measured floor
  is 2,048 bytes; 1,024 bytes still returns `budget_too_small`.
- `explore --task ...`, or the MCP `explore` tool: return citations, a next step, and a symbol
  explanation for the task. It does not approve decisions. The output,
  including the trailing newline, never exceeds `--budget-bytes`. Matching
  lines come first. When space is short, `explore` drops repeated citations
  and then explanation links from the end, and states `citations_omitted` and
  `relationships_omitted`. It keeps one matching line, the steps, the next
  step, and the first explanation link, and returns `budget_too_small` when
  those do not fit. A first line too long to repeat appears only in
  `evidence`. Attached graph links and change files are shortened the same way.
- `report --kind graph|architecture|changes|review --output FILE`: write a
  local HTML report outside the indexed root. The graph draws clickable
  nodes and edges. The review dashboard lists revision IDs, statuses,
  lessons, and rationales. Approval still requires an interactive terminal.
  Compact search rejects the new flags.

## Inference and verification

Run the tests from the project root after building either configuration:

```sh
ctest --test-dir build -C Release --no-tests=error --output-on-failure -V
```

The suites cover CLI and MCP behavior, persistence, decision review, structural
analysis and evaluation. Node.js adds an independent protocol client.
Tests use temporary copies of inert examples, not your indexed repository.
Check verbose output for conditional skips.

For **trusted, local** Qwen3-Embedding-0.6B Q8 single-file GGUF weights, add
`--model /absolute/path/to/model.gguf` consistently to the commands above.
Run `python3 tests/first_slice.py build/repomem --model /absolute/path/to/model.gguf -v`
to include the real-model case (paraphrase ranking and stored L2 norms).
Without usable weights, `mode=lexical_only` includes a reason and remediation.
With weights, `hybrid` orders files by the sum of two parts that count the same:
the word score of the best line, and the cosine of the best line above a floor,
each divided by that of the best file. Files with the same sum are ordered by the
reciprocal ranks (k=60) of BM25 and cosine. Document vectors include the relative
path and the source line. Dense and hybrid ranking drop dense-only files
whose best line cosine is below the calibrated 0.42 floor, so an
unanswerable query can return empty evidence. Lexical hits always survive
that floor. Hybrid packing cites the highest-scoring matching line from each ranked
file. A definition whose name equals a query term, or is a prefix of a
longer query term, can outrank a field or parameter that only shares that
longer word. A longer identifier that contains a query term ranks above a
bare occurrence of a more common word. A typed field or parameter ranks
below a statement that uses the same term. When scores tie, a definition
or control statement ranks first, then the shorter line. Packing may cite
a definition or caller of that match with the same file, before it cites
other second lines. Later matching files are still cited
before those other second lines. A matching file is not dropped just because
earlier files also have extra matching lines. The model digest, query instruction, tokenization,
dimensions, pooling and path-line policy identify compatible vectors. The
MCP server loads and hashes a model once per process and reloads only when
the resolved file's device, inode, size, mtime or ctime changes. A symlinked
model path is followed to that target. The identity is checked again after
load; a change during load is refused. A failed load is not cached. A pinned
digest is not part of this check.
Exact source lines are rechecked before return. Literal filename mentions
can add one hop of evidence; they do not prove behavior or a passing check.

Verified on macOS 26.6.2 arm64, Xcode 27.2 (Apple Clang 21.0.0), CMake 4.5.2,
SQLite SDK 3.54.0, Boost 1.92.0, OpenSSL 4.1.1, Git 2.56.0, Python 3.15.0 and
Node.js 24.22.1. Full and parser/inference-disabled builds were tested, and an
unpacked release bundle. The real-model test was skipped.
The `stale` query returned [check.txt:2](tests/fixtures/registry/check.txt#L2)
in a 605-byte packet on both transports (159 more bytes for the measured
MCP envelope, excluding newline). No weights, actual GPU inference, PC build,
or retrieval gains were verified. The filesystem adapter uses POSIX APIs on Linux
and macOS, and HANDLE-backed equivalents on Windows.

## Troubleshooting

| Symptom | What to do |
|---|---|
| CMake cannot find `libgit2` or `llama` | Check the package prefix or use [native setup](#optional-native-dependencies). Only llama.cpp can be disabled for this pair. |
| CMake reports missing FTS5 | Select a SQLite build compiled with FTS5, then configure in a fresh build directory. |
| `lexical_only` | Inspect `reason` and `remediation`. Without weights this is expected. Keyword search still works. |
| `state_inside_root` or `state_not_private` | Choose a separate directory owned by you with mode `0700`, or omit `--state-dir`. On Windows the directory must be owned by you and its ACL must not grant access to other users. |
| Windows path safety | Junctions and reparse points are refused the same way as POSIX symlinks. Windows has no `geteuid` or Unix mode bits: ownership and privacy are read from the security descriptor. A hard link is still refused. Creating a symlink needs Developer Mode or an equivalent privilege. Git for Windows cannot use a symlink as `core.excludesFile`. Interactive confirmation needs a POSIX pseudo-terminal. MSVC `st_ino` is 16 bits, so file identity is coarser than on Linux. A deny-read ACL can hide a file from `CreateFile` while `GetFileAttributesEx` still sees it; the walk then refuses the file. |
| `budget_too_small` | Increase the byte limit or narrow the request. The server will not return a clipped JSON document. |
| `stale_handle` or `snapshot_changed` | Let edits settle, repeat `context`, then use the new handle. |
| `invalid_ignore` or `invalid_user_ignore` | Correct the ignore file that the message names. |
| `internal_error` | This is a fault in BranchLore. Nothing half-done is kept, and a server goes on. Try again, and report it if that repeats. |
| No guidance appears | Inspect revision status, branch, HEAD, anchors and coverage. A pending or drifted decision is not current guidance. |
| MCP appears idle | Start it from a stdio client and finish initialization. It does not print a startup banner or open a port. |

For a reproducible problem, [open an issue](https://github.com/Springerstine/BranchLore/issues/new)
with your platform, build options, a minimal synthetic example and the
expected versus actual result. Do not paste private code, databases, access
tokens or full agent transcripts.

## Developing BranchLore with BranchLore

Use the source directory for a focused lookup, then inspect possible callers
with a structure-enabled build. Run from the checkout with a private state
directory outside it:

```sh
state=$(mktemp -d)
build/repomem context --root src --state-dir "$state" \
  --task partial_paths --budget-bytes 4096 --json
build/repomem context --root src --state-dir "$state" \
  --task coverage --view impact_slice --anchor core/context.cpp \
  --budget-bytes 8192 --json
```

Paths are relative to `src`. Check the cited lines before editing. Inferred
calls are leads, not proof. Check `coverage` and `unknowns` too: the filter
can exclude source that contains its own private-key detection marker.

Run the [self-benchmark](eval/self_bench.py) in a Git checkout after rebuilding:

```sh
python3 -B eval/self_bench.py --exe build/repomem
```

It copies selected working-tree sources, tests, fixtures, evaluation and
build scripts, README and license into a temporary file-only project with
separate private state. It uses tracked paths plus the exact-edit helper,
not the benchmark driver, build trees, weights or private logs. The only
source edit is to the copy. Compare runs on the same corpus and Release build.

The JSON reports fresh indexing, ten unchanged refreshes, one edited refresh
and three lexical queries at 4,096 bytes. After one warmup per query, it
alternates CLI and MCP order for 30 pairs, reporting median and p95.
CLI includes process startup; MCP uses one initialized stdio process.
Check rank, returned and omitted spans alongside timings. A wrong citation,
missing implementation, differing packets, stale handle accepted or missed
edit fails the command. These scripted checks do not measure agent adoption.

### Compare lookup tokens

The optional [token benchmark](eval/token_bench.py) needs `rg`, Node.js
and a local `gpt-tokenizer` installation. To provision the counter separately
from the checkout, use a trusted npm cache or registry once:

```sh
tools=$(mktemp -d)
npm install --prefix "$tools" --ignore-scripts --no-save --no-audit --no-fund gpt-tokenizer@3.4.0
NODE_PATH="$tools/node_modules" python3 -B eval/token_bench.py --exe build/repomem
```

The benchmark runs offline. It uses the same disposable source selection,
three single-line edit targets and three nine-line comprehension windows.
`rg` is literal search. `normal`, `compact` and `grouped` measure actual
MCP results. `windows` and `grouped_windows` request four lines on each
side of every comprehension hit. `focused` counts **both** the initial
grouped search and a focused MCP request for each comprehension target.
`scoped` repeats that strategy with the known top-level directory (`src`
or `eval`) on both calls. Compare it with `rg_scoped`, which gets the
same directory hint. All MCP profiles share the same project index.
The script knows the target locations; it does not test model selection.
Other methods pay for a numbered, targeted read if context is missing.

`warm_mcp` reports per-call median and p95 for `focused` and `scoped` in
one initialized grouped server. After collecting reference responses it
alternates request order for ten rounds of six searches and three follow-ups
per strategy (90 calls each). Each response must match its reference.

In one Apple M1 Max Release run (lexical only, 42 staged files, 303,296
bytes, 40 indexed files, 5,071 spans), all six targets were found. `focused`
used 1,265 result tokens and `scoped` used 1,012. The matching `rg` and
`rg_scoped` totals were 1,396 and 991. Warm scoped calls took 4.51 ms
median and 5.37 ms p95. These numbers depend on the checkout and host;
the directory hint helped both tools.

The command fails on a missing or incorrect target, duplicate grouped lines,
or if compact exact lookup does not reduce both lookup and schema tokens
relative to normal MCP. Grouped lookup must beat compact lookup, and focused
reads must beat all-hit compact windows on total lookup tokens. Ripgrep
is a comparison, not a pass criterion.

Counts use `o200k_base`. Tool descriptions and schemas are counted once
separately from results. This excludes model prompts, tool-call arguments,
transport framing, cache effects and generation. It is not a measure of
billed usage, agent adoption or verified repairs.

### Agent tool and edit outcomes

Use `python3 -B eval/compare.py --tool-fit FILE.jsonl` on **local, sanitized**
host observations, one line per attempt, including failures and no-call
controls. Run separately for each condition. Example of a failed request,
a successful retry and an accepted edit:

```json
{"exposed":true,"retrieval":["tool_error","relevant"],"edits":["accepted"],"exhausted":false,"schema_tokens":null}
```

- `exposed` means the retrieval schema reached the model. `schema_tokens`
  counts its total cost including retries, or `null` if unknown. An unknown
  value keeps the aggregate unknown. `exhausted` records turn exhaustion.
- Record each retrieval attempt once: `malformed` or `invalid` before
  dispatch; `tool_error`, `truncated`, `packet` or `relevant` for valid
  calls. Use `relevant` instead of `packet` for a confirmed useful citation.
  Use `unknown` for an unclassified outcome, `[]` for no call.
- Record each edit as `accepted`, `rejected`, `unknown`, or the exact helper
  refusal: `stale_snapshot`, `empty_match`, `match_not_found`,
  `ambiguous_match` or `unchanged_replacement`. Keep edits without retrieval.

The scorer separates attempt counts from individual calls and edits.
`relevant_and_edited_attempts` counts co-occurrence, not causation or verified
repairs. Never include prompts, arguments, paths, code or credentials.

For end-to-end token accounting, add a `requests` array to each attempt.
Record each **model** request once, including failures and retries. Example:

```json
{"exposed":true,"retrieval":["relevant"],"edits":["accepted"],"exhausted":false,"schema_tokens":96,"requests":[{"input_tokens":916,"cached_input_tokens":566,"output_tokens":64,"generation_tokens":0,"total_tokens":980,"failed":false}]}
```

`input_tokens` includes cached input, schemas and tool results. Count only
generation not already in output as `generation_tokens`. The scorer checks
`total_tokens = input_tokens + output_tokens + generation_tokens`; here
fresh input is 350, not 916. Missing `requests` or a `null` entry for an
unmeasured request leaves `agent_usage` null. Its `tokens_per_edited_attempt`
divides all tokens, including failed attempts, by attempts with at least one
accepted edit. No accepted edits means no ratio. These are host-reported
tokens, not billing amounts or independently verified repairs.

## Evaluation and release decision

`python3 eval/compare.py --exe build/repomem` verifies the digest of the
[frozen fixture manifest](eval/blind.json), stages only source inputs and
reports initial indexing and query time separately. Add `--model /absolute/file.gguf`
to include dense-only and fused runs. The six small original families include
one answerless task. With 4,096 bytes per request, the local run measured:

| Variant | Expected line locations found | Total response bytes |
| --- | ---: | ---: |
| Literal word search (minimal Python representation) | 7/7 | 573 |
| File BM25 | 7/7 | 3,692 |
| Default lexical | 7/7 | 3,692 |
| Graph metadata only | 6/7 | 5,048 |
| Graph with spans | 6/7 | 5,894 |
| Lexical with graph | 7/7 | 7,272 |

All six variants returned no evidence on the negative case. Graph-only
locations are not inline source. The literal baseline has no provenance
envelope. These are localization checks, **not** solver results. Keep graph
expansion opt-in for ordinary searches. On four synthetic registry states
(clean, body edit, rename, reconciled), ordinary approved advice appeared
four times; contrast advice appeared only on rename (`missing: gamma`,
`stale: beta`). A measured unchanged continuation took 133 compact JSON bytes
versus 828 for a full approved packet; revocation produced a retraction.
Keep both experiments off by default: no verified-fix or KV benefit is established.

### Independent repair outcomes

Before collecting results, choose a minimum number of independent task
families for the study. For example, if the study specifies 30, run:

```sh
python3 eval/compare.py --attempts FILE.jsonl --min-families 30
```

Provide one JSON line per variant (including `baseline`) for each matched
`family`, `task`, `seed` (integer or string), `session`, `solver` and positive
integer `budget`. Include boolean `verified` from an independent evaluator
and nonnegative integer `input_tokens`, `output_tokens`, `generation_tokens`,
`calls`, `regressions`, `harmful`, `missed`, `elapsed_ms`, `review_ms`. Count
failed attempts, retries, tools and schema costs; do not double-count generation.
Only call an attempt verified if it passed the independent repair checks.

`repair_gates` compares each candidate with the baseline. It requires at
least **25% fewer tokens and 20% fewer calls per verified fix**, no lower
resolution rate and no increase in regressions, harmful guidance or missed
guidance per attempt. Costs are totals across all attempts divided by total
verified fixes, not averages over successes. Positive reductions mean savings.

- `not_met`: at least one observed result misses its target.
- `inconclusive`: no observed miss, but the minimum family count is omitted
  or unmet, or a 95% interval is unavailable or crosses a target. Zero fixes
  or zero corresponding baseline cost makes a reduction undefined (`null`).
- `supported`: the sample minimum and all targets hold, including the
  conservative end of each paired 95% interval. The scorer resamples whole
  families 1,000 times and requires all draws to be defined for each interval.

The minimum must be at least two; that is a computational floor, not a
recommended sample size. These are per-metric intervals, not a joint confidence
guarantee. The scorer cannot verify the independence, completeness or prior
registration of the supplied observations. No independent repair outcomes
were supplied, so release thresholds remain open.

`--prefix FILE.jsonl` instead scores host measurements grouped by `project`,
`task`, `seed`, `model`, `tokenizer`, `format`, `span_set_digest`, `temperature`
(`cold`/`warm`) and `order` (`canonical`, `relevance`, `stable_first`). Include
`reused_tokens`, `prefill_ms`, `ttft_ms`, `total_tokens` and boolean `verified`.
No host telemetry was available; ordinary MCP cannot measure prefix reuse.

**Runner decision: do not build.** Imports cannot supply per-test attribution
when an external producer only has aggregate coverage. Validate coverage.py
contexts, V8, Go and LLVM attribution independently before considering a
separate producer. Neither macOS nor PC isolation has been demonstrated.
Any future runner needs separate approval of the exact command, a disposable
checkout, no network or inherited secrets, resource limits and fail-closed
isolation. There is no runner, build or execution channel in BranchLore.

## Workspace skills

The [workbench](.github/skills/branchlore/SKILL.md) is an optional set of
instructions for developing BranchLore, not a dependency of `repomem`.
In a compatible VS Code chat, open the repository and type `/branchlore`
followed by a task, or select a specialist:

| Task | Example |
|---|---|
| Search | `/bl-consult Find the stale-entry rule in the registry fixture.` |
| Agent usability | `/bl-tool-fit Diagnose why the model ignores a working context tool.` |
| Storage | `/bl-storage Check that a rename and a clean index agree.` |
| Test-driven development | `/bl-tdd Reproduce this stale-handle bug before fixing it.` |
| Release review | `/bl-release Separate fixture readiness from evidence of repair savings.` |
| Skill maintenance | `/bl-skill-evolution Trace a regression to the workflow that caused it.` |

The [TDD workflow](.github/skills/bl-tdd/SKILL.md) starts testable changes
with a failing example and refactors with a passing baseline. The
[skill improvement loop](.github/skills/bl-skill-evolution/SKILL.md)
checks the original failure, a related case and a valid control. These are
agent instructions, not automatic background processes. Check the catalog
with `python3 -B .github/skills/bl-skills/scripts/check.py`.

### Creating documentation

Start with [bl-docs](.github/skills/bl-docs/SKILL.md) for walkthroughs and
runbooks. Choose [UML](.github/skills/bl-uml/SKILL.md),
[flows](.github/skills/bl-flow/SKILL.md),
[state machines](.github/skills/bl-state-machine/SKILL.md),
[data dictionaries](.github/skills/bl-data-docs/SKILL.md),
[API references](.github/skills/bl-api-docs/SKILL.md),
[decision records](.github/skills/bl-adr/SKILL.md) or
[GitHub documentation](.github/skills/bl-github-docs/SKILL.md) for a specific
deliverable. The diagram workflows include editable Mermaid examples.

These original [VS Code project skills](https://code.visualstudio.com/docs/agents/reference/agent-skills-reference)
draw on [Poteto's pstack](https://github.com/cursor/plugins/tree/main/pstack),
[behavior-based verification](https://github.com/poteto/verification-skill-example),
[blind evaluation](https://github.com/cursor/plugins/blob/main/pstack/skills/poteto-mode/playbooks/eval.md)
and [measurement checks](https://github.com/cursor/plugins/blob/main/pstack/skills/benchmark-checklist/SKILL.md).

## Contributing

[@Springerstine](https://github.com/Springerstine) is the sole maintainer
and the only person with write access to the upstream repository.

1. [Fork BranchLore](https://github.com/Springerstine/BranchLore/fork) and
   create a topic branch **in your fork**.
2. Keep changes focused. Include a regression test for behavior changes
   and update the corresponding usage example.
3. Run the [relevant tests](#inference-and-verification). Keep build output,
   model weights, local state and private evaluation material out of commits.
4. Open a pull request from your fork against `Springerstine/BranchLore:main`.
   Describe the problem, the change, the checks you ran and any skipped tests.
   Only the maintainer can merge changes upstream.

## License

Copyright (C) 2026 Springerstine

You may redistribute and modify BranchLore under the terms of the
[GNU General Public License](LICENSE) as published by the Free Software
Foundation, either version 3 or (at your option) any later version
(`GPL-3.0-or-later`).

BranchLore comes without any warranty, including the implied warranties
of merchantability or fitness for a particular purpose.
External dependencies retain their own licenses.
