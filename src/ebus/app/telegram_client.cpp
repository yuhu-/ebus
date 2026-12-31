/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "app/telegram_client.hpp"

#if !defined(ESP_PLATFORM)
#include <sys/select.h>
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <ebus/detail/protocol_limits.hpp>
#include <ebus/detail/telegram_request.hpp>
#include <ebus/detail/telegram_transaction.hpp>
#include <ebus/priority.hpp>
#include <ebus/types.hpp>
#include <ebus/utils.hpp>
#include <lessjson/json_writer.hpp>

#include "platform/mutex.hpp"
#include "platform/service_thread.hpp"
#include "platform/socket.hpp"
#include "utils/logger.hpp"

namespace ebus::detail {

TelegramClient::TelegramClient(uint16_t port, uint32_t session_timeout_ms,
                               ebus::Controller& controller)
    : port_(port),
      session_timeout_ms_(session_timeout_ms),
      controller_(controller) {}

TelegramClient::~TelegramClient() { stop(); }

bool TelegramClient::start() {
  if (running_.load(std::memory_order_acquire)) return true;

  if (!wakeup_signal_.init()) {
    EBUS_LOG_ERROR("[TelegramClient] Failed to initialize wakeup signal");
    return false;
  }

  listen_socket_ = std::make_unique<platform::Socket>(
      platform::Socket::createListenSocket(port_));
  if (!listen_socket_ || !listen_socket_->isValid()) {
    listen_socket_.reset();
    wakeup_signal_.close();
    EBUS_LOG_ERROR_F("[TelegramClient] Failed to listen on port %u", port_);
    return false;
  }

  running_.store(true, std::memory_order_release);
  worker_ = std::make_unique<platform::ServiceThread>(
      "telegram_client", [this]() { ioLoop(); },
      OrchestrationLimits::telegram_client_stack_size,
      OrchestrationLimits::telegram_client_priority);
  worker_->start();

  EBUS_LOG_INFO_F("[TelegramClient] Listening on port %u", port_);
  return true;
}

void TelegramClient::stop() {
  if (!running_.exchange(false, std::memory_order_acq_rel)) {
    return;
  }

  wakeup_signal_.signal();
  if (worker_) {
    worker_->join();
    worker_.reset();
  }
  wakeup_signal_.close();
  if (listen_socket_) {
    listen_socket_->close();
    listen_socket_.reset();
  }

  ebus::StaticVector<uint32_t, TelegramClientLimits::max_pending>
      cancelled_sessions;
  {
    platform::LockGuard<platform::Mutex> lock(mutex_);
    for (const auto& entry : pending_) {
      cancelled_sessions.push_back(entry.session_id);
    }
    pending_.clear();
  }

  for (const auto& client : clients_) {
    platform::close(client.fd);
  }
  clients_.clear();

  for (uint32_t session_id : cancelled_sessions) {
    controller_.cancel(session_id);
  }
}

bool TelegramClient::isRunning() const noexcept {
  return running_.load(std::memory_order_acquire);
}

void TelegramClient::setSessionTimeout(uint32_t timeout_ms) noexcept {
  session_timeout_ms_.store(timeout_ms, std::memory_order_relaxed);
  wakeup_signal_.signal();
}

platform::ServiceThread::Status TelegramClient::getThreadStatus() const {
  if (worker_) {
    return worker_->status();
  }
  return platform::ServiceThread::Status{"telegram_client", -1, -1};
}

void TelegramClient::ioLoop() {
  const int listen_fd = listen_socket_->getFd();
  const int wakeup_fd = wakeup_signal_.getReadFd();

  while (running_.load(std::memory_order_acquire)) {
    fd_set readfds;
    fd_set writefds;
    FD_ZERO(&readfds);
    FD_ZERO(&writefds);
    FD_SET(listen_fd, &readfds);
    int max_fd = listen_fd;
    if (wakeup_fd >= 0) {
      FD_SET(wakeup_fd, &readfds);
      if (wakeup_fd > max_fd) max_fd = wakeup_fd;
    }

    for (const auto& client : clients_) {
      FD_SET(client.fd, &readfds);
      if (client.out_size > 0) FD_SET(client.fd, &writefds);
      if (client.fd > max_fd) max_fd = client.fd;
    }

    bool has_pending = false;
    {
      platform::LockGuard<platform::Mutex> lock(mutex_);
      has_pending = !pending_.empty();
    }

    const uint32_t timeout_cap =
        has_pending
            ? std::min<uint32_t>(
                  200, std::max<uint32_t>(10, session_timeout_ms_.load(
                                                  std::memory_order_relaxed) /
                                                  2))
            : 200;
    timeval tv{};
    tv.tv_sec = 0;
    tv.tv_usec = static_cast<long>(timeout_cap) * 1000L;

    const int activity = select(max_fd + 1, &readfds, &writefds, nullptr, &tv);
    if (activity < 0) {
      if (platform::isInterrupted()) continue;
      EBUS_LOG_ERROR_F("[TelegramClient] select() failed: %s",
                       std::strerror(errno));
      break;
    }
    if (!running_.load(std::memory_order_acquire)) break;

    if (wakeup_fd >= 0 && FD_ISSET(wakeup_fd, &readfds)) {
      wakeup_signal_.drain();
    }

    if (activity > 0) {
      struct ClientRef {
        int fd = -1;
        uint64_t client_id = 0;
      };
      ebus::StaticVector<ClientRef, TelegramClientLimits::max_clients>
          active_clients;
      for (const auto& client : clients_) {
        active_clients.push_back(ClientRef{client.fd, client.client_id});
      }

      for (const auto& client : active_clients) {
        if (FD_ISSET(client.fd, &writefds)) {
          flushClientOutput(client.fd, client.client_id);
        }
        if (FD_ISSET(client.fd, &readfds)) {
          processClientRead(client.fd, client.client_id);
        }
      }
    }

    if (FD_ISSET(listen_fd, &readfds)) {
      acceptClient();
    }

    drainResponses();
    cleanupExpiredSessions();
  }
}

void TelegramClient::acceptClient() {
  const int client_fd = listen_socket_->accept();
  if (client_fd < 0) return;

  if (clients_.size() < TelegramClientLimits::max_clients) {
    ClientState client_state{};
    client_state.fd = client_fd;
    client_state.client_id = next_client_id_++;
    clients_.push_back(client_state);
  } else {
    platform::close(client_fd);
  }
}

void TelegramClient::processClientRead(int client_fd, uint64_t client_id) {
  if (!findClient(client_fd, client_id)) return;

  char receive_buffer[256];
  const ssize_t received =
      platform::recv(client_fd, receive_buffer, sizeof(receive_buffer),
                     platform::Flags::dont_wait);
  if (received < 0) {
    if (platform::isWouldBlock() || platform::isInterrupted()) return;
    closeClient(client_fd, client_id);
    return;
  }
  if (received == 0) {
    closeClient(client_fd, client_id);
    return;
  }

  char line[TelegramRequestLimits::max_hex_chars + 1]{};
  bool line_overflow = false;

  for (ssize_t i = 0; i < received; ++i) {
    ClientState* state = findClient(client_fd, client_id);
    if (!state) return;

    const char c = receive_buffer[i];
    if (c == '\n') {
      size_t len = state->line_size;
      if (len > 0 && state->line[len - 1] == '\r') {
        --len;
      }
      if (len > TelegramRequestLimits::max_hex_chars) {
        line_overflow = true;
        break;
      }
      state->line_size = 0;
      if (len > 0) {
        std::memcpy(line, state->line, len);
        handleLine(client_fd, client_id, std::string_view(line, len));
      }
    } else if (state->line_size > TelegramRequestLimits::max_hex_chars) {
      line_overflow = true;
      break;
    } else {
      state->line[state->line_size++] = c;
    }
  }

  if (!line_overflow) {
    ClientState* state = findClient(client_fd, client_id);
    if (state &&
        (state->line_size > TelegramRequestLimits::max_hex_chars + 1 ||
         (state->line_size == TelegramRequestLimits::max_hex_chars + 1 &&
          state->line[TelegramRequestLimits::max_hex_chars] != '\r'))) {
      line_overflow = true;
    }
  }

  if (line_overflow) {
    sendFailure(client_fd, client_id, "line_too_long");
    closeClient(client_fd, client_id);
  }
}

void TelegramClient::flushClientOutput(int client_fd, uint64_t client_id) {
  ClientState* client = findClient(client_fd, client_id);
  if (!client || client->out_size == 0) return;

  while (client->out_size > 0) {
    const ssize_t sent =
        platform::send(client_fd, client->out_buf + client->out_offset,
                       client->out_size, platform::Flags::dont_wait);
    if (sent > 0) {
      client->out_offset += static_cast<size_t>(sent);
      client->out_size -= static_cast<size_t>(sent);
      if (client->out_size == 0) client->out_offset = 0;
      continue;
    }
    if (sent < 0 && platform::isInterrupted()) continue;
    if (sent < 0 && platform::isWouldBlock()) return;
    closeClient(client_fd, client_id);
    return;
  }
}

void TelegramClient::drainResponses() {
  Completion completion;
  while (response_queue_.tryPop(completion)) {
    sendJsonResponse(completion.client_fd, completion.client_id, completion);
  }

  const uint32_t dropped =
      dropped_responses_.exchange(0, std::memory_order_relaxed);
  if (dropped > 0) {
    EBUS_LOG_ERROR_F(
        "[TelegramClient] Dropped %u response(s) after response queue overflow",
        static_cast<unsigned>(dropped));
  }
}

void TelegramClient::handleLine(int client_fd, uint64_t client_id,
                                std::string_view line) {
  uint8_t payload[TelegramRequestLimits::max_hex_chars / 2]{};
  size_t payload_size = 0;
  const auto request_error =
      parseTelegramRequestHex(line, payload, sizeof(payload), payload_size);
  if (request_error != TelegramRequestError::none) {
    sendFailure(client_fd, client_id, toString(request_error));
    return;
  }

  if (!findClient(client_fd, client_id)) return;

  uint32_t session_id = 0;
  {
    platform::LockGuard<platform::Mutex> lock(mutex_);
    size_t client_pending = 0;
    for (const auto& entry : pending_) {
      if (entry.client_id == client_id) ++client_pending;
    }

    if (client_pending < TelegramClientLimits::max_pending_per_client &&
        !pending_.full()) {
      session_id = controller_.enqueue(ebus::priority::send,
                                       ByteView(payload, payload_size));
      if (session_id != 0) {
        pending_.push_back(
            PendingRequest{session_id, client_fd, client_id, Clock::now()});
      }
    }
  }
  if (session_id == 0) {
    sendFailure(client_fd, client_id, "queue_full");
  }
}

bool TelegramClient::parseHexLine(std::string_view line, uint8_t* payload,
                                  size_t payload_capacity,
                                  size_t& payload_size) {
  return ebus::decodeHex(line, payload, payload_capacity, payload_size,
                         TelegramRequestLimits::max_hex_chars) ==
         ebus::HexDecodeResult::success;
}

void TelegramClient::queueOrSend(int client_fd, uint64_t client_id,
                                 std::string_view data) {
  ClientState* client = findClient(client_fd, client_id);
  if (!client) return;

  size_t offset = 0;
  if (client->out_size == 0) {
    while (offset < data.size()) {
      const ssize_t sent =
          platform::send(client_fd, data.data() + offset, data.size() - offset,
                         platform::Flags::dont_wait);
      if (sent > 0) {
        offset += static_cast<size_t>(sent);
        continue;
      }
      if (sent < 0 && platform::isInterrupted()) continue;
      if (sent < 0 && platform::isWouldBlock()) break;
      closeClient(client_fd, client_id);
      return;
    }
  }

  if (offset < data.size()) {
    const size_t remaining = data.size() - offset;
    if (client->out_offset > 0 &&
        client->out_offset + client->out_size + remaining >
            sizeof(client->out_buf)) {
      std::memmove(client->out_buf, client->out_buf + client->out_offset,
                   client->out_size);
      client->out_offset = 0;
    }
    if (client->out_size + remaining > sizeof(client->out_buf)) {
      EBUS_LOG_ERROR_F(
          "[TelegramClient] Closing slow client fd=%d after outbound buffer "
          "overflow",
          client_fd);
      closeClient(client_fd, client_id);
      return;
    }
    std::memcpy(client->out_buf + client->out_offset + client->out_size,
                data.data() + offset, remaining);
    client->out_size += remaining;
  }
}

void TelegramClient::sendFailure(int client_fd, uint64_t client_id,
                                 std::string_view reason) {
  char response[128]{};
  size_t response_size = 0;
  bool truncated = false;
  lessjson::JsonWriter writer([&](std::string_view chunk) {
    if (response_size + chunk.size() < sizeof(response)) {
      std::memcpy(response + response_size, chunk.data(), chunk.size());
      response_size += chunk.size();
    } else {
      truncated = true;
    }
  });
  writeTelegramFailure(writer, reason);
  writer.flush();
  if (truncated) {
    EBUS_LOG_ERROR("[TelegramClient] Failure JSON response truncated");
    return;
  }
  response[response_size++] = '\n';
  queueOrSend(client_fd, client_id, std::string_view(response, response_size));
}

void TelegramClient::closeClient(int client_fd, uint64_t client_id) {
  auto it =
      std::find_if(clients_.begin(), clients_.end(),
                   [client_fd, client_id](const ClientState& client) {
                     return client.fd == client_fd &&
                            (client_id == 0 || client.client_id == client_id);
                   });
  if (it == clients_.end()) return;

  const uint64_t active_client_id = it->client_id;
  platform::close(it->fd);
  clients_.erase(it);

  ebus::StaticVector<uint32_t, TelegramClientLimits::max_pending>
      cancelled_sessions;
  {
    platform::LockGuard<platform::Mutex> lock(mutex_);
    for (size_t i = 0; i < pending_.size();) {
      if (pending_[i].client_id == active_client_id) {
        cancelled_sessions.push_back(pending_[i].session_id);
        pending_.erase(pending_.begin() + i);
      } else {
        ++i;
      }
    }
  }

  for (uint32_t session_id : cancelled_sessions) {
    controller_.cancel(session_id);
  }
}

void TelegramClient::cleanupExpiredSessions() {
  const Clock::time_point now = Clock::now();
  const auto timeout = std::chrono::milliseconds(
      session_timeout_ms_.load(std::memory_order_relaxed));

  struct ClientRef {
    int fd = -1;
    uint64_t client_id = 0;
  };
  ebus::StaticVector<uint32_t, TelegramClientLimits::max_pending>
      cancelled_sessions;
  ebus::StaticVector<ClientRef, TelegramClientLimits::max_pending>
      expired_reports;
  ebus::StaticVector<ClientRef, TelegramClientLimits::max_clients>
      expired_clients;
  ebus::StaticVector<ClientRef, TelegramClientLimits::max_clients>
      clients_to_close;

  {
    platform::LockGuard<platform::Mutex> lock(mutex_);
    for (size_t i = 0; i < pending_.size();) {
      if (now - pending_[i].submitted_at >= timeout) {
        cancelled_sessions.push_back(pending_[i].session_id);
        const ClientRef ref{pending_[i].client_fd, pending_[i].client_id};
        // One report per request (not per client): pipelined requests each
        // consume exactly one response line.
        expired_reports.push_back(ref);
        if (std::none_of(expired_clients.begin(), expired_clients.end(),
                         [&ref](const ClientRef& existing) {
                           return existing.client_id == ref.client_id;
                         })) {
          expired_clients.push_back(ref);
        }
        pending_.erase(pending_.begin() + i);
      } else {
        ++i;
      }
    }

    for (const auto& ref : expired_clients) {
      const bool has_remaining =
          std::any_of(pending_.begin(), pending_.end(),
                      [&ref](const PendingRequest& entry) {
                        return entry.client_id == ref.client_id;
                      });
      if (!has_remaining) {
        clients_to_close.push_back(ref);
      }
    }
  }

  // Report every expired request before cancelling or closing: a silent
  // close would leave the client unable to tell a dropped session apart
  // from a dead server.
  for (const auto& ref : expired_reports) {
    sendFailure(ref.fd, ref.client_id, "session_timeout");
  }
  for (uint32_t session_id : cancelled_sessions) {
    controller_.cancel(session_id);
  }
  for (const auto& ref : clients_to_close) {
    closeClient(ref.fd, ref.client_id);
  }
}

TelegramClient::ClientState* TelegramClient::findClient(int client_fd,
                                                        uint64_t client_id) {
  for (auto& client : clients_) {
    if (client.fd == client_fd &&
        (client_id == 0 || client.client_id == client_id)) {
      return &client;
    }
  }
  return nullptr;
}

void TelegramClient::onProtocolInfo(const ebus::ProtocolInfo& info) {
  if (!running_.load(std::memory_order_acquire) || info.session_id == 0) return;

  {
    platform::LockGuard<platform::Mutex> lock(mutex_);
    for (size_t i = 0; i < pending_.size(); ++i) {
      if (pending_[i].session_id == info.session_id) {
        Completion completion{};
        completion.client_fd = pending_[i].client_fd;
        completion.client_id = pending_[i].client_id;
        copyTelegramTransaction(completion.transaction, info);

        if (!response_queue_.tryPush(completion)) {
          dropped_responses_.fetch_add(1, std::memory_order_relaxed);
        } else {
          pending_.erase(pending_.begin() + i);
        }
        wakeup_signal_.signal();
        return;
      }
    }
  }
}

void TelegramClient::sendJsonResponse(int client_fd, uint64_t client_id,
                                      const Completion& completion) {
  char response[512]{};
  size_t response_size = 0;
  bool truncated = false;
  lessjson::JsonWriter writer([&](std::string_view chunk) {
    if (response_size + chunk.size() < sizeof(response)) {
      std::memcpy(response + response_size, chunk.data(), chunk.size());
      response_size += chunk.size();
    } else {
      truncated = true;
    }
  });
  writeTelegramTransaction(writer, completion.transaction);
  writer.flush();
  if (truncated) {
    EBUS_LOG_ERROR("[TelegramClient] Transaction JSON response truncated");
    sendFailure(client_fd, client_id, "response_too_large");
    return;
  }
  response[response_size++] = '\n';
  queueOrSend(client_fd, client_id, std::string_view(response, response_size));
}

}  // namespace ebus::detail
