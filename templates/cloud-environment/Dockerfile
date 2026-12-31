# Copy to .cursor/Dockerfile in the target repository.
# Do not COPY the working repository: Grok Build clones it after the image exists.
# git and sudo are required so the later clone and privileged setup can run.
# Pin the multi-arch manifest digest for ubuntu:24.04.
FROM ubuntu:24.04@sha256:541f4bc68ba6724c7bbf055e3f8e9fd1be134f690a5521a22e7904249ed82f09

ARG BRANCHLORE_COMMIT=11362220eef79b0e4a7dd3ada2d2b605d9f2e731
ARG BRANCHLORE_SHA512=bc51790a8fd35467756c1d6e33c225b100606370e86ec286e41b458bd18db717aa1d3cc4b3664cea34b0a965b2d2d9efcbb44dccee49fb611f1dbb74b978b916
# Optional informational digest only. Verification uses SHA-512.
ARG BRANCHLORE_SHA256=1f1c7de4aea170627ac4469f762f365368c7fc278311ac7d1f240b3d88a8b5b8
ARG BRANCHLORE_WITH_LLAMA=0
ARG LIBGIT2_COMMIT=1affb8b19346c4f90e163a9a0364959ff1410f64
ARG LIBGIT2_SHA512=4a8f924235f92a3a1571d6b601220fbae2c05a9de37b0762a9eba1830dfd66fcbe4a7001dbd694b5d44511aa5b02787f382e4061ff7ee926dd039c4123f7353b
# Optional informational digest only. Verification uses SHA-512.
ARG LIBGIT2_SHA256=c3d1dd14f1e3dd159740f8ac5c96d0024faefcf13212d1db50ab171dda3c338c
ARG TREE_SITTER_COMMIT=da6fe9beb4f7f67beb75914ca8e0d48ae48d6406
ARG TREE_SITTER_SHA512=33db9a8d9b1e6cd65597b72d0a3be243f02d922ff4775595f73b30f8affa3f1b14edf7749717e13a383a504e7950cebf9a0829e406e20166eaed4bb8ed63a38b
# Optional informational digest only. Verification uses SHA-512.
ARG TREE_SITTER_SHA256=d7ccf512347cac69a151ff174140ae6563ea01c6424b62dd963c977cfa8a0992
ARG LLAMA_COMMIT=6948adc90d77949e7802616d4c030396cf03b9c7
ARG LLAMA_SHA512=8181484b263a7444e249bf307e146acfa65a9cdb0179a6bd05206687555161e733e25cee396497204b6f1fcf544b01ed3e8ada17ee747cbf7c641af197fea99c
# Optional informational digest only. Verification uses SHA-512.
ARG LLAMA_SHA256=3dd865a3c208deeb9082bfe9010b2f09388fc6dc5322328d78f4cf7c1ddfab51
# Optional second-stage hook. Leave empty here. A Rust repo can rebuild from this
# image and install a pinned toolchain in a later stage. See docs/cloud-environment.md.
ARG BRANCHLORE_EXTRA_STAGE=0

ENV DEBIAN_FRONTEND=noninteractive
ENV CC=gcc
ENV CXX=g++
ENV BRANCHLORE_PREFIX=/opt/branchlore
ENV BRANCHLORE_GRAMMARS=/opt/branchlore/build-deps/grammars
ENV PATH="/opt/branchlore/bin:${PATH}"

# apt verifies package signatures by default. Do not pass --allow-unauthenticated.
RUN apt-get update && apt-get install -y --no-install-recommends \
        git sudo ca-certificates curl openssl \
        build-essential cmake ninja-build pkg-config make \
        libsqlite3-dev libssl-dev libboost-json-dev libboost-dev \
        python3 \
    && rm -rf /var/lib/apt/lists/* \
    && (id -u ubuntu >/dev/null 2>&1 || useradd -m -s /bin/bash ubuntu) \
    && usermod -aG sudo ubuntu \
    && echo "ubuntu ALL=(ALL) NOPASSWD:ALL" > /etc/sudoers.d/ubuntu \
    && chmod 0440 /etc/sudoers.d/ubuntu

# Fetch commit archives, check SHA-512, then build. Keep /opt/branchlore root-owned.
RUN set -eu; \
    prefix="${BRANCHLORE_PREFIX}"; \
    src=/tmp/branchlore-src; \
    deps=/tmp/branchlore-deps; \
    mkdir -p "$prefix" "$deps" "$src" "$src/build-deps/grammars"; \
    fetch() { \
        curl -fsSL -o "$2" "$1"; \
        echo "$3  $2" | sha512sum -c -; \
    }; \
    fetch "https://github.com/Springerstine/BranchLore/archive/${BRANCHLORE_COMMIT}.tar.gz" \
        /tmp/branchlore.tar.gz "$BRANCHLORE_SHA512"; \
    tar -xzf /tmp/branchlore.tar.gz -C "$src" --strip-components=1; \
    if grep -q 'rev-parse HEAD' "$src/cmake/build-local-grammars.sh" && ! grep -q 'A verified commit archive has no .git' "$src/cmake/build-local-grammars.sh"; then \
        sed -i 's/if \[ "$(git -C "$src" rev-parse HEAD)" != "$3" \] ||/if [ -e "$src\/.git" ] \&\& { [ "$(git -C "$src" rev-parse HEAD)" != "$3" ] ||/' "$src/cmake/build-local-grammars.sh"; \
        sed -i 's/\[ -n "$(git -C "$src" status --porcelain)" \]; then/[ -n "$(git -C "$src" status --porcelain)" ]; }; then/' "$src/cmake/build-local-grammars.sh"; \
    fi; \
    fetch "https://github.com/libgit2/libgit2/archive/${LIBGIT2_COMMIT}.tar.gz" \
        /tmp/libgit2.tar.gz "$LIBGIT2_SHA512"; \
    tar -xzf /tmp/libgit2.tar.gz -C "$deps"; \
    mv "$deps/libgit2-${LIBGIT2_COMMIT}" "$deps/libgit2"; \
    cmake -S "$deps/libgit2" -B "$deps/git-build" -G Ninja \
        -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_TESTS=OFF -DBUILD_CLI=OFF -DUSE_HTTPS=OFF -DUSE_SSH=OFF \
        -DUSE_SHA256=Builtin -DBUILD_SHARED_LIBS=ON; \
    cmake --build "$deps/git-build" --parallel "$(nproc)" --target install; \
    fetch "https://github.com/tree-sitter/tree-sitter/archive/${TREE_SITTER_COMMIT}.tar.gz" \
        /tmp/tree-sitter.tar.gz "$TREE_SITTER_SHA512"; \
    tar -xzf /tmp/tree-sitter.tar.gz -C "$deps"; \
    mv "$deps/tree-sitter-${TREE_SITTER_COMMIT}" "$deps/tree-sitter"; \
    make -C "$deps/tree-sitter" -j"$(nproc)" install PREFIX="$prefix"; \
    if [ "$BRANCHLORE_WITH_LLAMA" = "1" ]; then \
        fetch "https://github.com/ggml-org/llama.cpp/archive/${LLAMA_COMMIT}.tar.gz" \
            /tmp/llama.tar.gz "$LLAMA_SHA512"; \
        tar -xzf /tmp/llama.tar.gz -C "$deps"; \
        mv "$deps/llama.cpp-${LLAMA_COMMIT}" "$deps/llama.cpp"; \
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
    fetch "https://github.com/tree-sitter/tree-sitter-c/archive/7fa1be1b694b6e763686793d97da01f36a0e5c12.tar.gz" \
        /tmp/grammar-c.tar.gz a0ac5626772315c10815c79e8b9e5a416ce130855d6f9d4cc1107ec03edd400585fb4f260a1029a17be70ce49e7258e87a0e29ca9289341ee4e5bff4876debf5; \
    fetch "https://github.com/tree-sitter/tree-sitter-cpp/archive/f41e1a044c8a84ea9fa8577fdd2eab92ec96de02.tar.gz" \
        /tmp/grammar-cpp.tar.gz de4f1542761967eba4efc0a94a39a1a4f79e3c9196d39cc58de1386cbaf63b7c71126da2c8e633607dadd3e39e51931bc38580bed8e6d2fc34bf18fc613956a4; \
    fetch "https://github.com/tree-sitter/tree-sitter-ruby/archive/71bd32fb7607035768799732addba884a37a6210.tar.gz" \
        /tmp/grammar-ruby.tar.gz 1c0dc353d33befca987cf38b36073d584cc8d4aca6017274d0abcb36826957b245c6737b942f1eed4a464f95bb6917f810562bc399ec55894887f7eebd70ebaa; \
    fetch "https://github.com/tree-sitter/tree-sitter-javascript/archive/44c892e0be055ac465d5eeddae6d3e194424e7de.tar.gz" \
        /tmp/grammar-javascript.tar.gz 64ee625931d44c1a1f5975e164cf29bb7d0298a6f9f4394ac08da24a0f9623fc80aced97cfdc48da7da544c468e0381a9ce8563d0abd689201e7913377a467a1; \
    fetch "https://github.com/tree-sitter/tree-sitter-python/archive/293fdc02038ee2bf0e2e206711b69c90ac0d413f.tar.gz" \
        /tmp/grammar-python.tar.gz 7aaa9f2e439b2870eb4a8f754205e72194ca9eb2d836381453c97e898d1cd5fed4e4d022a342abbcd533920bb0a83dac96b90075cdea2a1a4eb942122b56490a; \
    tar -xzf /tmp/grammar-c.tar.gz -C "$src/build-deps/grammars"; \
    mv "$src/build-deps/grammars/tree-sitter-c-7fa1be1b694b6e763686793d97da01f36a0e5c12" \
        "$src/build-deps/grammars/tree-sitter-c"; \
    tar -xzf /tmp/grammar-cpp.tar.gz -C "$src/build-deps/grammars"; \
    mv "$src/build-deps/grammars/tree-sitter-cpp-f41e1a044c8a84ea9fa8577fdd2eab92ec96de02" \
        "$src/build-deps/grammars/tree-sitter-cpp"; \
    tar -xzf /tmp/grammar-ruby.tar.gz -C "$src/build-deps/grammars"; \
    mv "$src/build-deps/grammars/tree-sitter-ruby-71bd32fb7607035768799732addba884a37a6210" \
        "$src/build-deps/grammars/tree-sitter-ruby"; \
    tar -xzf /tmp/grammar-javascript.tar.gz -C "$src/build-deps/grammars"; \
    mv "$src/build-deps/grammars/tree-sitter-javascript-44c892e0be055ac465d5eeddae6d3e194424e7de" \
        "$src/build-deps/grammars/tree-sitter-javascript"; \
    tar -xzf /tmp/grammar-python.tar.gz -C "$src/build-deps/grammars"; \
    mv "$src/build-deps/grammars/tree-sitter-python-293fdc02038ee2bf0e2e206711b69c90ac0d413f" \
        "$src/build-deps/grammars/tree-sitter-python"; \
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
    chown -R root:root "$prefix"; \
    chmod -R u=rwX,go=rX "$prefix"; \
    rm -rf "$src" "$deps" /tmp/branchlore-src /tmp/branchlore-deps /tmp/*.tar.gz; \
    ldconfig; \
    test "$BRANCHLORE_EXTRA_STAGE" = "0" -o "$BRANCHLORE_EXTRA_STAGE" = "1"

USER ubuntu
WORKDIR /home/ubuntu
