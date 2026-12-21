# Binary Biosignal Packet Encoder/Decoder (`telemetry_frame`)

> **Language**: **English** | [한국어](README.ko.md)

A multi-module example project that serializes and deserializes binary telemetry frames from bedside biosignal sensors (ECG/SpO2) using Salus linearly owned `Bytes` buffers, detects magic-header and checksum corruption, and computes 4-sample fixed-array waveform statistics.

## Frame Format (11 Bytes Total)

| Offset | Size | Field | Description |
| --- | --- | --- | --- |
| `0..2` | 2B | `MAGIC` | `0x53`, `0x4C` (`"SL"`, Salus Telemetry) |
| `2` | 1B | `version` | Protocol version (`1`) |
| `3..5` | 2B | `sensor_id` | Big-endian unsigned 16-bit sensor ID (`0..65535`) |
| `5..7` | 2B | `seq` | Big-endian 16-bit packet sequence number (`0..65535`) |
| `7..9` | 2B | `sample_mv` | Big-endian 16-bit ECG potential (mV×10, `0..5000`) |
| `9` | 1B | `spo2_pct` | Oxygen saturation (`0..100`) |
| `10` | 1B | `checksum` | Low 8 bits of the sum of the preceding 10 bytes (`sum mod 256`) |

## Salus Language Features Demonstrated

- **Ownership-Based Byte Buffers (`Bytes`, `bytes::new`, `bytes::push`, `bytes::get`, `bytes::len`, `bytes::drop`)**: Safely manages buffer creation, mutable borrowing (`&mut Bytes`), and explicit deallocation with compile-time ownership checks.
- **Error Value Modeling (`Result<SensorFrame, FrameError>`)**: Explicitly distinguishes `TooShort`, `BadMagic`, `UnsupportedVersion`, and `BadChecksum` via an enum.
- **Fixed-Size Arrays (`[i32; 4]`)**: Computes min, max, peak-to-peak amplitude, mean, and saturation status over 4 waveform samples.
- **Contracts & Regulatory Traceability (`pre`/`post`, `#[req]`, `#[risk_control]`, `#[verifies]`)**: Verifies 4 requirements and risk controls covering packet encoding, decoding, checksums, and waveform analysis.

## Files

| File | Role |
| --- | --- |
| `telemetry_frame.salproj` | Project entry point, inspection directories, and requirement list definition |
| `telemetry_frame.requirements.txt` | 4 requirement IDs (`REQ-TF-ENCODE`, `REQ-TF-DECODE`, `REQ-TF-CHECKSUM`, `REQ-TF-WAVEFORM`) |
| `wire/codec.sal` | Big-endian 16-bit read/write and 8-bit additive checksum calculation |
| `wire/packet.sal` | `SensorFrame`, `FrameError`, `encode_frame`, `decode_frame`, and corruption-injection test helpers |
| `wire/waveform.sal` | `[i32; 4]` waveform window amplitude, mean, and saturation detection |
| `main.sal` | Round-trip, checksum-corruption rejection, and waveform statistics runner plus `#[verifies]` unit tests |

## Running and Verification

```sh
# 1. Run the program (AST / MIR / LLVM native)
compiler/prototype/build/salus run examples/telemetry_frame/main.sal
compiler/prototype/build/salus run --engine mir examples/telemetry_frame/main.sal

# 2. Cross-check unit tests across all three engines
compiler/prototype/build/salus test --engines=both examples/telemetry_frame

# 3. Verify project structure and requirement traceability
compiler/prototype/build/salus verify examples/telemetry_frame/telemetry_frame.salproj
```
