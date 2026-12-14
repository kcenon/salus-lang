#include "kcenon_handle_registry.hpp"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

using salus::kcenon_rt::GenSlotTable;

namespace {

void test_bit_splits() {
    static_assert(GenSlotTable<std::shared_ptr<int>, 16>::kIdxBits == 8);
    static_assert(GenSlotTable<std::shared_ptr<int>, 16>::kGenBits == 23);
    static_assert(GenSlotTable<std::shared_ptr<int>, 255>::kIdxBits == 8);
    static_assert(GenSlotTable<std::shared_ptr<int>, 255>::kGenBits == 23);
    static_assert(GenSlotTable<std::shared_ptr<int>, 256>::kIdxBits == 9);
    static_assert(GenSlotTable<std::shared_ptr<int>, 256>::kGenBits == 22);
    static_assert(GenSlotTable<std::shared_ptr<int>, 1024>::kIdxBits == 16);
    static_assert(GenSlotTable<std::shared_ptr<int>, 1024>::kGenBits == 15);
}

void test_aba_and_full_table() {
    GenSlotTable<std::shared_ptr<int>, 4> tbl;
    std::vector<int32_t> handles;
    for (int i = 0; i < 4; ++i) {
        int32_t h = tbl.alloc_locked(std::make_shared<int>(100 + i), -99);
        assert(h >= 1);
        handles.push_back(h);
    }
    // Table is full.
    assert(tbl.alloc_locked(std::make_shared<int>(999), -99) == -99);

    // Free slot 0 and reallocate -> must produce a distinct handle (generation incremented).
    int32_t old_h = handles[0];
    std::shared_ptr<int> taken;
    assert(tbl.take_locked(old_h, taken));
    assert(taken && *taken == 100);
    taken.reset();
    // Double free must fail.
    assert(!tbl.take_locked(old_h, taken));
    assert(!taken);

    int32_t new_h = tbl.alloc_locked(std::make_shared<int>(200), -99);
    assert(new_h >= 1);
    assert(new_h != old_h);

    // ABA attack: stale handle must not resolve to the newly allocated object.
    assert(!tbl.get_locked(old_h));
    assert(!tbl.take_locked(old_h, taken));
    assert(!taken);

    // New handle resolves cleanly.
    auto cur = tbl.get_locked(new_h);
    assert(cur && *cur == 200);

    // Invalid handles fail closed.
    assert(!tbl.get_locked(0));
    assert(!tbl.get_locked(-1));
    assert(!tbl.get_locked(0x7fffffff));
}

void test_generation_wraparound() {
    GenSlotTable<std::shared_ptr<int>, 2> tbl;
    // Set slot 0 generation to kGenMask so next allocation wraps cleanly to 1 (never 0).
    tbl.gens[0] = GenSlotTable<std::shared_ptr<int>, 2>::kGenMask;
    int32_t h = tbl.alloc_locked(std::make_shared<int>(42), -1);
    assert(h >= 1);
    std::size_t idx = 0;
    uint32_t gen = 0;
    assert((GenSlotTable<std::shared_ptr<int>, 2>::decode(h, idx, gen)));
    assert(idx == 0);
    assert(gen == 1u);
    auto v = tbl.get_locked(h);
    assert(v && *v == 42);
    std::shared_ptr<int> taken;
    assert(tbl.take_locked(h, taken));
    assert(taken && *taken == 42);
    assert(!tbl.get_locked(h));
}

void test_concurrent_one_million_ops() {
    GenSlotTable<std::shared_ptr<int>, 64> tbl;
    std::mutex mu;
    constexpr int kThreads = 8;
    constexpr int kItersPerThread = 125000; // 8 * 125k = 1,000,000 acquire/release ops
    std::atomic<int64_t> completed{0};

    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&, t]() {
            for (int i = 0; i < kItersPerThread; ++i) {
                int32_t h = -1;
                {
                    std::lock_guard<std::mutex> lk(mu);
                    h = tbl.alloc_locked(std::make_shared<int>(t * 1000000 + i), -1);
                }
                if (h >= 1) {
                    std::shared_ptr<int> got;
                    {
                        std::lock_guard<std::mutex> lk(mu);
                        got = tbl.get_locked(h);
                    }
                    assert(got && *got == t * 1000000 + i);
                    std::shared_ptr<int> taken;
                    {
                        std::lock_guard<std::mutex> lk(mu);
                        bool ok = tbl.take_locked(h, taken);
                        assert(ok);
                        // Immediate stale-handle check after take.
                        assert(!tbl.get_locked(h));
                    }
                    assert(taken && *taken == t * 1000000 + i);
                    completed.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }
    for (auto& w : workers) w.join();
    assert(completed.load() == static_cast<int64_t>(kThreads) * kItersPerThread);
}

} // namespace

int main() {
    test_bit_splits();
    test_aba_and_full_table();
    test_generation_wraparound();
    test_concurrent_one_million_ops();
    std::cout << "SALUS_GEN_SLOT_TABLE_OK\n";
    return 0;
}
