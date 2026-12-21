#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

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

    std::vector<SlotT> drain_locked() {
        std::vector<SlotT> out;
        for (std::size_t i = 0; i < kMaxSlots; ++i) {
            if (slots[i]) {
                out.push_back(std::move(slots[i]));
                slots[i] = SlotT{};
            }
        }
        return out;
    }
};

} // namespace salus::rt

namespace salus::kcenon_rt {

template <typename SlotT, std::size_t kMaxSlots>
using GenSlotTable = salus::rt::GenSlotTable<SlotT, kMaxSlots>;

} // namespace salus::kcenon_rt
