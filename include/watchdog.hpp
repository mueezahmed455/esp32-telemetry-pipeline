#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace telemetry {

// Deterministic, zero-heap task watchdog supervisor.
// A task times out when (now_ms - last_pet_ms) > timeout_ms.
template <std::size_t MaxTasks = 8>
class TaskWatchdog {
    static_assert(MaxTasks > 0, "TaskWatchdog requires at least one task slot");

public:
    constexpr TaskWatchdog() noexcept = default;

    bool register_task(uint8_t task_id, uint64_t timeout_ms,
                       uint64_t now_ms) noexcept {
        if (timeout_ms == 0) {
            return false;
        }
        for (const auto& slot : slots_) {
            if (slot.active && slot.task_id == task_id) {
                return false;
            }
        }
        for (auto& slot : slots_) {
            if (!slot.active) {
                slot = TaskSlot{task_id, timeout_ms, now_ms, true};
                ++registered_;
                return true;
            }
        }
        return false;
    }

    bool pet(uint8_t task_id, uint64_t now_ms) noexcept {
        for (auto& slot : slots_) {
            if (slot.active && slot.task_id == task_id) {
                if (now_ms >= slot.last_pet_ms) {
                    slot.last_pet_ms = now_ms;
                }
                return true;
            }
        }
        return false;
    }

    // Returns true if all registered tasks are within timeout.
    // On timeout, records up to timed_out_ids.size() IDs and increments reset_count().
    bool check(uint64_t now_ms, std::span<uint8_t> timed_out_ids,
               std::size_t& timed_out_count) noexcept {
        timed_out_count = 0;
        bool any_timeout = false;

        for (const auto& slot : slots_) {
            if (!slot.active) {
                continue;
            }
            if (now_ms > slot.last_pet_ms &&
                (now_ms - slot.last_pet_ms) > slot.timeout_ms) {
                any_timeout = true;
                if (timed_out_count < timed_out_ids.size()) {
                    timed_out_ids[timed_out_count] = slot.task_id;
                    ++timed_out_count;
                }
            }
        }

        if (any_timeout) {
            ++reset_count_;
            return false;
        }
        return true;
    }

    std::size_t registered_count() const noexcept { return registered_; }
    std::size_t reset_count() const noexcept { return reset_count_; }

private:
    struct TaskSlot {
        uint8_t task_id = 0;
        uint64_t timeout_ms = 0;
        uint64_t last_pet_ms = 0;
        bool active = false;
    };

    std::array<TaskSlot, MaxTasks> slots_{};
    std::size_t registered_ = 0;
    std::size_t reset_count_ = 0;
};

}  // namespace telemetry
