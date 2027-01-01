#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

namespace telemetry {

struct SensorSample {
    uint64_t ts_ms = 0;
    int32_t temp_centi_c = 0;
    uint16_t humidity_bp = 0;
    uint16_t battery_mv = 0;

    bool operator==(const SensorSample&) const = default;
};

inline constexpr uint8_t kFrameMagic0 = 0xE5;
inline constexpr uint8_t kFrameMagic1 = 0x32;
inline constexpr uint8_t kFrameVersion = 0x01;
inline constexpr uint8_t kFrameFlags = 0x00;
// Frame header layout (little-endian, 10 bytes):
// [0..1] magic (0xE5, 0x32)
// [2]    version (0x01)
// [3]    flags (0x00)
// [4..5] sample count (uint16_t)
// [6..7] payload length in bytes (uint16_t)
// [8..9] CRC-16/CCITT-FALSE over header[0..7] followed by payload bytes
inline constexpr std::size_t kFrameHeaderSize = 10;

enum class EncodeStatus {
    Ok,
    TooManySamples,
    PayloadTooLarge,
    BufferTooSmall,
};

enum class DecodeStatus {
    Ok,
    TruncatedFrame,
    BadMagic,
    UnsupportedVersion,
    BadFlags,
    LengthMismatch,
    CrcMismatch,
    MalformedVarint,
    ValueOutOfRange,
    OutputBufferTooSmall,
};

constexpr uint64_t zigzag_encode(int64_t value) noexcept {
    const uint64_t uv = static_cast<uint64_t>(value);
    return (uv << 1) ^ (0ULL - (uv >> 63));
}

constexpr int64_t zigzag_decode(uint64_t value) noexcept {
    return static_cast<int64_t>((value >> 1) ^ (0ULL - (value & 1ULL)));
}

inline uint16_t crc16_ccitt_false(std::span<const uint8_t> data,
                                  uint16_t init = 0xFFFFU) noexcept {
    uint16_t crc = init;
    for (uint8_t byte : data) {
        crc ^= static_cast<uint16_t>(static_cast<uint16_t>(byte) << 8);
        for (int bit = 0; bit < 8; ++bit) {
            if ((crc & 0x8000U) != 0U) {
                crc = static_cast<uint16_t>((crc << 1) ^ 0x1021U);
            } else {
                crc = static_cast<uint16_t>(crc << 1);
            }
        }
    }
    return crc;
}

inline bool encode_varint(uint64_t value, std::span<uint8_t> out,
                          std::size_t& offset) noexcept {
    do {
        if (offset >= out.size()) {
            return false;
        }
        uint8_t byte = static_cast<uint8_t>(value & 0x7FU);
        value >>= 7;
        if (value != 0) {
            byte = static_cast<uint8_t>(byte | 0x80U);
        }
        out[offset++] = byte;
    } while (value != 0);
    return true;
}

inline bool decode_varint(std::span<const uint8_t> in, std::size_t& offset,
                          uint64_t& value) noexcept {
    uint64_t result = 0;
    unsigned shift = 0;
    for (int i = 0; i < 10; ++i) {
        if (offset >= in.size()) {
            return false;
        }
        const uint8_t byte = in[offset++];
        // Reject values that exceed 64 bits on the 10th byte.
        if (i == 9 && (byte & 0xFEU) != 0U) {
            return false;
        }
        result |= static_cast<uint64_t>(byte & 0x7FU) << shift;
        if ((byte & 0x80U) == 0U) {
            value = result;
            return true;
        }
        shift += 7;
    }
    return false;
}

namespace detail {

inline void write_u16_le(std::span<uint8_t> out, std::size_t offset,
                         uint16_t value) noexcept {
    out[offset] = static_cast<uint8_t>(value & 0xFFU);
    out[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFFU);
}

inline uint16_t read_u16_le(std::span<const uint8_t> in,
                            std::size_t offset) noexcept {
    return static_cast<uint16_t>(in[offset]) |
           static_cast<uint16_t>(static_cast<uint16_t>(in[offset + 1]) << 8);
}

}  // namespace detail

inline EncodeStatus encode_batch(std::span<const SensorSample> samples,
                                 std::span<uint8_t> out,
                                 std::size_t& bytes_written) noexcept {
    bytes_written = 0;
    if (samples.size() > std::numeric_limits<uint16_t>::max()) {
        return EncodeStatus::TooManySamples;
    }
    if (out.size() < kFrameHeaderSize) {
        return EncodeStatus::BufferTooSmall;
    }

    std::size_t offset = kFrameHeaderSize;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto& s = samples[i];
        bool ok = false;
        if (i == 0) {
            ok = encode_varint(s.ts_ms, out, offset) &&
                 encode_varint(zigzag_encode(static_cast<int64_t>(s.temp_centi_c)),
                               out, offset) &&
                 encode_varint(s.humidity_bp, out, offset) &&
                 encode_varint(s.battery_mv, out, offset);
        } else {
            const auto& prev = samples[i - 1];
            const int64_t dt = static_cast<int64_t>(s.ts_ms - prev.ts_ms);
            const int64_t dtemp = static_cast<int64_t>(s.temp_centi_c) -
                                  static_cast<int64_t>(prev.temp_centi_c);
            const int64_t dhum = static_cast<int64_t>(s.humidity_bp) -
                                 static_cast<int64_t>(prev.humidity_bp);
            const int64_t dbat = static_cast<int64_t>(s.battery_mv) -
                                 static_cast<int64_t>(prev.battery_mv);
            ok = encode_varint(zigzag_encode(dt), out, offset) &&
                 encode_varint(zigzag_encode(dtemp), out, offset) &&
                 encode_varint(zigzag_encode(dhum), out, offset) &&
                 encode_varint(zigzag_encode(dbat), out, offset);
        }
        if (!ok) {
            return EncodeStatus::BufferTooSmall;
        }
    }

    const std::size_t payload_len = offset - kFrameHeaderSize;
    if (payload_len > std::numeric_limits<uint16_t>::max()) {
        return EncodeStatus::PayloadTooLarge;
    }

    out[0] = kFrameMagic0;
    out[1] = kFrameMagic1;
    out[2] = kFrameVersion;
    out[3] = kFrameFlags;
    detail::write_u16_le(out, 4, static_cast<uint16_t>(samples.size()));
    detail::write_u16_le(out, 6, static_cast<uint16_t>(payload_len));

    uint16_t crc = crc16_ccitt_false(out.subspan(0, 8));
    crc = crc16_ccitt_false(out.subspan(kFrameHeaderSize, payload_len), crc);
    detail::write_u16_le(out, 8, crc);

    bytes_written = offset;
    return EncodeStatus::Ok;
}

inline DecodeStatus decode_batch(std::span<const uint8_t> frame,
                                 std::span<SensorSample> out,
                                 std::size_t& sample_count) noexcept {
    sample_count = 0;
    if (frame.size() < kFrameHeaderSize) {
        return DecodeStatus::TruncatedFrame;
    }
    if (frame[0] != kFrameMagic0 || frame[1] != kFrameMagic1) {
        return DecodeStatus::BadMagic;
    }
    if (frame[2] != kFrameVersion) {
        return DecodeStatus::UnsupportedVersion;
    }
    if (frame[3] != kFrameFlags) {
        return DecodeStatus::BadFlags;
    }

    const uint16_t count = detail::read_u16_le(frame, 4);
    const uint16_t payload_len = detail::read_u16_le(frame, 6);
    const uint16_t expected_crc = detail::read_u16_le(frame, 8);

    if (kFrameHeaderSize + static_cast<std::size_t>(payload_len) != frame.size()) {
        return DecodeStatus::LengthMismatch;
    }

    uint16_t actual_crc = crc16_ccitt_false(frame.subspan(0, 8));
    actual_crc =
        crc16_ccitt_false(frame.subspan(kFrameHeaderSize, payload_len), actual_crc);
    if (actual_crc != expected_crc) {
        return DecodeStatus::CrcMismatch;
    }

    if (count > out.size()) {
        return DecodeStatus::OutputBufferTooSmall;
    }

    const std::span<const uint8_t> payload = frame.subspan(kFrameHeaderSize, payload_len);
    std::size_t offset = 0;

    for (uint16_t i = 0; i < count; ++i) {
        uint64_t f0 = 0, f1 = 0, f2 = 0, f3 = 0;
        if (!decode_varint(payload, offset, f0) ||
            !decode_varint(payload, offset, f1) ||
            !decode_varint(payload, offset, f2) ||
            !decode_varint(payload, offset, f3)) {
            return DecodeStatus::MalformedVarint;
        }

        SensorSample s{};
        if (i == 0) {
            const int64_t temp = zigzag_decode(f1);
            if (temp < std::numeric_limits<int32_t>::min() ||
                temp > std::numeric_limits<int32_t>::max() ||
                f2 > std::numeric_limits<uint16_t>::max() ||
                f3 > std::numeric_limits<uint16_t>::max()) {
                return DecodeStatus::ValueOutOfRange;
            }
            s.ts_ms = f0;
            s.temp_centi_c = static_cast<int32_t>(temp);
            s.humidity_bp = static_cast<uint16_t>(f2);
            s.battery_mv = static_cast<uint16_t>(f3);
        } else {
            const auto& prev = out[i - 1];
            const int64_t dt = zigzag_decode(f0);
            const int64_t temp =
                static_cast<int64_t>(prev.temp_centi_c) + zigzag_decode(f1);
            const int64_t hum =
                static_cast<int64_t>(prev.humidity_bp) + zigzag_decode(f2);
            const int64_t bat =
                static_cast<int64_t>(prev.battery_mv) + zigzag_decode(f3);

            uint64_t ts_ms = 0;
            if (dt < 0) {
                const uint64_t mag = uint64_t{0} - static_cast<uint64_t>(dt);
                if (mag > prev.ts_ms) {
                    return DecodeStatus::ValueOutOfRange;
                }
                ts_ms = prev.ts_ms - mag;
            } else {
                const uint64_t mag = static_cast<uint64_t>(dt);
                if (mag > std::numeric_limits<uint64_t>::max() - prev.ts_ms) {
                    return DecodeStatus::ValueOutOfRange;
                }
                ts_ms = prev.ts_ms + mag;
            }
            if (temp < std::numeric_limits<int32_t>::min() ||
                temp > std::numeric_limits<int32_t>::max() ||
                hum < 0 || hum > std::numeric_limits<uint16_t>::max() ||
                bat < 0 || bat > std::numeric_limits<uint16_t>::max()) {
                return DecodeStatus::ValueOutOfRange;
            }
            s.ts_ms = ts_ms;
            s.temp_centi_c = static_cast<int32_t>(temp);
            s.humidity_bp = static_cast<uint16_t>(hum);
            s.battery_mv = static_cast<uint16_t>(bat);
        }
        out[i] = s;
    }

    if (offset != payload.size()) {
        return DecodeStatus::LengthMismatch;
    }

    sample_count = count;
    return DecodeStatus::Ok;
}

}  // namespace telemetry
