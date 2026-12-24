# Contributing to the eBUS Library

Thank you for your interest in contributing to the eBUS library! To maintain high code quality and architectural consistency, please follow these guidelines.

## Coding Standards

### C++ Version
*   **C++17**: Strictly adhere to C++17 features. Do not use C++20 or later features unless a polyfill is provided.

### Naming Conventions
*   **Classes and Structs**: `PascalCase` (e.g., `PollManager`, `BusConfig`).
*   **Methods and Functions**: `camelCase` (e.g., `getMetrics`, `sendActiveMessage`, `isValid`, `hasToJson`). Exception: Container-like interface methods (e.g., `size()`, `empty()`, `push_back()`) and std-style traits (e.g., `is_byte_range`, `has_to_json`) use `snake_case` for STL compatibility. Preserve the spelling required by external APIs when overriding or implementing them.
*   **Variables and Parameters**: `snake_case` (e.g., `retry_count`, `src_address`).
*   **Constants and `constexpr`**: `snake_case` (e.g., `baud_rate`, `max_data_bytes`). Prefer grouping related constants into classes as `static constexpr` members or specific namespaces.
*   **Enumerators**: `lowercase` (e.g., `observe`, `ready`) — enumerators are constants.
*   **Private Members**: `snake_case_` with a trailing underscore (e.g., `bus_handle_`, `state_`). Plain data fields of structs (public or nested-private) take no underscore — only class state does.
*   **Macros and Feature Flags**: `SCREAMING_SNAKE_CASE` (e.g., `EBUS_SIMULATION`, `EBUS_LOG_DEBUG`). This style is strictly reserved for preprocessor defines.
*   **Files and Directories**: `snake_case` (e.g., `serial_bus.cpp`, `data_types.hpp`).

### Class Structure and Ordering
To maintain consistency across the library, members in classes that implement logic or state machines should follow this order. Simple data-only `struct` definitions (e.g., metrics or status containers) are exempt from this strict ordering.

1.  **Public Types & Constants**: Enums, `using` aliases, and nested public structs.
2.  **Lifecycle & Static Factories**: Constructors, Destructor, `start()`, `stop()`, and `static` creation methods.
3.  **Special Members & Operators**: Deleted/defaulted copy/move functions and operator overloads.
4.  **Configuration**: Setters and Getters.
5.  **Working Methods**: The core functional logic of the class.
6.  **Status/Telemetry**: Methods for inspecting current state (e.g., `getStatus()`, `getMetrics()`).
7.  **Private Section**: 
    *   Internal type definitions and structs.
    *   Private member variables.
    *   Private helper methods.

### Comments
Comments follow the reader, and the rule is deletion-tested: if removing a comment loses information the code does not contain, it stays; if it restates the signature, it goes. No blanket coverage, no `@param` filler for self-evident arguments, no getters/loops narrated.

1.  **Public headers (`include/ebus/*`) get contract comments.** Readers cannot see the implementation, so state what the code cannot show: units, ownership, defaults, failure modes. `/** */` brief-first.
2.  **Internals (`src/ebus/*`) get why-comments only.** The implementation is right there — comment only what it cannot show: spec anchors (`§5.4`), physics (wire-AND withdrawal), timing math (why 500 ms, why 44 ms), accepted-by-design trade-offs, and what a counter actually proves. `//`, at the site, not the header.
3.  **Normalize touched files, never reformat the world.** New code follows this rule; old styles converge file by file as code is touched. Grand uniformity passes lose to accretion — the rule has to be cheap to follow at write time.
4.  **License headers carry the creation year only.** Every source file (`.cpp`/`.hpp`/`.py`) opens with `Copyright (C) <year> Roland Jax` — co-authors appended — and `SPDX-License-Identifier: GPL-3.0-or-later`; block comment in C++, `#` lines in Python. The year is the file's creation year, written once and never revised: no ranges, no annual bumps, no edit-year churn. Git history is the chronology.

### Constructor Parameter Ordering
When designing constructors for orchestration and core classes, follow this parameter order:

1.  **Identity and configuration**: Addresses, flags, and config structs that define *what* the object is.
2.  **Raw-pointer dependencies**: Collaborators the object needs to function (scheduler, handler, bus, monitor, etc.).

This reads naturally: *"a Reactor at address 0x10 with these collaborators"* rather than *"a Reactor wired to these things, which happens to live at 0x10."*

For public entry points with many parameters (e.g., `Controller`), prefer a single config struct over a long constructor parameter list. Internal classes should use constructor injection for required dependencies and setters for optional runtime configuration.

### Memory Management
*   **Avoid Heap Allocation**: Do not allocate memory on the heap within the protocol processing loop (the "hot path"). Use pre-allocated buffers and reuse existing capacities.
*   **Small Buffer Optimization**: Use `ebus::Sequence` for byte arrays (64-byte stack buffer). For telemetry and status reporting, use `ebus::detail::JsonWriter` (re-export of `lessjson::JsonWriter`), which utilizes a 128-byte stack buffer to prevent heap spikes during serialization.
*   **Standard Library**: Be mindful of `std::vector` and `std::string` usage in performance-critical sections to avoid hidden allocations.

### Component Categorization
To maintain the library's performance targets, components are divided into three categories:

**1. The Hot Path (High Performance / Zero Allocation)**
These components process data byte-by-byte or perform time-critical protocol operations. Heap allocations are **forbidden** here.
*   `Platform::Bus`, `Core::BusHandler`, `Core::Handler`, `Core::Request`, `Core::Telegram`, `ebus::Sequence`.

**2. The External Client Path (external EBus logic)**
These components bridge external clients with the internal bus components.
*   `ClientManager`, `AbstractClient`: Manage byte-stream clients (e.g., monitoring tools) through protocol-specific types (`RegularClient`, `ReadOnlyClient`, `EnhancedClient`). This path mediates byte traffic between the bus and network peers.
*   `TelegramClient`: A separate Controller-owned TCP listener for complete telegram requests. It validates newline-delimited hex frames, enqueues them through `Controller::enqueue()`, and correlates completion callbacks by session ID. It is not an `AbstractClient` and must not inject network bytes directly into the bus path.

**3. The Orchestration Path (Application Logic)**
These components manage high-level tasks like discovery, scheduling and polling. Limited heap usage (e.g., `std::vector::reserve`, `std::map`) is permitted.
*   `Controller`, `Reactor`, `Scheduler`, `PollManager`, `DeviceManager` and`DeviceScanner`.
*   **Note**: All orchestration components must enforce capacity limits to prevent memory exhaustion on embedded targets.

### Threading
*   **Thread Safety**: The public `Controller` API must be thread-safe.
*   **Prioritization**: Built-in traffic uses the shared `ebus::priority`
    levels (`internal` 5, `send` 4, `schedule` 3, `scan` 2, `fullscan` 1).
    New features should use an appropriate level; `Controller::enqueue()`
    continues to accept custom priorities.
*   **Synchronization**: Internal state updates must be synchronized, as the `ServiceThread` processes the bus stream asynchronously.
*   **Atomic vs std::atomic**: Use `platform::Atomic` (`platform/atomic.hpp`) for state shared with IRAM ISRs; use `std::atomic` for task-to-task state.
*   **Telegram listener**: Keep socket I/O off the reactor callback. Copy matching completions into a bounded queue and serialize/send them from the listener worker using the library's platform abstractions.

### Portability & Timing
*   **Platform Abstraction**: Do not use `std::this_thread` or POSIX `usleep` for timing. Use `ebus::detail::sleepMilli` and `ebus::detail::sleepMicro` from `platform/system.hpp`. This ensures protocol timing remains accurate on RTOS-based targets.
*   **Clocks**: Use `ebus::Clock` (aliased to `std::chrono::steady_clock`) for duration measurements.

### Conditional Compilation
*   **Feature-Based Guards**: Optional features (e.g., `EBUS_SIMULATION`) must be implemented using preprocessor guards (`#if`, `#else`, `#endif`). This ensures that unused logic and its dependencies are completely excluded from the final binary, which is critical for memory-constrained targets like the ESP32.
*   **Compile-Time vs. Runtime**: If a feature is toggled at build time, do not use runtime `if` statements to check the flag. Use `#if FLAG_NAME` to wrap entire function bodies, members, or blocks of code so the compiler can strip the unused paths.
*   **Parity Across Platforms**: When adding feature guards, ensure they are applied consistently across all platform-specific implementations (e.g., `BusPosix` and `BusEsp`) to maintain behavior parity.
*   **Simulation Throttling**: Simulation mode implements byte-level serialization delays (2400 baud) directly in the HAL. This eliminates the need for manual sleeps in high-level test code and ensures protocol-accurate timing behavior.
*   **Public API Stability**: Public headers for optional features should use `static_assert` or `#error` to provide a clear message if the feature is included but not enabled in the build.

### Telemetry and JSON
*   **JSON Generation**: Use `ebus::detail::JsonWriter` for all serialization. It is a zero-allocation, streaming writer optimized for constrained stacks. New logic should be implemented in a `void toJson(detail::JsonWriter& writer) const` member function.
*   **JSON Parsing**: Use `ebus::detail::JsonReader` for zero-allocation pull-parsing. It supports path-based extraction (e.g., `get("bus.window_us")`) and array indexing.
*   **lessjson Names**: In library and app sources, qualify `lessjson::` in code. In headers, only the designated re-export hubs (`types.hpp`, `utils.hpp`, the deprecated `json_*` shims) declare `using lessjson::X;` — other headers take the name from them transitively; `using namespace lessjson;` is never allowed in headers (it leaks into every includer). Test files use `using namespace lessjson;` instead of qualifying, matching `using namespace ebus::detail;`.

### Error Handling
*   **Metrics Over Exceptions**: Use the internal `Metrics` system for protocol-level errors. Avoid using exceptions in the hot path.

### Protocol Compliance & Retries
*   **NAK Repetition**: The eBUS spec (Section 7.4) allows only one immediate repeat if a NAK is received. This is handled internally by the `Handler` FSM.
*   **Application Retries**: The `Scheduler` provides a configurable `max_send_attempts` (default 3) which implements a high-level retry loop with exponential backoff. This is not part of the eBUS spec but improves reliability in noisy environments.
*   **Scan Filtering**: When implementing background tasks, only re-enqueue failed tasks if the failure was transient (e.g., arbitration loss). Whitelist `RequestResult` values (won/lost) rather than whitelisting `!success`.

## Architectural Patterns

To keep the library maintainable and portable, we follow these patterns:

*   **PIMPL Idiom**: Used in `ebus::Controller` to provide a stable ABI and hide internal orchestration details.
*   **Finite State Machine (FSM)**: The `Core::Handler` uses an FSM to manage synchronization, arbitration, and data phases.
*   **Reactor Pattern**: The `Reactor` implements a unified event loop on a dedicated thread. It coordinates `Scheduler`, `PollManager`, `DeviceScanner`, and `BusHandler` by draining decoupled queues (`ProtocolEvent`, `BusEventInfo`, `ReactorSignal`) without heavy locking on the hot path. All user-facing callbacks (`ProtocolCallback`, `TraceCallback`) are dispatched from this thread. The physical bus IO thread (HAL) and client bridge thread remain fully decoupled.
*   **Hardware Abstraction Layer (HAL)**: All hardware interaction is abstracted through the `Platform::Bus`. **Do not** use direct POSIX or FreeRTOS calls outside of the `src/ebus/platform/` directory.

## Key Components

*   **Controller**: The main entry point. Manages the library lifecycle and provides the public API.
*   **Config**: Centralized configuration for both runtime settings and platform-specific hardware.
*   **Bus**: Serial communication interface. Concrete implementations exist for POSIX and FreeRTOS.
*   **Telegram**: Encapsulates the eBUS frame structure, CRC calculation, and validation.
*   **Sequence**: Manages byte-stuffing/unstuffing and timing for multi-byte protocol sequences.
*   **Handler**: The protocol engine. Drives the FSM to parse incoming streams byte-by-byte.
*   **Request**: Implements the multi-master arbitration logic and collision detection.
*   **BusMonitor**: Centralizes timing and performance statistics for the protocol engine.
*   **Reactor**: Central event loop thread which coordinates `Scheduler`, `PollManager`, `DeviceScanner` and user calls.
*   **Scheduler**: Manages master priority and enqueues messages for transmission.
*   **PollManager**: Orchestrates recurring jobs and periodic slave polling.
*   **DeviceManager**: Maintains the inventory of discovered devices and their properties.
*   **DeviceScanner**: Implements the logic for identifying devices on the bus.
*   **JsonWriter**: High-performance, streaming JSON generator for telemetry and status.
*   **JsonReader**: Minimalist, zero-allocation JSON pull-parser with path-based navigation.
*   **EnhancedProtocol**: Implements specialized enhanced-protocol communication modes.
*   **BusSimulator**: Internal utility for the virtual bus that manages mock reactions and simulated bus behavior.
*   **ClientManager**: Manages bridge connections for external clients.
*   **TelegramClient**: Accepts full-telegram TCP requests and returns correlated transaction results.
*   **Metrics**: Unified telemetry models for bus utilization, jitter, and error tracking.
*   **Queue**: Thread-safe byte buffering for incoming bus data.
*   **ServiceThread**: The background worker thread that processes the Queue and drives the FSM.

## Project Structure

*   `include/ebus/`: Public API headers.
*   `src/ebus/app/`: High-level orchestration (Scheduler, DeviceManager).
*   `src/ebus/core/`: Protocol engine and FSM logic.
*   `src/ebus/models/`: Data types and device models.
*   `src/ebus/platform/`: HAL and system-specific implementations.
*   `src/ebus/utils/`: Common helpers and timing statistics.

## Testing

Every contribution should be accompanied by appropriate tests.

*   **Catch2**: is our preferred framework for unit testing. New tests should be added to the `tests/` directory.

### Running Tests

```bash
mkdir build && cd build
cmake -DEBUS_SIMULATION=ON ..
make
ctest
```

## Vendoring lessjson

`include/lessjson/` and `src/lessjson/` are a byte-identical snapshot of the
[yuhu-/lessjson](https://github.com/yuhu-/lessjson) repository — the JSON
reader/writer compiled into this library. Vendoring (instead of a second
dependency pin) keeps one firmware at one compiled copy of the JSON code:
consumers pin this repository only, and PlatformIO needs no extra
`lib_deps` entry.

**Do not modify the snapshot directly.** To pick up upstream changes:

1. Commit and tag the change upstream; its own test suite must pass:
   `cmake -S . -B build && cmake --build build && ctest --test-dir build`.
2. Copy the snapshot over this repository's copy (from the lessjson repo
   root):
   ```bash
   cp include/lessjson/*.hpp <ebus>/include/lessjson/
   cp src/*.cpp <ebus>/src/lessjson/
   ```
   Delete snapshot files that no longer exist upstream, then verify every
   file is byte-identical: `cmp <lessjson>/include/lessjson/X.hpp <ebus>/include/lessjson/X.hpp`.
3. Rebuild and run this repository's test suite (see [AGENTS.md](AGENTS.md)).
4. Commit both trees together, naming the upstream commit hash in the
   message.

## How to Submit Changes

1.  **Small Commits**: Keep your commits atomic and focused on a single change.
2.  **Naming**: Ensure all new files follow the `snake_case` naming rule.
3.  **Headers**: Ensure every new file starts with the standard project license header. Every public Markdown/documentation file must end with the standard project license footer (`*This project is licensed under the GPL-3.0-or-later.*`).
4.  **Pull Requests**: Submit your changes via a Pull Request. Ensure that all tests pass before submission.


---
*This project is licensed under the GPL-3.0-or-later.*