#pragma once

#include <algorithm>
#include <atomic>
#include <exception>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>

namespace lore {
inline unsigned worker_limit() { return std::min(4u, std::max(1u, std::thread::hardware_concurrency())); }

// Runs work(slot, item) once for every item on up to `workers` threads, counting this one.
// Rethrows the first failure after every thread has stopped.
template<class Work>
void parallel(size_t items, unsigned workers, Work work) {
    std::atomic<size_t> next{0};
    std::exception_ptr failure;
    std::mutex guard;
    auto run = [&](unsigned slot) {
        try {
            for (size_t i; (i = next.fetch_add(1, std::memory_order_relaxed)) < items;) work(slot, i);
        } catch (...) {
            next = items;
            std::lock_guard lock(guard);
            if (!failure) failure = std::current_exception();
        }
    };
    std::vector<std::thread> threads;
    threads.reserve(workers);
    try {
        for (unsigned slot = 1; slot < workers; ++slot) threads.emplace_back(run, slot);
    } catch (const std::system_error&) {
        // No more threads to be had. The ones there are will do all the work.
    }
    run(0);
    for (auto& thread : threads) thread.join();
    if (failure) std::rethrow_exception(failure);
}
}
