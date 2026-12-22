# C++ library for eBUS communication

This library enables communication with systems based on the eBUS protocol. eBUS is primarily used in the heating industry.

### eBUS Overview

*   **Baud Rate:** Fixed 2400 Baud.
*   **Physical:** Two-wire, Standard UART (8N1).
*   **Capacity:** Max 25 masters, 228 slaves.
*   **Protocol:** Byte-oriented arbitration and CRC-8 protection.

### Supported Platforms

*   **Linux / POSIX:** For gateway applications and diagnostics on PCs/Raspberry Pi.
*   **ESP32 / FreeRTOS:** For dedicated low-power hardware bridges (ESP-IDF).
*   **Virtual Bus:** Full protocol simulation mode for development without hardware (Build-time feature).

### Architecture and Development

The library is designed with a clear separation between the public API and internal protocol orchestration. For detailed information on the architectural patterns, component roles, and coding standards, please refer to the CONTRIBUTING.md guide.

### Diagnostics & Bus Health

The library includes a high-performance telemetry system accessible via `Controller::fetchMetrics()`. Metrics can be exported to JSON using `ebus::toJson(metrics)`. It provides:
- **Bus Utilization**: Real-time physical wire occupancy (compliant with eBUS Spec 2.2).
- **ebusd Compatibility:** Supports the Enhanced binary protocol for high-speed bridging.
- **Error Rate**: Percentage-based protocol health.
- **Contention Rate**: Collision monitoring during arbitration.
- **Jitter Analysis**: Timing statistics for SYN symbols and response latencies.

### Build Features

The library supports several build-time features that can be enabled or disabled via CMake options:

*   **EBUS_SIMULATION** (Default: OFF): Enables the virtual bus simulation infrastructure. This includes the `ebus::VirtualBus` API and allows running the library without physical hardware using an in-memory "Virtual Line". Transmission timing is simulated at the byte level to provide realistic protocol backpressure. Enable it with `-DEBUS_SIMULATION=ON` (the Quick Start below uses it).

*   **EBUS_MINIMAL_DIAGNOSTICS** (Default: OFF): Disables the storage of historical FSM transitions and bus utilization data. This significantly reduces RAM usage, especially beneficial for resource-constrained targets like the ESP32-C3, by removing `CircularBuffer` instances from `BusMonitor`. Enable it with `-DEBUS_MINIMAL_DIAGNOSTICS=ON`.

*   **EBUS_BUILD_TOOLS** (Default: ON): Builds host utilities (`ebusread`,
`ebusproxy`). Embedding consumers set `OFF`.

*   **EBUS_BUILD_TESTS** (Default: ON): Builds the Catch2 host test suite
together with `EBUS_SIMULATION`. The smoke CI job sets `OFF` to configure
without fetching Catch2.

*   **CMake ≥3.16** required.

### Key Features
*   **Data Decoding**: Native support for 30+ eBUS data types including BCD, fixed-point (DATA2B/C), and float.
*   **Device Discovery**: Automatic identification of manufacturers and device roles. Includes specialized support for Vaillant service identification and serial number reconstruction.
*   **Zero-Allocation Path**: Core protocol FSM, byte stuffing, and JSON telemetry utilize Small Buffer Optimization (SBO) and streaming to eliminate heap allocations during active bus operation.

### Scheduling and Priorities

The library features a priority-based `Scheduler`; higher values are scheduled
first. Built-in traffic uses the shared `ebus::priority` levels: `internal` 5,
`send` 4, `schedule` 3, `scan` 2, and `fullscan` 1. Applications can use
`Controller::enqueue()` with custom priorities across the `uint8_t` range.

### Full-Telegram TCP Interface

In `RuntimeConfig`, enable `network.enable_server` to start the Controller's
separate full-telegram listener on `network.port_telegram` (default 3336). Send
one newline-delimited hex request per transaction in the form
`ZZ PB SB NN [Data]`; the client omits the source address (`QQ`) and CRC, which
the library generates while handling arbitration and bus timing. The listener
replies with one newline-delimited JSON result per request and supports
multiple requests on a connection. This request/response interface is separate
from the byte-stream bridge ports managed by `ClientManager`.

The standard-library reference client in `tools/telegram_client.py` submits
these requests (usage example under Tools).

### Tools

**ebusproxy**: The primary development tool used by external clients, supporting both hardware device interaction and virtual bus simulation modes.

The library's two TCP interfaces each have a small standard-library Python client:

**bridge_client.py**: A wire-level transaction client for the byte-bridge ports (3333 regular / 3335 enhanced). Submits any `ZZ PB SB NN [Data]` telegram — the device scan by default; reads and writes are just other byte sequences — and verifies arbitration, echo, byte stuffing, slave ACK and response CRC. It runs against a real adapter, the simulation firmware, or `ebusproxy` in virtual-bus mode; the `scan-smoke` CI job exercises that path on both ports, under repeat stress, and across the full-telegram interface.

```bash
python3 tools/bridge_client.py localhost 3335 --repeat 20 --expect b5454850303004167201
python3 tools/bridge_client.py localhost 3333 --hex "08 b5 09 01 24" --source 30 --json
```

**telegram_client.py**: A small TCP client for the full-telegram interface (3336). It prints each transaction result as formatted JSON.

```bash
python3 tools/telegram_client.py --host esp-ebus.local "15 07 04 00"
```

**ebusread**: A diagnostic tool that interprets incoming streams as eBUS telegrams. Supports files, devices, pipes, and TCP sockets.

### Examples

Three self-contained programs under `examples/` demonstrate the public API
on the virtual bus — no hardware needed. They build whenever
`EBUS_SIMULATION` is on; the first two also run as smoke checks in the
`scan-smoke` CI job.

*   `example_vaillant_outdoor_temp` — decode Vaillant outdoor temperature
    broadcasts with `setProtocolCallback`.
*   `example_virtual_bus_responder` — automate slave responses and inject
    external masters via the VirtualBus API.
*   `example_virtual_bus_readonly_client` — run several controllers on one
    virtual bus with a custom log sink and resource monitoring.

### Quick Start

To build the library and run the unit tests (Catch2 and the Python tool tests):

```bash
cmake -S . -B build -DEBUS_SIMULATION=ON
cmake --build build
ctest --test-dir build
```

For reporting bugs and requesting features, please use the GitHub [Issues](https://github.com/yuhu-/ebus/issues) page.


---
*This project is licensed under the [GPL-3.0-or-later](LICENSE).*
