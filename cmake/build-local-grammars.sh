#!/bin/sh
# Optional developer setup. No target-repository build scripts or parser generators.
set -eu
cd "$(dirname "$0")/.."
base="$PWD/build-deps/grammars"
mkdir -p "$base"
export TMPDIR="$base"

# grammar NAME TAG COMMIT SHA256, the last over src/parser.c followed by src/scanner.c.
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
    sum=$(cat "$src"/src/parser.c "$src"/src/scanner.c 2>/dev/null | openssl dgst -sha256 -r | cut -d' ' -f1)
    if [ "$sum" != "$4" ]; then
        echo "Unexpected checksum of the parser sources in $src: $sum" >&2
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

grammar c v0.24.1 7fa1be1b694b6e763686793d97da01f36a0e5c12 \
    e1b618bc80b8983b43893f98ce1bd8a23a3ccc7d726bed6624b5c4c6c85d5e1c
grammar cpp v0.23.4 f41e1a044c8a84ea9fa8577fdd2eab92ec96de02 \
    e9b3fdc4459e29ce4869132d55eba2906d97346fa25cbcf6260204076c5e020c
grammar ruby v0.23.1 71bd32fb7607035768799732addba884a37a6210 \
    55223bb5e12dacc469b5b74ff25da6e58f786998ad5eb846930343970fadc8f0
grammar javascript v0.25.0 44c892e0be055ac465d5eeddae6d3e194424e7de \
    12593d6cd7237858fbf484f0dde25df2327c21e64f389ec30cf79ccb57fbbc8e
grammar python v0.25.0 293fdc02038ee2bf0e2e206711b69c90ac0d413f \
    e7de05a6f433e2d997c5b8e9f31caf310c50cbf3fd46bae131f89aaa81581a73
