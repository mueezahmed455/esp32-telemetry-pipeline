#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>

#include "codec.hpp"
#include "ring_buffer.hpp"
#include "watchdog.hpp"

int main() {
    using namespace telemetry;

    constexpr std::size_t kSampleCount = 200;
    std::array<SensorSample, kSampleCount> samples{};

    uint64_t ts = 1700000000000ULL;
    int32_t temp = 2350;      // 23.50 C
    uint16_t hum = 5200;      // 52.00 %RH
    uint16_t batt = 3920;     // 3920 mV

    for (std::size_t i = 0; i < kSampleCount; ++i) {
        const int32_t wave = static_cast<int32_t>((i % 20) < 10 ? 2 : -2);
        ts += 1000ULL;
        temp += wave;
        if (i % 4 == 0) {
            hum = static_cast<uint16_t>(hum + ((i % 40) < 20 ? 5 : -5));
        }
        if (i % 25 == 0 && batt > 3300) {
            batt = static_cast<uint16_t>(batt - 1);
        }
        samples[i] = SensorSample{ts, temp, hum, batt};
    }

    // 1. Delta-varint + CRC16 framing & bit-for-bit decode check.
    std::array<uint8_t, 4096> frame_buf{};
    std::size_t encoded_bytes = 0;
    const EncodeStatus enc_status = encode_batch(samples, frame_buf, encoded_bytes);
    assert(enc_status == EncodeStatus::Ok);

    std::array<SensorSample, kSampleCount> decoded{};
    std::size_t decoded_count = 0;
    const DecodeStatus dec_status = decode_batch(
        std::span<const uint8_t>(frame_buf.data(), encoded_bytes), decoded, decoded_count);
    assert(dec_status == DecodeStatus::Ok);
    assert(decoded_count == kSampleCount);
    for (std::size_t i = 0; i < kSampleCount; ++i) {
        assert(decoded[i] == samples[i]);
    }

    const std::size_t raw_bytes = kSampleCount * sizeof(SensorSample);
    const std::size_t payload_bytes = encoded_bytes - kFrameHeaderSize;
    const double ratio = static_cast<double>(raw_bytes) / static_cast<double>(encoded_bytes);

    std::cout << "=== Codec ===\n"
              << "Samples:       " << kSampleCount << "\n"
              << "Raw bytes:     " << raw_bytes << "\n"
              << "Payload bytes: " << payload_bytes << "\n"
              << "Framed bytes:  " << encoded_bytes << " (header " << kFrameHeaderSize << "B)\n"
              << "Ratio:         " << ratio << "x (raw/framed)\n"
              << "Roundtrip:     bit-for-bit identical\n\n";

    // 2. Fixed-memory ring buffer overflow & overwrite-oldest drop tracking.
    RingBuffer<SensorSample, 16> ring;
    for (const auto& s : samples) {
        ring.push(s);
    }
    const auto oldest = ring.peek();
    assert(oldest.has_value());
    assert(*oldest == samples[kSampleCount - 16]);
    assert(ring.full());
    assert(ring.dropped_count() == kSampleCount - 16);

    std::cout << "=== RingBuffer<16> ===\n"
              << "Pushed:        " << kSampleCount << "\n"
              << "Retained:      " << ring.size() << "\n"
              << "Dropped:       " << ring.dropped_count() << "\n"
              << "Oldest ts_ms:  " << oldest->ts_ms << "\n\n";

    // 3. Watchdog supervisor: healthy tick, timeout trip, recovery.
    constexpr uint8_t kTaskSensor = 1;
    constexpr uint8_t kTaskEncoder = 2;
    constexpr uint8_t kTaskUplink = 3;

    TaskWatchdog<4> wdt;
    assert(wdt.register_task(kTaskSensor, 500, 0));
    assert(wdt.register_task(kTaskEncoder, 1000, 0));
    assert(wdt.register_task(kTaskUplink, 1500, 0));

    std::array<uint8_t, 4> timed_out{};
    std::size_t timed_out_count = 0;

    assert(wdt.pet(kTaskSensor, 400));
    assert(wdt.pet(kTaskEncoder, 400));
    assert(wdt.pet(kTaskUplink, 400));
    const bool healthy_t500 = wdt.check(500, timed_out, timed_out_count);
    assert(healthy_t500 && timed_out_count == 0);

    // Sensor task stalls past 500ms timeout while others keep petting.
    assert(wdt.pet(kTaskEncoder, 900));
    assert(wdt.pet(kTaskUplink, 900));
    const bool healthy_t950 = wdt.check(950, timed_out, timed_out_count);
    assert(!healthy_t950 && timed_out_count == 1 && timed_out[0] == kTaskSensor);

    std::cout << "=== TaskWatchdog ===\n"
              << "Check t=500ms:  healthy (resets=" << 0 << ")\n"
              << "Check t=950ms:  timeout task_id=" << static_cast<unsigned>(timed_out[0])
              << " (resets=" << wdt.reset_count() << ")\n";

    // Recover sensor task and verify healthy check.
    assert(wdt.pet(kTaskSensor, 1000));
    assert(wdt.pet(kTaskEncoder, 1000));
    assert(wdt.pet(kTaskUplink, 1000));
    const bool healthy_t1100 = wdt.check(1100, timed_out, timed_out_count);
    assert(healthy_t1100 && timed_out_count == 0);

    std::cout << "Check t=1100ms: recovered (resets=" << wdt.reset_count() << ")\n";
    return 0;
}
