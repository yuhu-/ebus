/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <ebus/callbacks.hpp>
#include <ebus/controller.hpp>
#include <ebus/detail/protocol_limits.hpp>
#include <ebus/types.hpp>
#include <memory>
#include <string_view>
#include <unordered_map>

#include "platform/mutex.hpp"
#include "platform/queue.hpp"

namespace ebus::detail::platform {
class ServiceThread;
class Socket;
}  // namespace ebus::detail::platform

namespace ebus::detail {

/**
 * @brief Telegram (Layer 2/3) client: raw TCP socket listener accepting
 * complete eBUS master telegrams as hex lines.
 *
 * The connected client submits `ZZ PB SB NN [Data]` as a hex line (no QQ, no
 * CRC). The ESP32 prepends its own configured source address (QQ), appends the
 * CRC byte, and performs byte stuffing internally via
 * Controller::enqueue() / Handler::createMaster(). Arbitration, CRC checking,
 * ACK waiting, and slave response collection are handled entirely on the ESP32.
 *
 * TelegramClient is NOT an AbstractClient subclass. AbstractClient is byte
 * oriented (onBusByte / SessionState / per-byte echo) and client-driven;
 * TelegramClient is request/response with ESP32-internal timing.
 *
 * Completion is correlated via ProtocolInfo.session_id returned by
 * Controller::enqueue(). The result is serialized as a single JSON frame back
 * to the client socket.
 */
class TelegramClient {
 public:
  struct Completion {
    uint32_t session_id = 0;
    int client_fd = -1;
    uint64_t client_id = 0;
    uint64_t timestamp = 0;
    bool is_error = false;
    uint8_t attempts = 0;
    TelegramType telegram_type = TelegramType::undefined;
    ProtocolError protocol_error = ProtocolError::none;
    RequestResult result = RequestResult::observe_data;
    uint8_t master[SequenceLimits::max_telegram_bytes]{};
    uint8_t slave[SequenceLimits::max_telegram_bytes]{};
    size_t master_size = 0;
    size_t slave_size = 0;
  };

  /**
   * @param port TCP listen port (e.g. 3336).
   * @param session_timeout_ms Maximum lifetime of an unanswered request.
   * @param controller eBUS controller to enqueue telegrams with.
   */
  TelegramClient(uint16_t port, uint32_t session_timeout_ms,
                 ebus::Controller& controller);
  ~TelegramClient();

  TelegramClient(const TelegramClient&) = delete;
  TelegramClient& operator=(const TelegramClient&) = delete;

  bool start();
  void stop();
  bool isRunning() const noexcept;

  uint16_t port() const noexcept { return port_; }

  /**
   * Copies a completed transaction into the bounded response queue. Safe to
   * call from the controller's reactor callback.
   */
  void onProtocolInfo(const ebus::ProtocolInfo& info);

  static bool parseHexLine(std::string_view line, uint8_t* payload,
                           size_t payload_capacity, size_t& payload_size);

 private:
  static constexpr size_t max_clients = 4;
  static constexpr size_t max_line_bytes = 128;

  struct ClientState {
    char line[max_line_bytes + 1]{};
    size_t line_size = 0;
    uint64_t client_id = 0;
  };

  struct PendingRequest {
    int client_fd = -1;
    uint64_t client_id = 0;
    Clock::time_point submitted_at{};
  };

  void ioLoop();
  void handleLine(int client_fd, std::string_view line);
  bool sendLine(int client_fd, std::string_view json);
  void sendFailure(int client_fd, std::string_view reason);
  void closeClient(int client_fd, uint64_t client_id);
  void cleanupExpiredSessions();
  void sendJsonResponse(int client_fd, const Completion& completion);

  uint16_t port_;
  uint32_t session_timeout_ms_;
  ebus::Controller& controller_;

  std::atomic<bool> running_{false};
  std::atomic<uint32_t> dropped_responses_{0};
  std::unique_ptr<platform::Socket> listen_socket_;
  std::unique_ptr<platform::ServiceThread> worker_;
  platform::Queue<Completion> response_queue_{8};

  std::unordered_map<uint32_t, PendingRequest> pending_;
  std::unordered_map<int, ClientState> clients_;
  uint64_t next_client_id_ = 1;
  platform::Mutex mutex_;
};

}  // namespace ebus::detail
