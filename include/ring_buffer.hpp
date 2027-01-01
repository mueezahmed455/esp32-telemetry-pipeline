#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <utility>

namespace telemetry {

// Fixed-capacity, zero-heap FIFO ring buffer.
// When full, push() overwrites the oldest entry and increments dropped_count().
template <typename T, std::size_t N>
class RingBuffer {
    static_assert(N > 0, "RingBuffer capacity must be greater than zero");

public:
    constexpr RingBuffer() noexcept = default;

    void push(const T& item) {
        if (count_ == N) {
            head_ = advance(head_);
            ++dropped_;
        } else {
            ++count_;
        }
        const std::size_t tail = (head_ + count_ - 1) % N;
        storage_[tail] = item;
    }

    void push(T&& item) {
        if (count_ == N) {
            head_ = advance(head_);
            ++dropped_;
        } else {
            ++count_;
        }
        const std::size_t tail = (head_ + count_ - 1) % N;
        storage_[tail] = std::move(item);
    }

    std::optional<T> pop() {
        if (count_ == 0) {
            return std::nullopt;
        }
        std::optional<T> out = std::move(storage_[head_]);
        head_ = advance(head_);
        --count_;
        return out;
    }

    std::optional<T> peek() const {
        if (count_ == 0) {
            return std::nullopt;
        }
        return storage_[head_];
    }

    void clear() noexcept {
        head_ = 0;
        count_ = 0;
        dropped_ = 0;
    }

    constexpr std::size_t capacity() const noexcept { return N; }
    std::size_t size() const noexcept { return count_; }
    bool empty() const noexcept { return count_ == 0; }
    bool full() const noexcept { return count_ == N; }
    std::size_t dropped_count() const noexcept { return dropped_; }

private:
    static constexpr std::size_t advance(std::size_t idx) noexcept {
        return (idx + 1 == N) ? 0 : idx + 1;
    }

    std::array<T, N> storage_{};
    std::size_t head_ = 0;
    std::size_t count_ = 0;
    std::size_t dropped_ = 0;
};

}  // namespace telemetry
