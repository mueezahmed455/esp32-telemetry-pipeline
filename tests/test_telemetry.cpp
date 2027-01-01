#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <limits>
#include <span>
#include <string_view>

#include "codec.hpp"
#include "ring_buffer.hpp"
#include "watchdog.hpp"

using namespace telemetry;

static void test_zigzag_and_varint() {
    const int64_t signed_cases[] = {
        0,
        1,
        -1,
        2,
        -2,
        127,
        -128,
        32767,
        -32768,
        std::numeric_limits<int32_t>::max(),
        std::numeric_limits<int32_t>::min(),
        std::numeric_limits<int64_t>::max() - 1,
        std::numeric_limits<int64_t>::min() + 1,
        std::numeric_limits<int64_t>::max(),
        std::numeric_limits<int64_t>::min(),
    };
    for (int64_t v : signed_cases) {
        const uint64_t zz = zigzag_encode(v);
        assert(zigzag_decode(zz) == v);
    }

    const uint64_t unsigned_cases[] = {
        0ULL,
        1ULL,
        127ULL,
        128ULL,
        16383ULL,
        16384ULL,
        (1ULL << 32),
        std::numeric_limits<uint64_t>::max() - 1,
        std::numeric_limits<uint64_t>::max(),
    };
    for (uint64_t v : unsigned_cases) {
        std::array<uint8_t, 10> buf{};
        std::size_t off = 0;
        assert(encode_varint(v, buf, off));
        assert(off >= 1 && off <= 10);

        std::size_t dec_off = 0;
        uint64_t out = 0;
        assert(decode_varint(std::span<const uint8_t>(buf.data(), off), dec_off, out));
        assert(out == v);
        assert(dec_off == off);
    }

    // Tight buffer rejection on encode.
    std::array<uint8_t, 1> tiny{};
    std::size_t off = 0;
    assert(!encode_varint(128ULL, tiny, off));

    // Truncated varint rejection.
    const std::array<uint8_t, 2> truncated{0x80U, 0x81U};
    off = 0;
    uint64_t dummy = 0;
    assert(!decode_varint(truncated, off, dummy));

    // 10th byte overflow (>64-bit) rejection.
    std::array<uint8_t, 10> overflow{};
    overflow.fill(0x80U);
    overflow[9] = 0x02U;
    off = 0;
    assert(!decode_varint(overflow, off, dummy));

    // Valid max uint64_t (10th byte == 0x01) must succeed.
    std::array<uint8_t, 10> max_u64{};
    max_u64.fill(0xFFU);
    max_u64[9] = 0x01U;
    off = 0;
    assert(decode_varint(max_u64, off, dummy));
    assert(dummy == std::numeric_limits<uint64_t>::max());
}

static void test_crc16_known_vector() {
    constexpr std::string_view kVec = "123456789";
    const std::span<const uint8_t> bytes(
        reinterpret_cast<const uint8_t*>(kVec.data()), kVec.size());
    assert(crc16_ccitt_false(bytes) == 0x29B1U);

    const std::span<const uint8_t> empty{};
    assert(crc16_ccitt_false(empty) == 0xFFFFU);
}

static void test_batch_roundtrip_and_corruption() {
    // Empty batch.
    {
        std::array<uint8_t, 32> buf{};
        std::size_t written = 0;
        assert(encode_batch({}, buf, written) == EncodeStatus::Ok);
        assert(written == kFrameHeaderSize);

        std::array<SensorSample, 1> out{};
        std::size_t count = 99;
        assert(decode_batch(std::span<const uint8_t>(buf.data(), written), out, count) ==
               DecodeStatus::Ok);
        assert(count == 0);
    }

    // Extremes, negatives, and non-monotonic timestamps (deltas fit in int64_t).
    const std::array<SensorSample, 4> samples{{
        {1700000000000ULL, -4050, 0, 0},
        {1700000000500ULL, std::numeric_limits<int32_t>::min(), 10000, 65535},
        {1699999999000ULL, std::numeric_limits<int32_t>::max(), 5000, 3700},
        {1699999999000ULL + static_cast<uint64_t>(std::numeric_limits<int64_t>::max()),
         0, 2500, 4200},
    }};

    std::array<uint8_t, 256> frame{};
    std::size_t written = 0;
    assert(encode_batch(samples, frame, written) == EncodeStatus::Ok);

    std::array<SensorSample, 4> decoded{};
    std::size_t count = 0;
    const auto valid_frame = std::span<const uint8_t>(frame.data(), written);
    assert(decode_batch(valid_frame, decoded, count) == DecodeStatus::Ok);
    assert(count == samples.size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        assert(decoded[i] == samples[i]);
    }

    // Output buffer too small.
    std::array<SensorSample, 2> small_out{};
    assert(decode_batch(valid_frame, small_out, count) ==
           DecodeStatus::OutputBufferTooSmall);

    // Encode buffer too small.
    std::array<uint8_t, kFrameHeaderSize + 1> small_buf{};
    std::size_t ignored = 0;
    assert(encode_batch(samples, small_buf, ignored) == EncodeStatus::BufferTooSmall);

    // Truncated frame.
    assert(decode_batch(valid_frame.subspan(0, kFrameHeaderSize - 1), decoded, count) ==
           DecodeStatus::TruncatedFrame);
    assert(decode_batch(valid_frame.subspan(0, written - 1), decoded, count) ==
           DecodeStatus::LengthMismatch);

    // Trailing garbage byte.
    std::array<uint8_t, 256> extended = frame;
    extended[written] = 0xAAU;
    assert(decode_batch(std::span<const uint8_t>(extended.data(), written + 1), decoded,
                        count) == DecodeStatus::LengthMismatch);

    // Header field tampering.
    {
        auto bad = frame;
        bad[0] ^= 0x01U;
        assert(decode_batch(std::span<const uint8_t>(bad.data(), written), decoded,
                            count) == DecodeStatus::BadMagic);
    }
    {
        auto bad = frame;
        bad[2] = 0x02U;
        assert(decode_batch(std::span<const uint8_t>(bad.data(), written), decoded,
                            count) == DecodeStatus::UnsupportedVersion);
    }
    {
        auto bad = frame;
        bad[3] = 0x01U;
        assert(decode_batch(std::span<const uint8_t>(bad.data(), written), decoded,
                            count) == DecodeStatus::BadFlags);
    }
    {
        auto bad = frame;
        bad[4] ^= 0x01U;
        assert(decode_batch(std::span<const uint8_t>(bad.data(), written), decoded,
                            count) == DecodeStatus::CrcMismatch);
    }
    // Single-bit payload flip.
    {
        auto bad = frame;
        bad[kFrameHeaderSize] ^= 0x40U;
        assert(decode_batch(std::span<const uint8_t>(bad.data(), written), decoded,
                            count) == DecodeStatus::CrcMismatch);
    }
    // CRC field flip.
    {
        auto bad = frame;
        bad[8] ^= 0x80U;
        assert(decode_batch(std::span<const uint8_t>(bad.data(), written), decoded,
                            count) == DecodeStatus::CrcMismatch);
    }
}

static void test_decode_timestamp_bounds() {
    auto encode_raw_two = [](uint64_t ts0, int64_t dt, std::array<uint8_t, 64>& buf) {
        std::size_t off = kFrameHeaderSize;
        assert(encode_varint(ts0, buf, off));
        assert(encode_varint(zigzag_encode(0), buf, off));
        assert(encode_varint(0, buf, off));
        assert(encode_varint(0, buf, off));
        assert(encode_varint(zigzag_encode(dt), buf, off));
        assert(encode_varint(zigzag_encode(0), buf, off));
        assert(encode_varint(0, buf, off));
        assert(encode_varint(0, buf, off));
        const std::size_t payload_len = off - kFrameHeaderSize;
        buf[0] = kFrameMagic0;
        buf[1] = kFrameMagic1;
        buf[2] = kFrameVersion;
        buf[3] = kFrameFlags;
        detail::write_u16_le(buf, 4, 2);
        detail::write_u16_le(buf, 6, static_cast<uint16_t>(payload_len));
        uint16_t crc = crc16_ccitt_false(std::span<const uint8_t>(buf.data(), 8));
        crc = crc16_ccitt_false(
            std::span<const uint8_t>(buf.data() + kFrameHeaderSize, payload_len), crc);
        detail::write_u16_le(buf, 8, crc);
        return off;
    };

    std::array<uint8_t, 64> buf{};
    std::array<SensorSample, 2> out{};
    std::size_t count = 0;

    // Underflow below 0 (including INT64_MIN delta).
    std::size_t n = encode_raw_two(100ULL, -101, buf);
    assert(decode_batch(std::span<const uint8_t>(buf.data(), n), out, count) ==
           DecodeStatus::ValueOutOfRange);
    n = encode_raw_two(static_cast<uint64_t>(std::numeric_limits<int64_t>::max()),
                       std::numeric_limits<int64_t>::min(), buf);
    assert(decode_batch(std::span<const uint8_t>(buf.data(), n), out, count) ==
           DecodeStatus::ValueOutOfRange);

    // Overflow past UINT64_MAX.
    n = encode_raw_two(std::numeric_limits<uint64_t>::max() - 5, 6, buf);
    assert(decode_batch(std::span<const uint8_t>(buf.data(), n), out, count) ==
           DecodeStatus::ValueOutOfRange);

    // Exact boundaries succeed.
    n = encode_raw_two(100ULL, -100, buf);
    assert(decode_batch(std::span<const uint8_t>(buf.data(), n), out, count) ==
           DecodeStatus::Ok);
    assert(count == 2 && out[1].ts_ms == 0ULL);

    n = encode_raw_two(std::numeric_limits<uint64_t>::max() - 5, 5, buf);
    assert(decode_batch(std::span<const uint8_t>(buf.data(), n), out, count) ==
           DecodeStatus::Ok);
    assert(count == 2 && out[1].ts_ms == std::numeric_limits<uint64_t>::max());
}

static void test_ring_buffer() {
    RingBuffer<int, 4> rb;
    assert(rb.empty());
    assert(!rb.full());
    assert(rb.capacity() == 4);
    assert(rb.size() == 0);
    assert(rb.dropped_count() == 0);
    assert(!rb.peek().has_value());
    assert(!rb.pop().has_value());

    rb.push(10);
    rb.push(20);
    rb.push(30);
    rb.push(40);
    assert(rb.full());
    assert(rb.dropped_count() == 0);
    assert(*rb.peek() == 10);

    // Overflow overwrites oldest (10, 20).
    rb.push(50);
    rb.push(60);
    assert(rb.size() == 4);
    assert(rb.full());
    assert(rb.dropped_count() == 2);
    assert(*rb.peek() == 30);

    assert(*rb.pop() == 30);
    assert(*rb.pop() == 40);
    assert(*rb.pop() == 50);
    assert(*rb.pop() == 60);
    assert(rb.empty());
    assert(!rb.pop().has_value());
    assert(rb.dropped_count() == 2);

    rb.clear();
    assert(rb.empty());
    assert(rb.dropped_count() == 0);
}

static void test_watchdog() {
    TaskWatchdog<2> wdt;
    assert(!wdt.register_task(1, 0, 0));
    assert(wdt.register_task(1, 100, 0));
    assert(!wdt.register_task(1, 200, 0));  // duplicate
    assert(wdt.register_task(2, 300, 0));
    assert(!wdt.register_task(3, 100, 0));  // table full
    assert(wdt.registered_count() == 2);
    assert(!wdt.pet(99, 10));  // unknown task

    std::array<uint8_t, 2> ids{};
    std::size_t n = 0;

    // Exact deadline is still healthy.
    assert(wdt.check(100, ids, n));
    assert(n == 0);
    assert(wdt.reset_count() == 0);

    // Task 1 misses deadline by 1ms; task 2 is still healthy.
    assert(!wdt.check(101, ids, n));
    assert(n == 1 && ids[0] == 1);
    assert(wdt.reset_count() == 1);

    // Pet task 1 at t=80, then a backward timestamp pet at t=50 must not regress it.
    assert(wdt.pet(1, 80));
    assert(wdt.pet(1, 50));
    assert(wdt.check(180, ids, n));
    assert(n == 0);
    assert(wdt.reset_count() == 1);

    assert(!wdt.check(181, ids, n));
    assert(n == 1 && ids[0] == 1);
    assert(wdt.reset_count() == 2);

    // Both tasks time out at t=301.
    assert(!wdt.check(301, ids, n));
    assert(n == 2 && ids[0] == 1 && ids[1] == 2);
    assert(wdt.reset_count() == 3);

    // Pet both tasks to recover.
    assert(wdt.pet(1, 301));
    assert(wdt.pet(2, 301));
    assert(wdt.check(400, ids, n));
    assert(n == 0);
    assert(wdt.reset_count() == 3);
}

int main() {
    test_zigzag_and_varint();
    test_crc16_known_vector();
    test_batch_roundtrip_and_corruption();
    test_decode_timestamp_bounds();
    test_ring_buffer();
    test_watchdog();
    std::cout << "All telemetry tests passed.\n";
    return 0;
}
