/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "app/telegram_client.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <ebus/detail/json_writer.hpp>
#include <ebus/detail/protocol_limits.hpp>
#include <ebus/types.hpp>
#include <ebus/utils.hpp>

#include "platform/mutex.hpp"
#include "platform/service_thread.hpp"
#include "platform/socket.hpp"
#include "utils/logger.hpp"

namespace ebus::detail {

namespace {

inline bool isHexDigit(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

inline uint8_t hexVal(char c) {
  if (c >= '0' && c <= '9') return static_cast<uint8_t>(c - '0');
  if (c >= 'a' && c <= 'f') return static_cast<uint8_t>(c - 'a' + 10);
  return static_cast<uint8_t>(c - 'A' + 10);
}

std::string_view statusToString(bool is_error, ProtocolError protocol_error) {
  if (!is_error) return "ACK";
  switch (protocol_error) {
    case ProtocolError::fsm_timeout:
    case ProtocolError::total_transfer_timeout:
      return "timeout";
    case ProtocolError::arbitration_lost:
    case ProtocolError::error_active_master:
    case ProtocolError::error_active_master_ack:
      return "bus_error";
    case ProtocolError::error_active_slave:
    case ProtocolError::error_active_slave_ack:
      return "NAK";
    default:
      return "error";
  }
}

}  // namespace

TelegramClient::TelegramClient(uint16_t port, uint32_t session_timeout_ms,
                               ebus::Controller& controller)
    : port_(port),
      session_timeout_ms_(session_timeout_ms),
      controller_(controller) {}

TelegramClient::~TelegramClient() { stop(); }

bool TelegramClient::start() {
  if (running_.load(std::memory_order_acquire)) return true;

  listen_socket_ = std::make_unique<platform::Socket>(
      platform::Socket::createListenSocket(port_));
  if (!listen_socket_ || !listen_socket_->isValid()) {
    listen_socket_.reset();
    EBUS_LOG_ERROR_F("[TelegramClient] Failed to listen on port %u", port_);
    return false;
  }

  running_.store(true, std::memory_order_release);
  worker_ = std::make_unique<platform::ServiceThread>(
      "TelegramClient", [this]() { ioLoop(); },
      OrchestrationLimits::default_stack_size,
      OrchestrationLimits::default_priority);
  worker_->start();

  EBUS_LOG_INFO_F("[TelegramClient] Listening on port %u", port_);
  return true;
}

void TelegramClient::stop() {
  if (!running_.load(std::memory_order_acquire)) {
    return;
  }

  running_.store(false, std::memory_order_release);
  if (worker_) {
    worker_->join();
    worker_.reset();
  }
  if (listen_socket_) {
    listen_socket_->close();
    listen_socket_.reset();
  }

  platform::LockGuard<platform::Mutex> lock(mutex_);
  pending_.clear();
  for (const auto& entry : clients_) {
    platform::close(entry.first);
  }
  clients_.clear();
}

bool TelegramClient::isRunning() const noexcept {
  return running_.load(std::memory_order_acquire);
}

void TelegramClient::ioLoop() {
  int listen_fd = listen_socket_->getFd();

  while (running_.load(std::memory_order_acquire)) {
    fd_set readfds;
    FD_ZERO(&readfds);
    FD_SET(listen_fd, &readfds);
    int max_fd = listen_fd;

    {
      platform::LockGuard<platform::Mutex> lock(mutex_);
      for (const auto& entry : clients_) {
        FD_SET(entry.first, &readfds);
        if (entry.first > max_fd) max_fd = entry.first;
      }
    }

    timeval tv{};
    tv.tv_sec = 0;
    tv.tv_usec = 200000;
    int activity = select(max_fd + 1, &readfds, nullptr, nullptr, &tv);
    if (activity < 0) {
      if (platform::isInterrupted()) continue;
      EBUS_LOG_ERROR_F("[TelegramClient] select() failed: %s", strerror(errno));
      break;
    }
    if (!running_.load(std::memory_order_acquire)) break;

    if (FD_ISSET(listen_fd, &readfds)) {
      int client_fd = listen_socket_->accept();
      if (client_fd >= 0) {
        platform::LockGuard<platform::Mutex> lock(mutex_);
        if (clients_.size() < max_clients) {
          ClientState client_state{};
          client_state.client_id = next_client_id_++;
          clients_.emplace(client_fd, client_state);
        } else {
          platform::close(client_fd);
        }
      }
    }

    if (activity > 0) {
      int client_fds[max_clients]{};
      uint64_t client_ids[max_clients]{};
      size_t client_count = 0;
      {
        platform::LockGuard<platform::Mutex> lock(mutex_);
        for (const auto& entry : clients_) {
          if (client_count < max_clients) {
            client_fds[client_count++] = entry.first;
            client_ids[client_count - 1] = entry.second.client_id;
          }
        }
      }

      for (size_t client_index = 0; client_index < client_count;
           ++client_index) {
        int client_fd = client_fds[client_index];
        uint64_t client_id = client_ids[client_index];
        if (!FD_ISSET(client_fd, &readfds)) continue;
        {
          platform::LockGuard<platform::Mutex> lock(mutex_);
          auto it = clients_.find(client_fd);
          if (it == clients_.end() || it->second.client_id != client_id) {
            continue;
          }
        }

        char receive_buffer[256];
        ssize_t received =
            platform::recv(client_fd, receive_buffer, sizeof(receive_buffer),
                           platform::Flags::dont_wait);
        if (received < 0) {
          if (platform::isWouldBlock() || platform::isInterrupted()) {
            continue;
          }
          closeClient(client_fd, client_id);
          continue;
        }
        if (received == 0) {
          closeClient(client_fd, client_id);
          continue;
        }

        bool close_socket = false;
        bool line_overflow = false;
        for (ssize_t i = 0; i < received; ++i) {
          char c = receive_buffer[i];
          char line[max_line_bytes + 1]{};
          bool has_line = false;
          {
            platform::LockGuard<platform::Mutex> lock(mutex_);
            auto it = clients_.find(client_fd);
            if (it == clients_.end()) {
              close_socket = true;
              break;
            }
            ClientState& state = it->second;
            if (state.line_size > max_line_bytes) {
              line_overflow = true;
              break;
            }
            if (c == '\n') {
              size_t line_size = state.line_size;
              state.line[state.line_size] = '\0';
              if (line_size > 0 && state.line[line_size - 1] == '\r') {
                --line_size;
              }
              if (line_size > 0) {
                std::memcpy(line, state.line, line_size);
                has_line = true;
              }
              state.line_size = 0;
              state.line[0] = '\0';
            } else {
              state.line[state.line_size++] = c;
            }
          }
          if (has_line) {
            handleLine(client_fd, std::string_view(line, std::strlen(line)));
          }
        }

        {
          platform::LockGuard<platform::Mutex> lock(mutex_);
          auto it = clients_.find(client_fd);
          if (it != clients_.end() && it->second.line_size > max_line_bytes) {
            line_overflow = true;
          }
        }

        if (line_overflow || close_socket) {
          if (line_overflow && !close_socket) {
            sendFailure(client_fd, "line_too_long");
          }
          closeClient(client_fd, client_id);
        }
      }
    }

    Completion completion;
    while (response_queue_.tryPop(completion)) {
      bool connected = false;
      {
        platform::LockGuard<platform::Mutex> lock(mutex_);
        auto it = clients_.find(completion.client_fd);
        connected = it != clients_.end() &&
                    it->second.client_id == completion.client_id;
      }
      if (connected) {
        sendJsonResponse(completion.client_fd, completion);
      }
    }
    uint32_t dropped =
        dropped_responses_.exchange(0, std::memory_order_relaxed);
    if (dropped > 0) {
      EBUS_LOG_ERROR_F(
          "[TelegramClient] Closed %u client(s) after response queue overflow",
          static_cast<unsigned>(dropped));
    }

    cleanupExpiredSessions();
  }
}

void TelegramClient::handleLine(int client_fd, std::string_view line) {
  uint8_t payload[max_line_bytes / 2]{};
  size_t payload_size = 0;
  if (!parseHexLine(line, payload, sizeof(payload), payload_size)) {
    sendFailure(client_fd, "invalid_hex");
    return;
  }
  if (payload_size < 4) {
    sendFailure(client_fd, "telegram_too_short");
    return;
  }
  if (payload[0] == Symbols::syn || payload[0] == Symbols::ext) {
    sendFailure(client_fd, "invalid_target");
    return;
  }

  uint8_t nn = payload[3];
  if (nn > SequenceLimits::max_data_bytes) {
    sendFailure(client_fd, "data_too_long");
    return;
  }
  if (payload_size != static_cast<size_t>(4 + nn)) {
    sendFailure(client_fd, "length_mismatch");
    return;
  }
  if (payload[1] == Symbols::syn || payload[1] == Symbols::ext ||
      payload[2] == Symbols::syn || payload[2] == Symbols::ext) {
    sendFailure(client_fd, "invalid_command_byte");
    return;
  }

  uint32_t session_id = 0;
  {
    platform::LockGuard<platform::Mutex> lock(mutex_);
    auto client = clients_.find(client_fd);
    if (client == clients_.end()) return;
    session_id = controller_.enqueue(detail::DeviceLimits::scan_priority,
                                     ByteView(payload, payload_size));
    if (session_id != 0) {
      pending_.emplace(
          session_id,
          PendingRequest{client_fd, client->second.client_id, Clock::now()});
    }
  }
  if (session_id == 0) {
    sendFailure(client_fd, "queue_full");
  }
}

bool TelegramClient::parseHexLine(std::string_view line, uint8_t* payload,
                                  size_t payload_capacity,
                                  size_t& payload_size) {
  payload_size = 0;
  if (payload == nullptr) return false;

  for (size_t i = 0; i < line.size();) {
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
    if (i >= line.size()) break;
    if (!isHexDigit(line[i])) return false;
    if (i + 1 >= line.size() || !isHexDigit(line[i + 1])) return false;
    if (payload_size >= payload_capacity) return false;
    payload[payload_size++] =
        static_cast<uint8_t>((hexVal(line[i]) << 4) | hexVal(line[i + 1]));
    i += 2;
  }
  return payload_size > 0;
}

bool TelegramClient::sendLine(int client_fd, std::string_view json) {
  const auto deadline = Clock::now() + std::chrono::seconds(1);
  auto send_all = [&](const char* data, size_t size) {
    size_t sent = 0;
    while (sent < size) {
      ssize_t result = platform::send(client_fd, data + sent, size - sent,
                                      platform::Flags::dont_wait);
      if (result > 0) {
        sent += static_cast<size_t>(result);
        continue;
      }
      if (result < 0 && platform::isInterrupted()) continue;
      if (result < 0 && platform::isWouldBlock() && Clock::now() < deadline) {
        fd_set writefds;
        FD_ZERO(&writefds);
        FD_SET(client_fd, &writefds);
        timeval timeout{};
        timeout.tv_usec = 100000;
        int ready =
            select(client_fd + 1, nullptr, &writefds, nullptr, &timeout);
        if (ready > 0 && FD_ISSET(client_fd, &writefds)) continue;
        if (ready < 0 && platform::isInterrupted()) continue;
      }
      return false;
    }
    return true;
  };

  if (send_all(json.data(), json.size()) && send_all("\n", 1)) return true;
  closeClient(client_fd, 0);
  return false;
}

void TelegramClient::sendFailure(int client_fd, std::string_view reason) {
  char response[128]{};
  size_t response_size = 0;
  ebus::detail::JsonWriter writer([&](std::string_view chunk) {
    if (response_size + chunk.size() < sizeof(response)) {
      std::memcpy(response + response_size, chunk.data(), chunk.size());
      response_size += chunk.size();
    }
  });
  {
    auto scope = writer.objectScope();
    writer.writeField("status", "failed");
    writer.writeField("error", reason);
  }
  writer.flush();
  sendLine(client_fd, std::string_view(response, response_size));
}

void TelegramClient::closeClient(int client_fd, uint64_t client_id) {
  platform::LockGuard<platform::Mutex> lock(mutex_);
  auto client = clients_.find(client_fd);
  if (client == clients_.end() ||
      (client_id != 0 && client->second.client_id != client_id)) {
    return;
  }
  uint64_t active_client_id = client->second.client_id;
  platform::close(client_fd);
  clients_.erase(client);
  for (auto pending = pending_.begin(); pending != pending_.end();) {
    if (pending->second.client_id == active_client_id) {
      pending = pending_.erase(pending);
    } else {
      ++pending;
    }
  }
}

void TelegramClient::cleanupExpiredSessions() {
  Clock::time_point now = Clock::now();

  for (;;) {
    int expired_fd = -1;
    uint64_t expired_id = 0;
    {
      platform::LockGuard<platform::Mutex> lock(mutex_);
      for (const auto& entry : pending_) {
        if (now - entry.second.submitted_at >=
            std::chrono::milliseconds(session_timeout_ms_)) {
          expired_fd = entry.second.client_fd;
          expired_id = entry.second.client_id;
          break;
        }
      }
    }
    if (expired_fd < 0) break;
    closeClient(expired_fd, expired_id);
  }
}

void TelegramClient::onProtocolInfo(const ebus::ProtocolInfo& info) {
  if (!running_.load(std::memory_order_acquire) || info.session_id == 0) return;

  PendingRequest pending{};
  bool found = false;
  {
    platform::LockGuard<platform::Mutex> lock(mutex_);
    auto it = pending_.find(info.session_id);
    if (it != pending_.end()) {
      pending = it->second;
      pending_.erase(it);
      found = true;
    }
  }

  if (!found) return;

  Completion completion{};
  completion.session_id = info.session_id;
  completion.client_fd = pending.client_fd;
  completion.client_id = pending.client_id;
  completion.timestamp = info.timestamp;
  completion.is_error = info.is_error;
  completion.attempts = info.attempts;
  completion.telegram_type = info.telegram_type;
  completion.protocol_error = info.protocol_error;
  completion.result = info.result;
  completion.master_size =
      std::min(info.master_view.size(), sizeof(completion.master));
  completion.slave_size =
      std::min(info.slave_view.size(), sizeof(completion.slave));
  if (completion.master_size > 0) {
    std::memcpy(completion.master, info.master_view.data(),
                completion.master_size);
  }
  if (completion.slave_size > 0) {
    std::memcpy(completion.slave, info.slave_view.data(),
                completion.slave_size);
  }

  if (!response_queue_.tryPush(completion)) {
    closeClient(pending.client_fd, pending.client_id);
    dropped_responses_.fetch_add(1, std::memory_order_relaxed);
  }
}

void TelegramClient::sendJsonResponse(int client_fd,
                                      const Completion& completion) {
  char response[512]{};
  size_t response_size = 0;
  ebus::detail::JsonWriter writer([&](std::string_view chunk) {
    if (response_size + chunk.size() < sizeof(response)) {
      std::memcpy(response + response_size, chunk.data(), chunk.size());
      response_size += chunk.size();
    }
  });
  {
    auto scope = writer.objectScope();
    writer.writeField("session_id", completion.session_id);
    writer.writeField("status", statusToString(completion.is_error,
                                               completion.protocol_error));
    writer.writeField("telegram_type",
                      ebus::toString(completion.telegram_type));
    writer.writeField("attempts", static_cast<uint32_t>(completion.attempts));
    if (completion.master_size > 0) {
      writer.writeFieldHex("master_hex",
                           ByteView(completion.master, completion.master_size));
    }
    if (completion.telegram_type == TelegramType::master_slave &&
        completion.slave_size > 0) {
      writer.writeFieldHex("slave_hex",
                           ByteView(completion.slave, completion.slave_size));
    }
    if (completion.is_error) {
      writer.writeField("protocol_error",
                        ebus::toString(completion.protocol_error));
      writer.writeField("result", ebus::toString(completion.result));
    } else {
      writer.writeField("protocol_error", nullptr);
      writer.writeField("result", nullptr);
    }
    writer.writeField("timestamp", completion.timestamp);
  }
  writer.flush();
  sendLine(client_fd, std::string_view(response, response_size));
}

}  // namespace ebus::detail
