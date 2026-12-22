#!/bin/sh
# Optional developer setup. No target-repository build scripts or parser generators.
set -eu
cd "$(dirname "$0")/.."
base="$PWD/build-deps/grammars"
mkdir -p "$base"
export TMPDIR="$base"

grammar() {
    src="$base/tree-sitter-$1"
    if [ ! -d "$src" ]; then
        git -c advice.detachedHead=false clone -q --depth 1 --single-branch --branch "$2" \
            "https://github.com/tree-sitter/tree-sitter-$1.git" "$src"
    fi
    if [ "$(git -C "$src" rev-parse HEAD)" != "$3" ] ||
       [ -n "$(git -C "$src" status --porcelain)" ]; then
        echo "Unexpected source revision or local changes in $src" >&2
        exit 1
    fi
    archive="$base/$1-$2.a"
    cp "$src/LICENSE" "$base/$1-$2.LICENSE"
    parser="$base/$1-parser.o"
    scanner="$base/$1-scanner.o"
    "${CC:-cc}" -std=c11 -O2 -I"$src/src" -c "$src/src/parser.c" -o "$parser"
    if [ -f "$src/src/scanner.c" ]; then
        "${CC:-cc}" -std=c11 -O2 -I"$src/src" -c "$src/src/scanner.c" -o "$scanner"
        "${AR:-ar}" rcs "$archive" "$parser" "$scanner"
    else
        "${AR:-ar}" rcs "$archive" "$parser"
    fi
}

grammar c v0.24.1 7fa1be1b694b6e763686793d97da01f36a0e5c12
grammar cpp v0.23.4 f41e1a044c8a84ea9fa8577fdd2eab92ec96de02
grammar ruby v0.23.1 71bd32fb7607035768799732addba884a37a6210
grammar javascript v0.25.0 44c892e0be055ac465d5eeddae6d3e194424e7de
