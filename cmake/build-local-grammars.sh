#!/bin/sh
# Optional developer setup. No target-repository build scripts or parser generators.
# GRAMMAR_CFLAGS adds compiler flags and GRAMMAR_OUT names another output directory. For a sanitizer build:
#   GRAMMAR_CFLAGS='-g -fsanitize=address,undefined' GRAMMAR_OUT="$PWD/build-deps/grammars-asan" \
#     sh cmake/build-local-grammars.sh
#   cmake ... -DBRANCHLORE_GRAMMARS="$PWD/build-deps/grammars-asan"
set -eu
cd "$(dirname "$0")/.."
base="$PWD/build-deps/grammars"
out="${GRAMMAR_OUT:-$base}"
mkdir -p "$base" "$out"
export TMPDIR="$base"

digest() { openssl dgst -sha256 -r | cut -d' ' -f1; }

# grammar NAME TAG COMMIT SHA256 [EDIT SHA256]. The first checksum is over src/parser.c followed by src/scanner.c.
# EDIT is a sed command that fixes the scanner, in a copy, and the second checksum is over the result. A fixed
# grammar has -p1 in the name of its archive, so that CMake never takes one built before the fix.
grammar() {
    src="$base/tree-sitter-$1"
    name="$1-$2${5:+-p1}"
    archive="$out/$name.a"
    rm -f "$archive"
    if [ ! -d "$src" ]; then
        git -c advice.detachedHead=false clone -q --depth 1 --single-branch --branch "$2" \
            "https://github.com/tree-sitter/tree-sitter-$1.git" "$src"
    fi
    # A verified commit archive has no .git. The parser checksum below is then the integrity check.
    if [ -e "$src/.git" ]; then
        if [ "$(git -C "$src" rev-parse HEAD)" != "$3" ] ||
           [ -n "$(git -C "$src" status --porcelain)" ]; then
            echo "Unexpected source revision or local changes in $src" >&2
            exit 1
        fi
    elif [ ! -f "$src/src/parser.c" ]; then
        echo "Missing grammar sources in $src" >&2
        exit 1
    fi
    sum=$(cat "$src"/src/parser.c "$src"/src/scanner.c 2>/dev/null | digest)
    if [ "$sum" != "$4" ]; then
        echo "Unexpected checksum of the parser sources in $src: $sum" >&2
        exit 1
    fi
    cp "$src/LICENSE" "$out/$name.LICENSE"
    parser="$out/$1-parser.o"
    scanner="$out/$1-scanner.o"
    code="$src/src/scanner.c"
    if [ -n "${5:-}" ]; then
        sed "$5" "$code" > "$out/$1-scanner.c"
        code="$out/$1-scanner.c"
        sum=$(digest < "$code")
        if [ "$sum" != "$6" ]; then
            echo "Unexpected checksum of the fixed scanner $code: $sum" >&2
            exit 1
        fi
    fi
    # shellcheck disable=SC2086 # Several flags.
    "${CC:-cc}" -std=c11 -O2 ${GRAMMAR_CFLAGS:-} -I"$src/src" -c "$src/src/parser.c" -o "$parser"
    if [ -f "$code" ]; then
        # shellcheck disable=SC2086
        "${CC:-cc}" -std=c11 -O2 ${GRAMMAR_CFLAGS:-} -I"$src/src" -c "$code" -o "$scanner"
        "${AR:-ar}" rcs "$archive" "$parser" "$scanner"
    else
        "${AR:-ar}" rcs "$archive" "$parser"
    fi
}

grammar c v0.24.1 7fa1be1b694b6e763686793d97da01f36a0e5c12 \
    e1b618bc80b8983b43893f98ce1bd8a23a3ccc7d726bed6624b5c4c6c85d5e1c
grammar cpp v0.23.4 f41e1a044c8a84ea9fa8577fdd2eab92ec96de02 \
    e9b3fdc4459e29ce4869132d55eba2906d97346fa25cbcf6260204076c5e020c
# Writes 4 bytes before the word but left room for 2, and stores the word's length in one byte.
grammar ruby v0.23.1 71bd32fb7607035768799732addba884a37a6210 \
    55223bb5e12dacc469b5b74ff25da6e58f786998ad5eb846930343970fadc8f0 \
    's/if (size + 2 + heredoc->word.size >= TREE_SITTER_SERIALIZATION_BUFFER_SIZE)/if (heredoc->word.size > UINT8_MAX || size + 4 + heredoc->word.size > TREE_SITTER_SERIALIZATION_BUFFER_SIZE)/' \
    1cb0cd9c11f810b0b98b09bfc898edad77ccaf5d3011139844bcc61c2095ad01
grammar javascript v0.25.0 44c892e0be055ac465d5eeddae6d3e194424e7de \
    12593d6cd7237858fbf484f0dde25df2327c21e64f389ec30cf79ccb57fbbc8e
# Writes 2 bytes for each indent but left room for 1.
grammar python v0.25.0 293fdc02038ee2bf0e2e206711b69c90ac0d413f \
    e7de05a6f433e2d997c5b8e9f31caf310c50cbf3fd46bae131f89aaa81581a73 \
    's/size < TREE_SITTER_SERIALIZATION_BUFFER_SIZE; ++iter/size + 2 <= TREE_SITTER_SERIALIZATION_BUFFER_SIZE; ++iter/' \
    7a0c6bb9e0c121ff3e25f9180dd6625526725c2ddb62321ccc2cf35adaf488eb

# Vendored grammars. No clone and no floating ref: tag, commit and SHA-256 are pinned, and the
# sources live in third_party. cmake with BRANCHLORE_TREE_SITTER=OFF never runs this script.
# vendored NAME TAG COMMIT SHA256 PARSER SCANNER [INCLUDE]
vendored() {
    name="$1-$2"
    archive="$out/$name.a"
    rm -f "$archive"
    parser_src="$5"
    scanner_src="$6"
    include="$7"
    case "$1" in
        typescript|tsx) pin_dir="$PWD/third_party/tree-sitter-typescript" ;;
        *) pin_dir="$PWD/third_party/tree-sitter-rust" ;;
    esac
    if [ ! -f "$parser_src" ] || [ ! -f "$scanner_src" ]; then
        echo "Missing vendored grammar sources for $1" >&2
        exit 1
    fi
    if [ "$(sed -n '1p' "$pin_dir/PIN")" != "$2" ] ||
       [ "$(sed -n '2p' "$pin_dir/PIN")" != "$3" ]; then
        echo "Unexpected pin for $1 in $pin_dir/PIN" >&2
        exit 1
    fi
    extra=""
    case "$1" in
        typescript|tsx) extra="$PWD/third_party/tree-sitter-typescript/common/scanner.h" ;;
    esac
    headers=""
    for header in "$include"/tree_sitter/*.h; do
        headers="$headers $header"
    done
    # Hash every compiled input: parser, scanner, shared scanner header, and grammar headers.
    sum=$(cat "$parser_src" "$scanner_src" $extra $headers | digest)
    if [ "$sum" != "$4" ]; then
        echo "Unexpected checksum of the parser sources for $1: $sum" >&2
        exit 1
    fi
    cp "$pin_dir/LICENSE" "$out/$name.LICENSE"
    parser="$out/$1-parser.o"
    scanner="$out/$1-scanner.o"
    # shellcheck disable=SC2086 # Several flags.
    "${CC:-cc}" -std=c11 -O2 ${GRAMMAR_CFLAGS:-} -I"$include" -c "$parser_src" -o "$parser"
    # shellcheck disable=SC2086
    "${CC:-cc}" -std=c11 -O2 ${GRAMMAR_CFLAGS:-} -I"$include" -c "$scanner_src" -o "$scanner"
    "${AR:-ar}" rcs "$archive" "$parser" "$scanner"
}

vendored rust v0.24.2 77a3747266f4d621d0757825e6b11edcbf991ca5 \
    bee5d39ce6f02bcb35f5ae36f679cbb4c4d4a4158b05598612340dd0022833c5 \
    "$PWD/third_party/tree-sitter-rust/src/parser.c" \
    "$PWD/third_party/tree-sitter-rust/src/scanner.c" \
    "$PWD/third_party/tree-sitter-rust/src"
vendored typescript v0.23.2 f975a621f4e7f532fe322e13c4f79495e0a7b2e7 \
    4cbcd1e5d76495c6c96f8e05db7e6ddd871b9bde84d0c56ddb881c5d253839bf \
    "$PWD/third_party/tree-sitter-typescript/typescript/src/parser.c" \
    "$PWD/third_party/tree-sitter-typescript/typescript/src/scanner.c" \
    "$PWD/third_party/tree-sitter-typescript/typescript/src"
vendored tsx v0.23.2 f975a621f4e7f532fe322e13c4f79495e0a7b2e7 \
    2aa11a5f213e6442efe88797e94672c3f9ecdb95fede2ef84a777b4a6e190857 \
    "$PWD/third_party/tree-sitter-typescript/tsx/src/parser.c" \
    "$PWD/third_party/tree-sitter-typescript/tsx/src/scanner.c" \
    "$PWD/third_party/tree-sitter-typescript/tsx/src"
