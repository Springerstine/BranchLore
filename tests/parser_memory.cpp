// The memory limits around Tree-sitter, and the state that the pinned grammars write into its buffer. The real
// buffer is inside a larger object, where a write past the end goes unseen, so this gives the scanners their own.
#include "adapters/parser_heap.hpp"

#include <tree_sitter/api.h>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#define SCANNER(lang)                                                                      \
    void* tree_sitter_##lang##_external_scanner_create();                                  \
    void tree_sitter_##lang##_external_scanner_destroy(void*);                             \
    unsigned tree_sitter_##lang##_external_scanner_serialize(void*, char*);                \
    void tree_sitter_##lang##_external_scanner_deserialize(void*, const char*, unsigned);
extern "C" {
SCANNER(python)
SCANNER(ruby)
}

namespace {
constexpr size_t limit = 1024; // TREE_SITTER_SERIALIZATION_BUFFER_SIZE
#ifdef __SANITIZE_ADDRESS__
constexpr size_t guard = 0; // so that the sanitizer sees the first byte past the end
#else
constexpr size_t guard = 16;
#endif
constexpr char mark = 0x5a;

struct Scanner {
    void* (*create)();
    void (*destroy)(void*);
    unsigned (*serialize)(void*, char*);
    void (*deserialize)(void*, const char*, unsigned);
};
#define USE(lang) Scanner{tree_sitter_##lang##_external_scanner_create, tree_sitter_##lang##_external_scanner_destroy, \
                          tree_sitter_##lang##_external_scanner_serialize, tree_sitter_##lang##_external_scanner_deserialize}

// What the scanner writes after reading `state`, or "overflow".
std::string written(const Scanner& scanner, const std::string& state) {
    void* self = scanner.create();
    scanner.deserialize(self, state.data(), static_cast<unsigned>(state.size()));
    std::unique_ptr<char[]> buffer(new char[limit + guard]);
    std::fill_n(buffer.get(), limit + guard, mark);
    const size_t size = scanner.serialize(self, buffer.get());
    bool clean = size <= limit;
    for (size_t i = limit; i < limit + guard; ++i) clean &= buffer[i] == mark;
    scanner.destroy(self);
    return clean ? std::string(buffer.get(), size) : "overflow";
}

// Python: open string delimiters, then indents of two bytes each.
std::string python_state(int delimiters, int indents) {
    std::string state{'\0', static_cast<char>(delimiters)};
    state.append(static_cast<size_t>(delimiters), '\1');
    for (int i = 1; i <= indents; ++i) {
        state += static_cast<char>(i & 0xff);
        state += static_cast<char>(i >> 8);
    }
    return state;
}

// Ruby: no literals, then heredocs whose state takes `size` bytes in all.
std::string ruby_state(size_t size) {
    std::string state{'\0', '\5'};
    for (int i = 0; i < 5; ++i) {
        const size_t word = i < 4 ? 250 : size - state.size() - 4;
        state += std::string(3, '\0') + static_cast<char>(word) + std::string(word, 'A');
    }
    return state;
}

// Whether the heap refuses the request by leaving through its escape.
template <class F> bool refused(lore::Heap& heap, F request) {
    std::jmp_buf escape;
    heap.escape = &escape;
    if (setjmp(escape)) {
        heap.escape = nullptr;
        return true;
    }
    request();
    heap.escape = nullptr;
    return false;
}
}

int main() {
    int failures = 0;
    auto expect = [&](bool ok, const std::string& what) {
        std::cout << (ok ? "ok: " : "FAILED: ") << what << std::endl;
        failures += !ok;
    };

    static lore::Heap heap;
    heap.left = UINT64_MAX;
    static void* kept = heap.take(nullptr, 8);
    std::memcpy(kept, "retained", 8);
    expect(refused(heap, [] { heap.zeroed(SIZE_MAX / 2 + 2, 2); }), "a product that wraps to a small size is refused");
    expect(refused(heap, [] { heap.zeroed(2, SIZE_MAX / 2 + 2); }), "in either order");
    expect(refused(heap, [] { heap.take(nullptr, SIZE_MAX); }), "a size that wraps with its header is refused");
    expect(refused(heap, [] { heap.take(kept, SIZE_MAX - 8); }), "also when growing");
    expect(!std::memcmp(kept, "retained", 8), "a refused growth keeps the old memory");
    heap.left = 100;
    expect(refused(heap, [] { heap.take(nullptr, 101); }), "more than the budget is refused");
    expect(heap.left == 100, "and costs nothing");
    expect(!refused(heap, [] { heap.zeroed(0, SIZE_MAX); }) && !refused(heap, [] { heap.zeroed(10, 10); }) &&
           heap.left == 0, "what fits is given");
    heap.clear();

    const auto python = USE(python), ruby = USE(ruby);
    for (int delimiters : {0, 1, 2, 3, 254, 255}) {
        const auto name = "python with " + std::to_string(delimiters) + " open strings and deep indents ";
        const auto state = written(python, python_state(delimiters, 700));
        const size_t whole = 2 + delimiters + (limit - 2 - delimiters) / 2 * 2;
        expect(state != "overflow", name + "stays in the buffer");
        expect(state == python_state(delimiters, 700).substr(0, whole), name + "keeps the outer indents that fit");
        expect(written(python, state) == state, name + "reads back what it wrote");
    }
    for (size_t size : {limit - 1, limit, limit + 1, limit + 2, limit + 3}) {
        const auto state = written(ruby, ruby_state(size));
        expect(state == (size <= limit ? ruby_state(size) : ""),
               "ruby heredocs of " + std::to_string(size) + " bytes are kept whole or dropped");
    }
    return failures != 0;
}
