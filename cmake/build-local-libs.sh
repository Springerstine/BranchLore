#!/bin/sh
# Explicit developer setup only. Normal project configuration never runs this script.
set -eu
cd "$(dirname "$0")/.."
base="$PWD/build-deps"
mkdir -p "$base"

checkout() {
    if [ ! -d "$base/$1" ]; then
        git clone --depth 1 --single-branch --branch "$2" "https://github.com/$3.git" "$base/$1"
    fi
    if [ "$(git -C "$base/$1" rev-parse HEAD)" != "$4" ] ||
       [ -n "$(git -C "$base/$1" status --porcelain)" ]; then
        echo "Unexpected source revision or local changes in $1" >&2
        exit 1
    fi
}

checkout libgit2 v1.9.3 libgit2/libgit2 1affb8b19346c4f90e163a9a0364959ff1410f64
checkout llama.cpp b7987 ggml-org/llama.cpp 6948adc90d77949e7802616d4c030396cf03b9c7
cmake -S "$base/libgit2" -B "$base/git-build" -G Ninja \
    -DCMAKE_INSTALL_PREFIX="$base/git" -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_TESTS=OFF -DBUILD_CLI=OFF -DUSE_HTTPS=OFF -DUSE_SSH=OFF \
    -DUSE_SHA256=Builtin -DBUILD_SHARED_LIBS=ON
cmake --build "$base/git-build" --parallel 3 --target install

metal=OFF
rpath='$ORIGIN'
if [ "$(uname -s)" = Darwin ]; then
    metal=ON
    rpath='@loader_path'
fi
cmake -S "$base/llama.cpp" -B "$base/llama-build" -G Ninja \
    -DCMAKE_INSTALL_PREFIX="$base/llama" -DCMAKE_BUILD_TYPE=Release \
    -DLLAMA_BUILD_COMMON=OFF -DLLAMA_BUILD_TESTS=OFF -DLLAMA_BUILD_TOOLS=OFF \
    -DLLAMA_BUILD_EXAMPLES=OFF -DLLAMA_BUILD_SERVER=OFF -DLLAMA_OPENSSL=OFF \
    -DGGML_METAL="$metal" -DGGML_METAL_EMBED_LIBRARY=ON -DGGML_RPC=OFF \
    -DGGML_NATIVE=OFF -DBUILD_SHARED_LIBS=ON -DCMAKE_BUILD_WITH_INSTALL_RPATH=ON \
    -DCMAKE_INSTALL_RPATH="$rpath" -DCMAKE_INSTALL_RPATH_USE_LINK_PATH=OFF \
    -DCMAKE_BUILD_RPATH_USE_ORIGIN=ON
cmake --build "$base/llama-build" --parallel 4 --target install
