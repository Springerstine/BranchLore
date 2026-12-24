// The memory limits around Tree-sitter.
#include "adapters/parser_heap.hpp"

#include <iostream>
#include <string>

namespace {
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
    return failures != 0;
}
