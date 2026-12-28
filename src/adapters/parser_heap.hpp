#pragma once
#include <algorithm>
#include <csetjmp>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace lore {
// Tree-sitter's memory, and a limit on its work in bytes allocated or read. Broken input can make one step
// copy gigabytes or read the rest of the file again for every token, and Tree-sitter does not ask the caller
// in between. Going over the limit leaves it by longjmp, which C code allows, and frees all of its memory.
// Only the state of the grammar's scanner, under a kilobyte, is not in its hands and stays behind. The
// graph stores the result, so there that happens once for each such text, but slice and impact try again each time.
// A thread works on one file at a time.
struct Heap {
    struct alignas(std::max_align_t) Block { Block *before, *after; };
    Block all{&all, &all};
    uint64_t left = 0;
    std::jmp_buf* escape = nullptr;

    static Block* block(void* memory) { return static_cast<Block*>(memory) - 1; }

    void link(Block* b) {
        *b = {&all, all.after};
        b->before->after = b->after->before = b;
    }

    static void unlink(Block* b) {
        b->before->after = b->after;
        b->after->before = b->before;
    }

    // Leaves the parser, or stops as Tree-sitter's own allocator does. It cannot report a failure.
    [[noreturn]] void refuse() {
        if (escape) std::longjmp(*escape, 1);
        std::abort();
    }

    void spend(size_t bytes) {
        if (escape && bytes > left) refuse();
        left -= std::min<uint64_t>(bytes, left);
    }

    void* take(void* old, size_t size) {
        if (size > SIZE_MAX - sizeof(Block)) refuse();
        spend(size);
        if (old) unlink(block(old));
        auto* b = static_cast<Block*>(std::realloc(old ? block(old) : nullptr, sizeof(Block) + size));
        if (!b) {
            if (old) link(block(old));
            refuse();
        }
        link(b);
        return b + 1;
    }

    void* zeroed(size_t count, size_t each) {
        if (count && each > SIZE_MAX / count) refuse();
        return std::memset(take(nullptr, count * each), 0, count * each);
    }

    static void release(void* memory) {
        if (!memory) return;
        unlink(block(memory));
        std::free(block(memory));
    }

    void clear() { while (all.after != &all) release(all.after + 1); }
};

// One bounded heap for every Tree-sitter parse on this thread, including Rust and TypeScript.
inline Heap& parser_heap() {
    thread_local Heap heap;
    return heap;
}
}
