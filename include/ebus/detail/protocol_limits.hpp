/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <cstddef>
#include <cstdint>

/**
 * Internal constants and protocol limits for the eBUS library.
 * These are renamed with a 'Limits' suffix to avoid collisions with
 * core class names like 'Bus', 'Scheduler', and 'Sequence'.
 * It follows a logical [Subject]_[Constraint]_[Unit] hierarchy
 */
namespace ebus::detail {

// --- Physical Layer ---
namespace Physical {
inline constexpr uint32_t baud_rate = 2400;
inline constexpr uint8_t bits_per_byte = 10;  // 1 start + 8 data + 1 stop
inline constexpr uint64_t bit_time_num = 1250;
inline constexpr uint64_t bit_time_den = 3;
inline constexpr float bit_time_us = 1000000.0f / 2400.0f;  // ~416.67 us
}  // namespace Physical

// --- Component Layer ---
namespace FsmLimits {
inline constexpr std::size_t num_handler_states = 15;

#ifndef EBUS_HANDLER_HISTORY_SIZE
inline constexpr size_t handler_history_size = 10;
#else
inline constexpr size_t handler_history_size = EBUS_HANDLER_HISTORY_SIZE;
#endif
static_assert(handler_history_size >= 1,
              "Handler FSM transition history size must be at least 1");

inline constexpr size_t num_request_states = 4;

#ifndef EBUS_REQUEST_HISTORY_SIZE
inline constexpr size_t request_history_size = 10;
#else
inline constexpr size_t request_history_size = EBUS_REQUEST_HISTORY_SIZE;
#endif
static_assert(request_history_size >= 1,
              "Request FSM transition history size must be at least 1");
}  // namespace FsmLimits

// --- Orchestration Layer (Thread Priorities & Stacks) ---
namespace OrchestrationLimits {

inline constexpr size_t default_stack_size = 2048;
inline constexpr uint8_t default_priority = 5;

#ifndef EBUS_REACTOR_STACK_SIZE
inline constexpr size_t reactor_stack_size = 4096;
#else
inline constexpr size_t reactor_stack_size = EBUS_REACTOR_STACK_SIZE;
#endif

#ifndef EBUS_REACTOR_PRIORITY
inline constexpr uint8_t reactor_priority = 5;
#else
inline constexpr uint8_t reactor_priority = EBUS_REACTOR_PRIORITY;
#endif

#ifndef EBUS_BUS_STACK_SIZE
inline constexpr size_t bus_stack_size = 2048;
#else
inline constexpr size_t bus_stack_size = EBUS_BUS_STACK_SIZE;
#endif

#ifndef EBUS_BUS_PRIORITY
inline constexpr uint8_t bus_priority = 15;
#else
inline constexpr uint8_t bus_priority = EBUS_BUS_PRIORITY;
#endif

#ifndef EBUS_BUS_SYN_STACK_SIZE
inline constexpr size_t bus_syn_stack_size = 2048;
#else
inline constexpr size_t bus_syn_stack_size = EBUS_BUS_SYN_STACK_SIZE;
#endif

#ifndef EBUS_BUS_SYN_PRIORITY
inline constexpr uint8_t bus_syn_priority = 3;
#else
inline constexpr uint8_t bus_syn_priority = EBUS_BUS_SYN_PRIORITY;
#endif

#ifndef EBUS_CLIENT_MANAGER_STACK_SIZE
inline constexpr size_t client_manager_stack_size = 4096;
#else
inline constexpr size_t client_manager_stack_size =
    EBUS_CLIENT_MANAGER_STACK_SIZE;
#endif

#ifndef EBUS_CLIENT_MANAGER_PRIORITY
inline constexpr uint8_t client_manager_priority = 12;
#else
inline constexpr uint8_t client_manager_priority = EBUS_CLIENT_MANAGER_PRIORITY;
#endif

#ifndef EBUS_TELEGRAM_CLIENT_STACK_SIZE
inline constexpr size_t telegram_client_stack_size = 4096;
#else
inline constexpr size_t telegram_client_stack_size =
    EBUS_TELEGRAM_CLIENT_STACK_SIZE;
#endif

#ifndef EBUS_TELEGRAM_CLIENT_PRIORITY
inline constexpr uint8_t telegram_client_priority = 9;
#else
inline constexpr uint8_t telegram_client_priority =
    EBUS_TELEGRAM_CLIENT_PRIORITY;
#endif

// ESP Service Threads
inline constexpr uint32_t termination_timeout_ms = 2000;
}  // namespace OrchestrationLimits

// --- Internal Engine Limits ---
namespace RequestLimits {
inline constexpr uint8_t lock_counter_max = 25;
inline constexpr uint32_t collision_byte_count = 1;
}  // namespace RequestLimits

// --- Container Limits ---
namespace SequenceLimits {
/**
 * Default capacity for Small Buffer Optimization (SBO).
 * Set to 64 to accommodate byte-stuffing expansion of a 48-byte logical
 * telegram.
 */
inline constexpr size_t default_capacity = 64;
/**
 * Capacity for metadata storage in models (e.g. Device identification).
 * Sized to fit a logical 16-byte payload plus protocol overhead (NN, CRC).
 */
inline constexpr size_t model_capacity = 24;
/**
 * Capacity for metadata storage in poll commands.
 * Sized to fit typical polling commands (without CRC).
 */
inline constexpr size_t poll_capacity = 16;
/**
 * Maximum number of bytes in a logical eBUS telegram (excluding SYN, ACK, and
 * byte-stuffing).
 */
inline constexpr uint8_t max_telegram_bytes = 48;
/**
 * Maximum number of data bytes that can be hold in a eBUS telegram.
 */
inline constexpr uint8_t max_data_bytes = 16;
}  // namespace SequenceLimits

// --- Bus Layer ---
namespace BusLimits {
// Earliest and latest master write start relative to the falling edge of
// the SYN start bit (Spec 12 §10.8, tZmin = 4300 us; the 4456.24 us
// conformance bound comes from Spec_Test_1 "time distance", ±4 us).
// Recommended window_us ≤ ~4360 (Spec 12 §6.3, clock error x ≈ 0);
// the validator maximum stays at 4424 to keep a latency guard below 4456.
inline constexpr uint32_t t_z_min_us = 4300;
inline constexpr uint32_t t_z_max_us = 4456;
// Engineering allowance for GPIO ISR timestamp latency and UART/adapter
// launch latency. Validate these margins on the actual board; they are not
// measured calibration values. Late software execution is rejected separately.
inline constexpr uint32_t guard_us = 32;
// Minimum GPTimer lead time required when arming the fire alarm.
inline constexpr uint32_t arm_margin_us = 15;
// Falling-edge pattern tolerance around the 0xAA edge spacings (Spec 9.2).
inline constexpr uint32_t edge_tolerance_us = 100;

// Leave time for the remainder of the preceding UART byte and TX launch
// before the earliest 35 ms AUTO-SYN horizon.
inline constexpr int64_t continuation_max_edge_age_us = 30000;

inline constexpr uint16_t window_min_us =
    static_cast<uint16_t>(t_z_min_us + guard_us);
inline constexpr uint16_t window_max_us =
    static_cast<uint16_t>(t_z_max_us - guard_us);

/**
 * Maximum number of concurrent bus listeners per event category.
 */
inline constexpr size_t max_listeners = 2;

namespace Syn {
inline constexpr uint32_t base_ms = 50;            // move to config
inline constexpr uint32_t tolerance_ms = 5;        // move to config
inline constexpr uint32_t address_factor_ms = 10;  // move to config
inline constexpr uint32_t postpone_ms = 2;         // move to config
inline constexpr uint32_t carrier_sense_ms = 5;    // move to config
inline constexpr uint32_t serialization_delay_ms = 4;
// QQ arbitration is only attempted while caught up: more pending UART
// events than this means the SYN being processed went stale (~4 ms per
// byte) and firing into it transmits mid-telegram.
inline constexpr size_t max_stale_events = 2;
// After our own QQ write, SYNs processed within this window must not
// re-arm: they are our abort-SYN echo or backlog-adjacent duplicates.
// Must exceed one byte time (4166 us at 2400 baud); legitimate next
// arbitrations start >10 ms out.
inline constexpr int64_t qq_blackout_us = 5000;
}  // namespace Syn

namespace platform::Esp {
inline constexpr size_t buffer_size = 256;
// UART event queue depth: back-to-back bytes must not drop events (a
// dropped event parks bytes in the driver FIFO until the next one —
// pure post-SYN latency). Also gives max_stale_events something to count.
inline constexpr size_t uart_event_queue_size = 8;
inline constexpr uint32_t event_timeout_ms = 10;
inline constexpr int uart_install_retries = 3;
inline constexpr uint32_t uart_install_retry_delay_ms = 100;
inline constexpr uint32_t timer_resolution_hz = 1000000;  // 1us
inline constexpr uint32_t timer_intr_priority = 3;
}  // namespace platform::Esp

namespace platform::Posix {
inline constexpr uint32_t request_delay_us = 200;
inline constexpr uint32_t virtual_read_timeout_ms = 10;
}  // namespace platform::Posix
}  // namespace BusLimits

// --- Diagnostics Layer ---
namespace DiagnosticsLimits {
#ifndef EBUS_UTILIZATION_HISTORY_SIZE
inline constexpr size_t utilization_history_size = 64;
#else
inline constexpr size_t utilization_history_size =
    EBUS_UTILIZATION_HISTORY_SIZE;
#endif
static_assert(utilization_history_size >= 1,
              "Utilization history size must be at least 1");

#ifndef EBUS_ERROR_HISTORY_SIZE
inline constexpr size_t error_history_size = 60;
#else
inline constexpr size_t error_history_size = EBUS_ERROR_HISTORY_SIZE;
#endif
static_assert(error_history_size >= 1,
              "Reactor error history size must be at least 1");

#ifndef EBUS_TRACE_HISTORY_SIZE
inline constexpr size_t trace_history_size = 100;
#else
inline constexpr size_t trace_history_size = EBUS_TRACE_HISTORY_SIZE;
#endif
static_assert(trace_history_size >= 1,
              "Bus trace history size must be at least 1");
}  // namespace DiagnosticsLimits

// --- Client Manager Layer ---
namespace ClientManagerLimits {
#ifndef EBUS_CLIENT_BUS_QUEUE_SIZE
inline constexpr size_t bus_queue_size = 16;
#else
inline constexpr size_t bus_queue_size = EBUS_CLIENT_BUS_QUEUE_SIZE;
#endif
static_assert(bus_queue_size >= 1,
              "ClientManager bus queue size must be at least 1");

#ifndef EBUS_MAX_CLIENTS
inline constexpr size_t max_clients = 4;
#else
inline constexpr size_t max_clients = EBUS_MAX_CLIENTS;
#endif

inline constexpr uint32_t wake_interval_ms = 20;

// Idle fast-path: an external QQ older than its SYN-wait may skip it when
// the bus shows no activity for this long (one byte time + slave-ACK
// margin, far below the 35ms AUTO-SYN). No contender can be
// mid-arbitration without a post-SYN start, so firing now cannot jam
// anyone; wire-AND echo validation still applies exactly as usual.
inline constexpr uint64_t external_idle_fire_us = 8000;

// Stuck-intent rescue: an armed intent normally fires within one SYN
// period (~44ms). Past this age without firing the SYN-timer path is
// starving (e.g. freshness gate deferring on a backlogged UART queue)
// while the armed flag locks out the idle fast-path — total active
// silence until the session cap. Withdraw + re-arm instead; the timer
// ISR re-checks pending, so a late fire is impossible by construction.
inline constexpr uint64_t stuck_intent_withdraw_ms = 500;

// Absolute session lifetime: a session that never completes (peer aborted
// without clean SYN, TCP still open) is kept alive indefinitely by idle
// timeouts — every bus event and every pumped byte refreshes them, and a
// retrying peer supplies both forever (seen live: 60s spiral of raw-pumped
// QQs without arbitration). The cap bounds any spiral to this duration;
// expiry closes the session (TCP close forces a clean peer restart).
inline constexpr uint64_t max_session_age_ms = 5000;
}  // namespace ClientManagerLimits

// --- Telegram Client Layer ---
// Bound Telegram request input, per-client buffers, and queued work.
namespace TelegramRequestLimits {
inline constexpr size_t max_hex_chars = 128;
}  // namespace TelegramRequestLimits

namespace TelegramClientLimits {
#ifndef EBUS_TELEGRAM_MAX_CLIENTS
inline constexpr size_t max_clients = 4;
#else
inline constexpr size_t max_clients = EBUS_TELEGRAM_MAX_CLIENTS;
#endif
static_assert(max_clients >= 1, "Telegram client capacity must be at least 1");

inline constexpr size_t max_pending_per_client = 4;
inline constexpr size_t max_pending = max_clients * max_pending_per_client;
inline constexpr size_t max_output_bytes = 2048;
inline constexpr size_t response_queue_capacity = max_pending * 2;
}  // namespace TelegramClientLimits

// --- Application Layer ---
namespace ReactorLimits {
#ifndef EBUS_SIGNAL_QUEUE_SIZE
inline constexpr size_t signal_queue_size = 16;
#else
inline constexpr size_t signal_queue_size = EBUS_SIGNAL_QUEUE_SIZE;
#endif
static_assert(signal_queue_size >= 1,
              "Reactor signal queue size must be at least 1");

#ifndef EBUS_PROTOCOL_QUEUE_SIZE
inline constexpr size_t protocol_queue_size = 8;
#else
inline constexpr size_t protocol_queue_size = EBUS_PROTOCOL_QUEUE_SIZE;
#endif
static_assert(protocol_queue_size >= 1,
              "Protocol queue size must be at least 1");

#ifndef EBUS_BUS_QUEUE_SIZE
inline constexpr size_t bus_queue_size = 16;
#else
inline constexpr size_t bus_queue_size = EBUS_BUS_QUEUE_SIZE;
#endif
static_assert(bus_queue_size >= 1, "Bus queue size must be at least 1");

inline constexpr uint32_t reactor_yield_burst_limit = 10;  // every 10th events
inline constexpr uint32_t latency_warning_threshold_us = 100000;
inline constexpr uint32_t status_update_interval_ms_fast = 100;
inline constexpr uint32_t status_update_interval_ms_slow = 500;
}  // namespace ReactorLimits

namespace DeviceLimits {
#ifndef EBUS_MAX_DEVICES
inline constexpr size_t max_devices = 16;
#else
inline constexpr size_t max_devices = EBUS_MAX_DEVICES;
#endif

// Stale phantoms: never-identified entries (scan cross-talk like the 0x09
// case: observed a few times, ID never answers) expire after this long
// without any observation. Identified entries never expire. Re-observation
// re-adds cheaply via the observed bitsets, so eviction loses nothing.
inline constexpr uint32_t unknown_entry_ttl_ms = 30 * 60 * 1000;
// Sweep throttle: the pool is tiny (<= max_devices), but the reactor loop
// runs hot — at most one sweep per interval.
inline constexpr uint32_t sweep_interval_ms = 60 * 1000;
}  // namespace DeviceLimits

namespace SchedulerLimits {
#ifndef EBUS_SCHEDULER_MAX_ITEMS
inline constexpr size_t max_items = 8;
#else
inline constexpr size_t max_items = EBUS_SCHEDULER_MAX_ITEMS;
#endif
static_assert(max_items >= 1, "Scheduler max items must be at least 1");

inline constexpr size_t scan_threshold = 5;
inline constexpr uint32_t jitter_threshold_ms = 2;
inline constexpr uint32_t controller_tick_ms = 20;

// Global TX circuit-breaker: trips after this many consecutive active
// failures (bus-level, any ZZ), quarantines all active traffic with
// doubling cooldown. A single probe re-opens; success resets.
// Base is short on purpose: a stale probe costs one silent QQ + resync
// (nothing), so waiting a minute between them is pure downtime. The cap
// still bounds real storms.
inline constexpr uint32_t breaker_threshold = 5;
inline constexpr uint32_t breaker_cooldown_base_ms = 20000;
inline constexpr uint32_t breaker_cooldown_max_ms = 120000;
}  // namespace SchedulerLimits

namespace PollLimits {
#ifndef EBUS_POLL_MAX_ITEMS
inline constexpr size_t max_items = 64;
#else
inline constexpr size_t max_items = EBUS_POLL_MAX_ITEMS;
#endif
static_assert(max_items >= 1, "Poll max items must be at least 1");
}  // namespace PollLimits

// JSON/formatting limits live in <lessjson/limits.hpp> (lessjson::JsonLimits,
// lessjson::FormattingLimits).

// --- Logger Limits ---
namespace LoggerLimits {
inline constexpr size_t log_buffer_size = 256;
}  // namespace LoggerLimits

// --- System Metrics Limits ---
namespace SystemMetricsLimits {
inline constexpr size_t top_error_addresses_count = 6;
inline constexpr float bus_congestion_threshold_percent = 70.0f;
inline constexpr uint64_t bus_congestion_detection_time_us = 10000000;
inline constexpr uint32_t bus_congestion_detection_time_s = 10;
inline constexpr uint32_t bus_high_jitter_threshold_us = 10000;

// Quality Score Factors
inline constexpr float quality_score_drop_penalty = 0.7f;
inline constexpr float quality_score_jitter_penalty = 0.8f;
inline constexpr float quality_score_postpone_penalty = 0.9f;
inline constexpr float quality_score_start_bit_error_penalty = 0.9f;
}  // namespace SystemMetricsLimits

// --- Simulation Limits ---
namespace SimulationLimits {
inline constexpr size_t outbound_queue_capacity = 16;
}  // namespace SimulationLimits

namespace EnhancedProtocolLimits {
inline constexpr size_t max_sequence_len = 2;
inline constexpr uint8_t data_threshold = 0x80;
}  // namespace EnhancedProtocolLimits

// --- Data Type Sentinels (Replacement Values) ---
namespace DataTypeLimits {
inline constexpr uint8_t null_sentinel = 0xff;
inline constexpr uint8_t sentinel_8 = 0xff;
inline constexpr uint8_t sentinel_s8 = 0x80;  // -128
inline constexpr uint16_t sentinel_16 = 0xffff;
inline constexpr uint16_t sentinel_s16 = 0x8000;  // -32768
inline constexpr uint32_t sentinel_24 = 0xffffff;
inline constexpr uint32_t sentinel_s24 = 0x800000;  // -8388608
inline constexpr uint32_t sentinel_32 = 0xffffffff;
inline constexpr uint32_t sentinel_s32 = 0x80000000;  // -2147483648
}  // namespace DataTypeLimits

// --- Fixed-Point Scaling ---
namespace FixedPointLimits {
inline constexpr int64_t fixed_point_scale = 1000000LL;
inline constexpr uint8_t float_size = 4;
}  // namespace FixedPointLimits

}  // namespace ebus::detail