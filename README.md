# esp32-telemetry-pipeline

[![CI](https://github.com/mueezahmed455/esp32-telemetry-pipeline/actions/workflows/ci.yml/badge.svg)](https://github.com/mueezahmed455/esp32-telemetry-pipeline/actions/workflows/ci.yml)

Portable, zero-heap C++20 telemetry pipeline primitives verified on host, with a companion TimescaleDB schema.

## Scope

Implemented and verified on host:
- `include/ring_buffer.hpp` — static `RingBuffer<T, N>` with overwrite-oldest policy and explicit `dropped_count()` tracking
- `include/codec.hpp` — delta + ZigZag LEB128 varint encoder for `SensorSample` with CRC-16/CCITT-FALSE binary framing and strict validation
- `include/watchdog.hpp` — deterministic fixed-capacity `TaskWatchdog<MaxTasks>` supervisor with per-task heartbeats, timeout reporting, and reset counter
- `sql/timescale_schema.sql` — companion PostgreSQL/TimescaleDB hypertable (`telemetry_samples`), 90-day retention policy, and 1-minute continuous aggregate (`telemetry_1m`)
- `src/main.cpp` — host demo covering 200-sample compression/roundtrip, ring overflow, and watchdog trip/recovery
- `tests/test_telemetry.cpp` — standalone assert-based C++20 unit tests

Future hardware/cloud integrations (not included here):
- ESP-IDF FreeRTOS hardware watchdog binding
- Wi-Fi / MQTT broker transport
- Chart.js browser UI

## Frame Format

Little-endian 10-byte header followed by varint-encoded payload:
- `[0..1]` magic (`0xE5`, `0x32`)
- `[2]` version (`0x01`)
- `[3]` flags (`0x00`)
- `[4..5]` sample count (`uint16_t`)
- `[6..7]` payload length in bytes (`uint16_t`)
- `[8..9]` CRC-16/CCITT-FALSE over header bytes `[0..7]` and payload

Sample 0 stores `ts_ms`, `humidity_bp`, and `battery_mv` as unsigned LEB128 varints and `temp_centi_c` as ZigZag LEB128. Subsequent samples store ZigZag LEB128 deltas from the previous sample.

## Build & Run

Requires a C++20 compiler (`g++`) and `make`. No external dependencies.

```sh
make
./build/demo
make test
make clean
```
