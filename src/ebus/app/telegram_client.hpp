/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <ebus/callbacks.hpp>
#include <ebus/controller.hpp>
#include <ebus/detail/protocol_limits.hpp>
#include <ebus/detail/telegram_request.hpp>
#include <ebus/detail/telegram_transaction.hpp>
#include <ebus/static_vector.hpp>
#include <ebus/types.hpp>
#include <memory>
#include <string_view>

#include "platform/mutex.hpp"
#include "platform/queue.hpp"
#include "platform/service_thread.hpp"
#include "platform/socket.hpp"

namespace ebus::detail {

/**
 * @brief Telegram (Layer 2/3) client: raw TCP socket listener accepting
 * complete eBUS master telegrams as hex lines.
 *
 * The connected client submits `ZZ PB SB NN [Data]` as a hex line (no QQ, no
 * CRC). The library prepends the configured source address (QQ), appends the
 * CRC byte, and performs byte stuffing internally via
 * Controller::enqueue() / Handler::createMaster(). Arbitration, CRC checking,
 * ACK waiting, and slave response collection are handled by the protocol
 * engine on all supported platforms.
 *
 * TelegramClient is NOT an AbstractClient subclass. AbstractClient is byte
 * oriented (onBusByte / SessionState / per-byte echo) and client-driven;
 * TelegramClient is request/response with Controller-internal timing.
 *
 * Completion is correlated via ProtocolInfo.session_id returned by
 * Controller::enqueue(). The result is serialized as a single JSON frame back
 * to the client socket.
 */
class TelegramClient {
 public:
  struct Completion {
    int client_fd = -1;
    uint64_t client_id = 0;
    TelegramTransaction transaction{};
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
  void setSessionTimeout(uint32_t timeout_ms) noexcept;
  platform::ServiceThread::Status getThreadStatus() const;

  /**
   * Copies a completed transaction into the bounded response queue. Safe to
   * call from the controller's reactor callback.
   */
  void onProtocolInfo(const ebus::ProtocolInfo& info);

  static bool parseHexLine(std::string_view line, uint8_t* payload,
                           size_t payload_capacity, size_t& payload_size);

 private:
  static constexpr size_t max_clients = 4;
  static constexpr size_t max_pending_per_client = 4;
  static constexpr size_t max_pending = max_clients * max_pending_per_client;
  static constexpr size_t max_line_bytes = max_telegram_request_hex_chars;
  static constexpr size_t max_out_bytes = 2048;

  struct ClientState {
    int fd = -1;
    uint64_t client_id = 0;
    char line[max_line_bytes + 2]{};
    size_t line_size = 0;
    char out_buf[max_out_bytes]{};
    size_t out_offset = 0;
    size_t out_size = 0;
  };

  struct PendingRequest {
    uint32_t session_id = 0;
    int client_fd = -1;
    uint64_t client_id = 0;
    Clock::time_point submitted_at{};
  };

  void ioLoop();
  void acceptClient();
  void processClientRead(int client_fd, uint64_t client_id);
  void flushClientOutput(int client_fd, uint64_t client_id);
  void drainResponses();
  void handleLine(int client_fd, uint64_t client_id, std::string_view line);
  void queueOrSend(int client_fd, uint64_t client_id, std::string_view data);
  void sendFailure(int client_fd, uint64_t client_id, std::string_view reason);
  void sendJsonResponse(int client_fd, uint64_t client_id,
                        const Completion& completion);
  void closeClient(int client_fd, uint64_t client_id);
  void cleanupExpiredSessions();
  ClientState* findClient(int client_fd, uint64_t client_id);

  uint16_t port_;
  std::atomic<uint32_t> session_timeout_ms_;
  ebus::Controller& controller_;

  std::atomic<bool> running_{false};
  std::atomic<uint32_t> dropped_responses_{0};
  platform::WakeupSignal wakeup_signal_;
  std::unique_ptr<platform::Socket> listen_socket_;
  std::unique_ptr<platform::ServiceThread> worker_;
  platform::Queue<Completion> response_queue_{max_pending * 2};

  // Protected by mutex_ (shared with Reactor thread in onProtocolInfo).
  ebus::StaticVector<PendingRequest, max_pending> pending_;
  mutable platform::Mutex mutex_;

  // Owned exclusively by ioLoop() while worker_ is running (and stop() after
  // worker_->join()).
  ebus::StaticVector<ClientState, max_clients> clients_;
  uint64_t next_client_id_ = 1;
};

}  // namespace ebus::detail
