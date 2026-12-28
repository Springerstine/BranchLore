# Cloud Agent base image for BranchLore.
# Do not COPY the working repository: Grok Build clones it after the image exists.
# git and sudo are required so the later clone and privileged setup can run.
FROM ubuntu:24.04

ARG BRANCHLORE_GIT_URL=https://github.com/Springerstine/BranchLore.git
ARG BRANCHLORE_COMMIT=eac1c8841016eb138e4ec1a48518a4c143c33eb3
ARG BRANCHLORE_WITH_LLAMA=0
ARG LIBGIT2_TAG=v1.9.3
ARG LIBGIT2_COMMIT=1affb8b19346c4f90e163a9a0364959ff1410f64
ARG TREE_SITTER_TAG=v0.25.10
ARG TREE_SITTER_COMMIT=da6fe9beb4f7f67beb75914ca8e0d48ae48d6406
ARG LLAMA_TAG=b7987
ARG LLAMA_COMMIT=6948adc90d77949e7802616d4c030396cf03b9c7

ENV DEBIAN_FRONTEND=noninteractive
ENV CC=gcc
ENV CXX=g++
ENV BRANCHLORE_PREFIX=/opt/branchlore
ENV BRANCHLORE_GRAMMARS=/opt/branchlore/build-deps/grammars
ENV PATH="/opt/branchlore/bin:${PATH}"

RUN apt-get update && apt-get install -y --no-install-recommends \
        git sudo ca-certificates curl \
        build-essential cmake ninja-build pkg-config make \
        libsqlite3-dev libssl-dev libboost-json-dev libboost-dev \
        python3 \
    && rm -rf /var/lib/apt/lists/* \
    && (id -u ubuntu >/dev/null 2>&1 || useradd -m -s /bin/bash ubuntu) \
    && usermod -aG sudo ubuntu \
    && echo "ubuntu ALL=(ALL) NOPASSWD:ALL" > /etc/sudoers.d/ubuntu \
    && chmod 0440 /etc/sudoers.d/ubuntu

# Build a pinned BranchLore outside any working tree, then drop the sources.
RUN set -eu; \
    prefix="${BRANCHLORE_PREFIX}"; \
    src=/tmp/branchlore-src; \
    deps=/tmp/branchlore-deps; \
    mkdir -p "$prefix" "$deps" "$src"; \
    git -c advice.detachedHead=false clone --depth 1 "$BRANCHLORE_GIT_URL" "$src"; \
    git -C "$src" fetch --depth 1 origin "$BRANCHLORE_COMMIT"; \
    git -C "$src" checkout --detach "$BRANCHLORE_COMMIT"; \
    test "$(git -C "$src" rev-parse HEAD)" = "$BRANCHLORE_COMMIT"; \
    git -c advice.detachedHead=false clone --depth 1 --branch "$LIBGIT2_TAG" \
        https://github.com/libgit2/libgit2.git "$deps/libgit2"; \
    test "$(git -C "$deps/libgit2" rev-parse HEAD)" = "$LIBGIT2_COMMIT"; \
    cmake -S "$deps/libgit2" -B "$deps/git-build" -G Ninja \
        -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_TESTS=OFF -DBUILD_CLI=OFF -DUSE_HTTPS=OFF -DUSE_SSH=OFF \
        -DUSE_SHA256=Builtin -DBUILD_SHARED_LIBS=ON; \
    cmake --build "$deps/git-build" --parallel "$(nproc)" --target install; \
    git -c advice.detachedHead=false clone --depth 1 --branch "$TREE_SITTER_TAG" \
        https://github.com/tree-sitter/tree-sitter.git "$deps/tree-sitter"; \
    test "$(git -C "$deps/tree-sitter" rev-parse HEAD)" = "$TREE_SITTER_COMMIT"; \
    make -C "$deps/tree-sitter" -j"$(nproc)" install PREFIX="$prefix"; \
    if [ "$BRANCHLORE_WITH_LLAMA" = "1" ]; then \
        git -c advice.detachedHead=false clone --depth 1 --branch "$LLAMA_TAG" \
            https://github.com/ggml-org/llama.cpp.git "$deps/llama.cpp"; \
        test "$(git -C "$deps/llama.cpp" rev-parse HEAD)" = "$LLAMA_COMMIT"; \
        cmake -S "$deps/llama.cpp" -B "$deps/llama-build" -G Ninja \
            -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_BUILD_TYPE=Release \
            -DLLAMA_BUILD_COMMON=OFF -DLLAMA_BUILD_TESTS=OFF -DLLAMA_BUILD_TOOLS=OFF \
            -DLLAMA_BUILD_EXAMPLES=OFF -DLLAMA_BUILD_SERVER=OFF -DLLAMA_OPENSSL=OFF \
            -DGGML_METAL=OFF -DGGML_RPC=OFF -DGGML_NATIVE=OFF -DBUILD_SHARED_LIBS=ON \
            -DCMAKE_BUILD_WITH_INSTALL_RPATH=ON -DCMAKE_INSTALL_RPATH='$ORIGIN' \
            -DCMAKE_INSTALL_RPATH_USE_LINK_PATH=OFF -DCMAKE_BUILD_RPATH_USE_ORIGIN=ON; \
        cmake --build "$deps/llama-build" --parallel "$(nproc)" --target install; \
        llama_flag=ON; \
    else \
        llama_flag=OFF; \
    fi; \
    (cd "$src" && GRAMMAR_OUT="$prefix/build-deps/grammars" sh cmake/build-local-grammars.sh); \
    export PKG_CONFIG_PATH="$prefix/lib/pkgconfig:${PKG_CONFIG_PATH:-}"; \
    cmake -S "$src" -B "$deps/branchlore-build" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$prefix" \
        -DCMAKE_PREFIX_PATH="$prefix" \
        -DBRANCHLORE_LLAMA="$llama_flag" \
        -DBRANCHLORE_TREE_SITTER=ON \
        -DBRANCHLORE_GRAMMARS="$prefix/build-deps/grammars" \
        -DBRANCHLORE_BUNDLE=ON; \
    cmake --build "$deps/branchlore-build" --parallel "$(nproc)"; \
    cmake --install "$deps/branchlore-build"; \
    test -x "$prefix/bin/repomem"; \
    printf '%s\n' "$BRANCHLORE_COMMIT" > "$prefix/COMMIT"; \
    rm -rf "$src" "$deps" /tmp/branchlore-src /tmp/branchlore-deps; \
    ldconfig; \
    chown -R ubuntu:ubuntu "$prefix"

USER ubuntu
WORKDIR /home/ubuntu
