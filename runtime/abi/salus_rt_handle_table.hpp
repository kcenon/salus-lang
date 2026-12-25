#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace salus::rt {

template <typename SlotT, std::size_t kMaxSlots>
struct GenSlotTable {
    static_assert(kMaxSlots >= 1 && kMaxSlots <= 65535, "kMaxSlots must fit in 16-bit 1-based index");

    // Preserve 23-bit generation parity with C99 shims for tables <= 255 slots,
    // 22-bit generation for tables <= 511 slots (e.g. 256-slot container registry),
    // and 15-bit generation for larger tables up to 65535 slots.
    static constexpr uint32_t kIdxBits = (kMaxSlots <= 255u) ? 8u : ((kMaxSlots <= 511u) ? 9u : 16u);
    static constexpr uint32_t kGenBits = 31u - kIdxBits;
    static constexpr uint32_t kIdxMask = (1u << kIdxBits) - 1u;
    static constexpr uint32_t kGenMask = (1u << kGenBits) - 1u;

    std::array<SlotT, kMaxSlots> slots{};
    std::array<uint32_t, kMaxSlots> gens{};

    static int32_t encode(std::size_t idx, uint32_t gen) noexcept {
        return static_cast<int32_t>(((gen & kGenMask) << kIdxBits) | static_cast<uint32_t>(idx + 1u));
    }

    static bool decode(int32_t handle, std::size_t& out_idx, uint32_t& out_gen) noexcept {
        if (handle < 1) return false;
        const uint32_t u = static_cast<uint32_t>(handle);
        const uint32_t raw_idx = u & kIdxMask;
        if (raw_idx == 0u) return false;
        const std::size_t idx = static_cast<std::size_t>(raw_idx - 1u);
        const uint32_t gen = u >> kIdxBits;
        if (idx >= kMaxSlots || gen == 0u) return false;
        out_idx = idx;
        out_gen = gen;
        return true;
    }

    int32_t alloc_locked(SlotT&& slot, int32_t err_full) noexcept {
        for (std::size_t i = 0; i < kMaxSlots; ++i) {
            if (!slots[i]) {
                uint32_t next_gen = (gens[i] & kGenMask) + 1u;
                if (next_gen == 0u || next_gen > kGenMask) next_gen = 1u;
                gens[i] = next_gen;
                slots[i] = std::move(slot);
                return encode(i, next_gen);
            }
        }
        return err_full;
    }

    SlotT get_locked(int32_t handle) const noexcept {
        std::size_t idx = 0;
        uint32_t gen = 0;
        if (!decode(handle, idx, gen)) return SlotT{};
        if (!slots[idx] || gens[idx] != gen) return SlotT{};
        return slots[idx];
    }

    bool take_locked(int32_t handle, SlotT& out_slot) noexcept {
        std::size_t idx = 0;
        uint32_t gen = 0;
        if (!decode(handle, idx, gen)) return false;
        if (!slots[idx] || gens[idx] != gen) return false;
        out_slot = std::move(slots[idx]);
        slots[idx] = SlotT{};
        return true;
    }

    std::array<SlotT, kMaxSlots> drain_locked() noexcept(
        std::is_nothrow_default_constructible_v<SlotT> &&
        std::is_nothrow_move_constructible_v<SlotT> &&
        std::is_nothrow_move_assignable_v<SlotT> &&
        noexcept(static_cast<bool>(std::declval<SlotT&>()))) {
        std::array<SlotT, kMaxSlots> out{};
        std::size_t out_idx = 0;
        for (std::size_t i = 0; i < kMaxSlots; ++i) {
            if (slots[i]) {
                out[out_idx++] = std::move(slots[i]);
                slots[i] = SlotT{};
            }
        }
        return out;
    }
};

struct ExitQuiesceRegistry {
    using QuiesceFn = void (*)() noexcept;
    using WorkerCheckFn = bool (*)() noexcept;
    static constexpr std::size_t kMaxHooks = 8;

    std::array<std::atomic<QuiesceFn>, kMaxHooks> quiesce_fns{};
    std::array<std::atomic<WorkerCheckFn>, kMaxHooks> worker_checks{};

    void register_pool_quiesce(QuiesceFn fn) noexcept {
        if (!fn) return;
        for (std::size_t i = 0; i < kMaxHooks; ++i) {
            QuiesceFn cur = quiesce_fns[i].load(std::memory_order_acquire);
            if (cur == fn) return;
            if (cur == nullptr) {
                if (quiesce_fns[i].compare_exchange_strong(cur, fn, std::memory_order_acq_rel) ||
                    cur == fn) {
                    return;
                }
            }
        }
    }

    void unregister_pool_quiesce(QuiesceFn fn) noexcept {
        if (!fn) return;
        for (std::size_t i = 0; i < kMaxHooks; ++i) {
            QuiesceFn expected = fn;
            (void)quiesce_fns[i].compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
        }
    }

    void register_worker_check(WorkerCheckFn fn) noexcept {
        if (!fn) return;
        for (std::size_t i = 0; i < kMaxHooks; ++i) {
            WorkerCheckFn cur = worker_checks[i].load(std::memory_order_acquire);
            if (cur == fn) return;
            if (cur == nullptr) {
                if (worker_checks[i].compare_exchange_strong(cur, fn, std::memory_order_acq_rel) ||
                    cur == fn) {
                    return;
                }
            }
        }
    }

    bool is_any_pool_worker() const noexcept {
        for (std::size_t i = 0; i < kMaxHooks; ++i) {
            if (const auto fn = worker_checks[i].load(std::memory_order_acquire)) {
                if (fn()) return true;
            }
        }
        return false;
    }

    bool quiesce_all_pools() noexcept {
        if (is_any_pool_worker()) return false;
        for (std::size_t i = 0; i < kMaxHooks; ++i) {
            if (const auto fn = quiesce_fns[i].load(std::memory_order_acquire)) {
                fn();
            }
        }
        return true;
    }

    std::size_t active_pool_quiesce_count() const noexcept {
        std::size_t cnt = 0;
        for (std::size_t i = 0; i < kMaxHooks; ++i) {
            if (quiesce_fns[i].load(std::memory_order_acquire) != nullptr) ++cnt;
        }
        return cnt;
    }
};
static_assert(std::is_trivially_destructible_v<ExitQuiesceRegistry>);

inline ExitQuiesceRegistry& exit_quiesce_registry() noexcept {
    static ExitQuiesceRegistry reg;
    return reg;
}

} // namespace salus::rt

namespace salus::kcenon_rt {

template <typename SlotT, std::size_t kMaxSlots>
using GenSlotTable = salus::rt::GenSlotTable<SlotT, kMaxSlots>;

} // namespace salus::kcenon_rt
