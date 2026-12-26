/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "app/client_manager.hpp"

#include <unistd.h>

#include <algorithm>
#include <cassert>
#include <cinttypes>
#include <cstring>  // for strerror
#include <ebus/detail/protocol_limits.hpp>
#include <ebus/static_vector.hpp>
#include <ebus/utils.hpp>

#include "app/client.hpp"
#include "core/bus_handler.hpp"
#include "core/bus_monitor.hpp"
#include "core/request.hpp"
#include "platform/socket.hpp"
#include "platform/system.hpp"
#include "utils/logger.hpp"

namespace ebus::detail {

ClientManager::ClientManager(platform::Bus* bus, BusHandler* bus_handler,
                             Request* request, BusMonitor* bus_monitor)
    : bus_(bus),
      bus_handler_(bus_handler),
      request_(request),
      bus_monitor_(bus_monitor),
      running_(false),
      bus_queue_(ClientManagerLimits::bus_queue_size),
      session_state_(SessionState::idle),
      last_state_change_(Clock::now()) {
  regular_clients_.fill(nullptr);
  readonly_clients_.fill(nullptr);
  enhanced_clients_.fill(nullptr);

  if (!wakeup_signal_.init()) {
    EBUS_LOG_ERROR("[ClientManager] WakeupSignal init failed");
  }

  if (bus_handler_) {
    bus_handler_->setClientManagerBusEventInfoCallback(
        Delegate<void(const BusEventInfo&)>::bind<
            ClientManager, &ClientManager::onBusEventInfo>(this));
  }

  if (request_) {
    request_->setExternalBusRequestedCallback(
        Delegate<void()>::bind<ClientManager, &ClientManager::onBusRequested>(
            this));
  }
}

ClientManager::~ClientManager() {
  EBUS_LOG_INFO("[ClientManager] Destroying ClientManager...");
  stop();
  wakeup_signal_.close();
}

void ClientManager::start(const RuntimeConfig& config) {
  if (running_.load(std::memory_order_acquire)) return;

  {
    platform::LockGuard<platform::Mutex> lock(mutex_);
    if (config.network.enable_server) {
      // Update keepalive configuration from runtime config
      keepalive_idle_sec_ = config.network.keepalive_idle_sec;
      keepalive_interval_sec_ = config.network.keepalive_interval_sec;
      keepalive_count_ = config.network.keepalive_count;

      session_timeout_ =
          ::std::chrono::milliseconds(config.network.session_timeout_ms);
      transmit_timeout_ =
          ::std::chrono::milliseconds(config.network.transmit_timeout_ms);
      outbound_buffer_size_ = config.network.outbound_buffer_size;

      listen_socket_regular_ = std::make_unique<platform::Socket>(
          platform::Socket::createListenSocket(config.network.port_regular));
      if (listen_socket_regular_->isValid()) {
        EBUS_LOG_INFO_F(
            "[ClientManager] Listening for regular clients on port %u",
            config.network.port_regular);
      } else {
        EBUS_LOG_ERROR_F(
            "[ClientManager] ERROR: Failed to listen for regular clients on "
            "port %u",
            config.network.port_regular);
      }

      listen_socket_readonly_ = std::make_unique<platform::Socket>(
          platform::Socket::createListenSocket(config.network.port_readonly));
      if (listen_socket_readonly_->isValid()) {
        EBUS_LOG_INFO_F(
            "[ClientManager] Listening for readonly clients on port %u",
            config.network.port_readonly);
      } else {
        EBUS_LOG_ERROR_F(
            "[ClientManager] ERROR: Failed to listen for readonly clients on "
            "port %u",
            config.network.port_readonly);
      }

      listen_socket_enhanced_ = std::make_unique<platform::Socket>(
          platform::Socket::createListenSocket(config.network.port_enhanced));
      if (listen_socket_enhanced_->isValid()) {
        EBUS_LOG_INFO_F(
            "[ClientManager] Listening for enhanced clients on port %u",
            config.network.port_enhanced);
      } else {
        EBUS_LOG_ERROR_F(
            "[ClientManager] ERROR: Failed to listen for enhanced clients on "
            "port %u",
            config.network.port_enhanced);
      }
    }
  }

  running_.store(true);

  // Start the client I/O thread
  worker_ = std::make_unique<platform::ServiceThread>(
      "ebus_client",
      Delegate<void()>::bind<ClientManager, &ClientManager::clientIoLoop>(this),
      detail::OrchestrationLimits::client_manager_stack_size,
      detail::OrchestrationLimits::client_manager_priority);
  worker_->start();

  running_.store(true, std::memory_order_release);
}

void ClientManager::stop() {
  EBUS_LOG_INFO("[ClientManager] Stopping ClientManager...");
  running_.store(false, std::memory_order_release);
  running_.store(false);
  signalClientIoThread();
  if (worker_) {
    worker_->join();
    worker_.reset();
  }

  stopActiveSession(true);

  {
    platform::LockGuard<platform::Mutex> lock(mutex_);
    listen_socket_regular_.reset();
    listen_socket_readonly_.reset();
    listen_socket_enhanced_.reset();
  }
}

void ClientManager::setSessionTimeout(uint32_t timeout_ms) {
  platform::LockGuard<platform::Mutex> lock(mutex_);
  session_timeout_ = std::chrono::milliseconds(timeout_ms);
}

void ClientManager::setTransmitTimeout(uint32_t timeout_ms) {
  platform::LockGuard<platform::Mutex> lock(mutex_);
  transmit_timeout_ = std::chrono::milliseconds(timeout_ms);
}

void ClientManager::setMaxSessionAge(uint32_t age_ms) {
  platform::LockGuard<platform::Mutex> lock(mutex_);
  max_session_age_ = std::chrono::milliseconds(age_ms);
}

void ClientManager::setStuckWithdrawMs(uint32_t withdraw_ms) {
  platform::LockGuard<platform::Mutex> lock(mutex_);
  stuck_withdraw_ms_ = std::chrono::milliseconds(withdraw_ms);
}

void ClientManager::setOutgoingBufferSize(size_t size) {
  platform::LockGuard<platform::Mutex> lock(mutex_);
  outbound_buffer_size_ = size;
}

bool ClientManager::addClient(int fd, ClientType type) {
  platform::setNonBlocking(fd);
  // Explicitly keep TCP_NODELAY disabled (leave Nagle's algorithm ON) on
  // ESP_PLATFORM
#if defined(POSIX)
  int flag = 1;
  ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &flag, sizeof(flag));
#endif
  return addClient(std::make_unique<platform::Socket>(fd), type);
}

bool ClientManager::addClient(std::unique_ptr<platform::Socket> socket,
                              ClientType type) {
  // Thread 2 only (called from acceptNewConnections) — no mutex needed
  auto client =
      createClient(std::move(socket), request_, type, outbound_buffer_size_);
  if (!client) return false;

  int new_fd = client->getFd();

  auto& clients = [&]() -> auto& {
    switch (type) {
      case ClientType::regular:
        return regular_clients_;
      case ClientType::read_only:
        return readonly_clients_;
      case ClientType::enhanced:
        return enhanced_clients_;
      default:
        return regular_clients_;
    }
  }();

  // Evict any stale disconnected entries to free slots
  for (size_t i = 0; i < ClientManagerLimits::max_clients; ++i) {
    if (clients[i] && !clients[i]->isConnected()) {
      EBUS_LOG_INFO_F(
          "[ClientManager] Evicting stale disconnected client fd=%d at slot "
          "%zu",
          clients[i]->getFd(), i);
      clients[i]->stop();
      clients[i].reset();
    }
  }

  // Find first empty slot
  for (size_t i = 0; i < ClientManagerLimits::max_clients; ++i) {
    if (!clients[i]) {
      EBUS_LOG_INFO_F(
          "[ClientManager] Registered client fd=%d type=%d at slot %zu", new_fd,
          static_cast<int>(type), i);
      clients[i] = std::move(client);
      return true;
    }
  }

  EBUS_LOG_ERROR_F(
      "[ClientManager] ERROR: No free slot for client fd=%d type=%d", new_fd,
      static_cast<int>(type));
  client->stop();
  return false;
}

bool ClientManager::addClient(std::shared_ptr<AbstractClient> client) {
  if (!client) return false;

  // For mock clients (used in tests), default to regular
  // Production code should use addClient(int fd, ClientType type) instead
  ClientType type = ClientType::regular;

  platform::LockGuard<platform::Mutex> lock(mutex_);

  // Select the appropriate array based on type
  auto& clients = [&]() -> auto& {
    switch (type) {
      case ClientType::regular:
        return regular_clients_;
      case ClientType::read_only:
        return readonly_clients_;
      case ClientType::enhanced:
        return enhanced_clients_;
      default:
        // Should not happen, but default to regular to avoid crash on ESP32
        return regular_clients_;
    }
  }();

  // Proactively clean up any disconnected clients in this array to free slots
  // immediately
  for (size_t i = 0; i < ClientManagerLimits::max_clients; ++i) {
    if (clients[i] && !clients[i]->isConnected()) {
      EBUS_LOG_INFO(
          "[ClientManager] Removing disconnected client during addClient.");
      clients[i]->stop();
      clients[i].reset();
    }
  }

  // Find first empty slot and add the client directly
  for (size_t i = 0; i < ClientManagerLimits::max_clients; ++i) {
    if (!clients[i]) {
      clients[i] = std::move(client);
      return true;
    }
  }

  EBUS_LOG_ERROR("[ClientManager] No empty slot available for client.");
  client->stop();
  return false;
}

void ClientManager::removeClient(int fd) { removeClientByFd(fd); }

platform::ServiceThread::Status ClientManager::getThreadStatus() const {
  if (worker_) {
    return worker_->status();
  }
  return platform::ServiceThread::Status{"ebus_client", -1, -1};
}

ClientManagerStatus ClientManager::fetchStatus() const {
  auto map =
      [](const platform::ServiceThread::Status& s) -> ebus::ThreadStatus {
    return {s.name, s.task_stack_bytes, s.task_stack_free_bytes};
  };

  ebus::StaticVector<ClientStatus, ClientManagerLimits::max_clients * 3>
      snapshot;
  bool active = false;
  std::string session_str;
  std::string last_err;

  {
    platform::LockGuard<platform::Mutex> lock(mutex_);
    active = (current_active_sender_ != nullptr);
    session_str = ebus::toString(session_state_);
    last_err = last_error_message_;

    // Collect all clients
    for (auto& client : regular_clients_)
      if (client) snapshot.push_back(client->getClientStatus());
    for (auto& client : readonly_clients_)
      if (client) snapshot.push_back(client->getClientStatus());
    for (auto& client : enhanced_clients_)
      if (client) snapshot.push_back(client->getClientStatus());
  }

  ClientManagerStatus s{map(getThreadStatus()),
                        ebus::QueueStatus("bus_queue", bus_queue_.size(),
                                          ClientManagerLimits::bus_queue_size,
                                          max_bus_queue_.load()),
                        0,
                        active,
                        session_str,
                        last_err};
  for (const auto& info : snapshot) {
    s.clients.push_back(info);
  }

  if (bus_monitor_) {
    bus_monitor_->fetchMetrics([&](const Metrics& m) {
      s.bus_queue_dropped = m.client_manager.bus_queue_dropped;
    });
  }
  return s;
}

bool ClientManager::isSessionActive() const {
  platform::LockGuard<platform::Mutex> lock(mutex_);
  return session_state_ != SessionState::idle;
}

void ClientManager::onBusRequested() {
  platform::LockGuard<platform::Mutex> lock(mutex_);
  if (session_state_ != SessionState::request || !current_active_sender_) {
    return;
  }
  // Emission happened (timer fire or immediate write): consume the armed
  // QQ now — never before, so a withdraw/defuse pre-fire leaves byte and
  // session retryable. Stale completions (stop/start raced the fire) must
  // not eat the new session's byte: the generation guard skips them (the
  // emitted byte value itself is usually identical anyway — same retried
  // QQ — so skipping is purely bookkeeping hygiene).
  if (session_counter_ != armed_generation_) return;
  uint8_t qq = 0;
  if (!current_active_sender_->popPendingIncomingData(qq)) return;
  last_sent_byte_ = qq;
  // Drop pre-grant duplicates of the fired QQ: the enhanced client
  // re-sends QQ while the echo is slow, and any twin queued before the
  // grant is stale the moment the grant goes out — pumping it raw ahead
  // of the continuation bytes kills the telegram (live: 31 31 burst ->
  // "wrong symbol"). Continuation bytes differ by construction (target
  // address), so only exact twins are dropped.
  uint8_t head = 0;
  while (current_active_sender_->peekPendingIncomingData(head) && head == qq) {
    current_active_sender_->popPendingIncomingData(head);
    if (bus_monitor_)
      bus_monitor_->updateRequest([](auto& m) { m.stale_qq_dropped++; });
  }
  transitSessionState(SessionState::response);  // Waiting for echo evaluation
}

void ClientManager::onBusEventInfo(const BusEventInfo& info) {
  // Hot path: with no consumers (no connected clients, no active sender
  // session) there is nothing to forward to — drop silently instead of
  // waking the I/O thread ~500x/s for empty loop scans. One short lock;
  // behavior with any consumer attached is unchanged.
  {
    platform::LockGuard<platform::Mutex> lock(mutex_);
    if (!hasConsumersLocked()) return;
  }
  // Hot path: non-blocking push to queue, O(1) operation
  if (!bus_queue_.tryPush(info)) {
    // Queue full: discard oldest to make room (like Reactor does)
    if (bus_queue_.discard() > 0) {
      bus_queue_.tryPush(info);
    }
    if (bus_monitor_) {
      bus_monitor_->updateClientManager([](auto& m) { m.bus_queue_dropped++; });
    }
  }
  // Signal the I/O thread that a bus event is available
  signalClientIoThread();
}

void ClientManager::processBusEventInfo(const BusEventInfo& info) {
  // Collect all connected clients
  ebus::StaticVector<std::shared_ptr<AbstractClient>,
                     ClientManagerLimits::max_clients * 3>
      all_clients;
  std::shared_ptr<AbstractClient> active_sender;
  bool waiting_for_echo = false;
  bool syn_ends_session = false;

  {
    platform::LockGuard<platform::Mutex> lock(mutex_);
    if (!running_.load(std::memory_order_acquire)) return;
    active_sender = current_active_sender_;
    waiting_for_echo = session_state_ == SessionState::response;
    bool has_active_session = (session_state_ != SessionState::idle);
    bool in_transmit_or_response = (session_state_ == SessionState::transmit ||
                                    session_state_ == SessionState::response);
    syn_ends_session =
        in_transmit_or_response && info.result == RequestResult::observe_syn;

    // Snapshot all connected clients
    for (auto& client : regular_clients_)
      if (client && client->isConnected()) all_clients.push_back(client);
    for (auto& client : readonly_clients_)
      if (client && client->isConnected()) all_clients.push_back(client);
    for (auto& client : enhanced_clients_)
      if (client && client->isConnected()) all_clients.push_back(client);

    // Reset session timeout on active traffic; keep request state alive
    // across SYN waits, but do not let idle SYN heartbeats mask a stuck
    // transmit/response session.
    if (has_active_session && (!in_transmit_or_response ||
                               info.result != RequestResult::observe_syn)) {
      last_state_change_ = Clock::now();
    }
  }

  // Handle active sender's onBusByte and session state transitions
  if (active_sender && active_sender->isConnected()) {
    BridgeAction action = BridgeAction::keep_active;
    action = active_sender->onBusByte(info, waiting_for_echo);

    if (syn_ends_session) {
      // A SYN terminates any in-progress telegram; force re-arbitration
      // before the client can send again.
      stopActiveSession(false);
    } else if (action != BridgeAction::keep_active) {
      if (action == BridgeAction::stop_session) {
        if (bus_monitor_)
          bus_monitor_->updateRequest([](auto& m) { m.bus_request_blocked++; });
        stopActiveSession(false);
      } else if (action == BridgeAction::bypass_wait) {
        // Arbitration won - transition to transmit state and send next byte
        {
          platform::LockGuard<platform::Mutex> lock(mutex_);
          transitSessionState(SessionState::transmit);
        }
        // Send the next byte (this will acquire the mutex internally)
        trySendNextByte(active_sender);
      }
    }

    // Session state machine: handle state transitions based on bus events
    // Check current session state under mutex to avoid race conditions
    {
      platform::UniqueLock<platform::Mutex> lock(mutex_);
      if (session_state_ == SessionState::request) {
        lock.unlock();
        handleBusAvailableForSession();
      }
    }
  }

  // Forward byte to all connected clients (excluding active sender)
  for (auto& client : all_clients) {
    if (client == active_sender) continue;  // Skip active sender
    if (client && client->isConnected()) {
      client->enqueueOutgoingData(ByteView(&info.byte, 1));
    }
  }
}

void ClientManager::transitSessionState(const SessionState& state) {
  session_state_ = state;
  last_state_change_ = Clock::now();
}

void ClientManager::handleBusAvailableForSession() {
  std::shared_ptr<AbstractClient> active_sender;
  bool is_request_state = false;
  {
    platform::LockGuard<platform::Mutex> lock(mutex_);
    active_sender = current_active_sender_;
    is_request_state = (session_state_ == SessionState::request);
  }

  if (!is_request_state || !active_sender || !active_sender->isConnected())
    return;
  // Idle fast-path first: when the bus shows no activity for longer than
  // a contender could stay silent after SYN, the last SYN (if any) is
  // ancient history — waiting for the next one only burns the client's
  // arbitration budget (~132ms) for nothing. Note busAvailable() alone
  // cannot tell: its result latches from the last SYN and stays true
  // across indefinite silence. Emit the QQ now and evaluate its echo
  // through the normal Request FSM (first_won/lost/error all behave
  // exactly as on the timer path, including the stale-win guard via
  // noteQqWrite). Only compliant contender timing is assumed (all start
  // within ~100us of each other per Spec 6.3); a wildly late foreign
  // start collides and loses via normal wire-AND validation.
  // Never fires into our own in-flight attempt: Request must sit in
  // observe with no armed intent and no fresh SYN, otherwise our QQ
  // would jam it.
#if !defined(ESP_PLATFORM) || EBUS_SIMULATION
  if (bus_ && request_->getState() == RequestState::observe &&
      !request_->busRequestPending() &&
      bus_->lastActivityAgeUs() > ClientManagerLimits::external_idle_fire_us) {
    // Peek first: the intent must be armed for this exact byte before it
    // is consumed. Arming after pop (or never, as before) evaluates the
    // echo against a stale/zero address — seen live as a phantom
    // first_lost with ours=00 for a correctly emitted QQ.
    // Peek first: the intent must be armed for this exact byte, but the
    // byte is consumed only at actual emission (onBusRequested): a
    // withdraw/defuse before the fire leaves byte queued and session in
    // request, so the next SYN retries cleanly instead of stranding a
    // consumed QQ in a response-state session (live sid-5 shape).
    uint8_t first_byte = 0;
    if (!active_sender->peekPendingIncomingData(first_byte)) {
      last_error_message_ = "Client sent no data for bus request.";
      EBUS_LOG_ERROR("[ClientManager] Client fd=" +
                     std::to_string(active_sender->getFd()) +
                     " sent no data for bus request");
      stopActiveSession(true);
      return;
    }
    {
      platform::LockGuard<platform::Mutex> lock(mutex_);
      if (session_state_ != SessionState::request ||
          current_active_sender_ != active_sender) {
        return;  // Session state changed, abort (byte stays queued)
      }
      if (!request_->requestBus(first_byte, true)) {
        // Lock/bar raced in after the observe check: the byte stays
        // queued via the peek stash and is retried on the next bus
        // availability signal. Transient — never kills the session.
        return;
      }
      // Armed, not yet emitted: session stays request, byte stays queued.
      // onBusRequested() consumes + transits at actual emission.
      intent_armed_at_ = Clock::now();
      armed_generation_ = session_counter_;
    }
    EBUS_LOG_INFO_F(
        "[ClientManager] Session fd=%d: QQ fired master=%02x idle=%" PRIu64
        "us",
        active_sender->getFd(), first_byte, bus_->lastActivityAgeUs());
    bus_->writeByte(first_byte);
    bus_->noteQqWrite();
    request_->busRequestCompleted();
    return;
  }

#endif

  if (request_->busAvailable()) {
    uint8_t first_byte = 0;
    if (!active_sender->peekPendingIncomingData(first_byte)) {
      last_error_message_ = "Client sent no data for bus request.";
      EBUS_LOG_ERROR("[ClientManager] Client fd=" +
                     std::to_string(active_sender->getFd()) +
                     " sent no data for bus request");
      stopActiveSession(true);
      return;
    }
    {
      platform::LockGuard<platform::Mutex> lock(mutex_);
      // Verify session is still in request state
      if (session_state_ != SessionState::request ||
          current_active_sender_ != active_sender) {
        return;  // Session state changed, abort (byte stays queued)
      }
      // active_sender->armSynFilter();

      // Arm may still refuse on a lost race; the peek stash keeps the
      // byte queued for retry instead of dropping it. No pop, no
      // transit here: onBusRequested() consumes at actual emission.
      if (!request_->requestBus(first_byte, true)) return;
      intent_armed_at_ = Clock::now();
      armed_generation_ = session_counter_;
    }
    return;
  }
}

void ClientManager::tryStartSessionForClient(
    std::shared_ptr<AbstractClient>& client) {
  if (!client || !client->isConnected() || !client->isWriteCapable() ||
      !client->hasPendingIncomingData()) {
    return;
  }

  platform::LockGuard<platform::Mutex> lock(mutex_);
  // Can only start if no active session and not busy
  if (current_active_sender_ || session_state_ != SessionState::idle) {
    return;
  }

  current_active_sender_ = client;
  uint32_t sid = ++session_counter_;
  transitSessionState(SessionState::request);
  session_start_ = Clock::now();
  // Fresh session: no stale peek from a previous life on this client
  // object (a dead request's QQ must never leak in).
  client->discardPeekedByte();
  EBUS_LOG_INFO_F(
      "[ClientManager] Session started for client fd=%d sid=%" PRIu32,
      client->getFd(), sid);
  client->onSessionStart(sid);
}

void ClientManager::trySendNextByte(std::shared_ptr<AbstractClient>& client) {
  if (!client || !client->isConnected()) return;

  uint8_t send_byte = 0;
  if (client->popPendingIncomingData(send_byte)) {
    platform::LockGuard<platform::Mutex> lock(mutex_);
    bus_->writeByte(send_byte);
    last_sent_byte_ = send_byte;

    if (send_byte == Symbols::syn) {
      // Session complete after clean SYN, reset state but keep client
      // connected.
      transitSessionState(SessionState::idle);
      current_active_sender_.reset();
      EBUS_LOG_INFO_F("[ClientManager] Session complete for client fd=%d",
                      client->getFd());
    } else {
      transitSessionState(SessionState::response);
    }
  }
}

void ClientManager::stopActiveSession(bool close_socket) {
  std::shared_ptr<AbstractClient> old_sender;
  {
    platform::LockGuard<platform::Mutex> lock(mutex_);
    if (!current_active_sender_) return;
    old_sender = current_active_sender_;
    current_active_sender_.reset();
    session_state_ = SessionState::idle;
    old_sender->discardPeekedByte();
    last_error_message_ = "Session stopped by ClientManager.";
    EBUS_LOG_INFO_F("[ClientManager] Stopping session for client fd=%d%s",
                    old_sender->getFd(), close_socket ? ", closing" : "");
  }
  // Session end is not connection end: lost arbitration or cap expiry
  // leave a live peer whose failed response is already queued — closing
  // would force a reconnect per failed attempt. Close only dead/silent
  // peers and on shutdown.
  if (close_socket && old_sender) old_sender->stop();
  if (request_) request_->reset();
}

void ClientManager::checkSessionTimeout() {
  std::shared_ptr<AbstractClient> active_sender;
  SessionState current_state;
  Clock::time_point last_change;
  Clock::time_point started;
  std::chrono::milliseconds max_age;
  Clock::time_point armed_at;
  std::chrono::milliseconds stuck_ms;

  {
    platform::LockGuard<platform::Mutex> lock(mutex_);
    active_sender = current_active_sender_;
    current_state = session_state_;
    last_change = last_state_change_;
    started = session_start_;
    max_age = max_session_age_;
    armed_at = intent_armed_at_;
    stuck_ms = stuck_withdraw_ms_;
  }

  if (!active_sender) return;

  auto now = Clock::now();

  // Absolute lifetime first: idle timeouts refresh on every bus event and
  // every pumped byte, so a retrying peer keeps a dead session alive
  // forever (observed: raw-pumped QQs without arbitration until the peer
  // gives up). The cap bounds that spiral; expiry closes TCP for a clean
  // peer restart.
  if (now - started > max_age) {
    EBUS_LOG_ERROR_F(
        "[ClientManager] Session age exceeded %llums in state %s for "
        "client fd=%d, stopping",
        static_cast<long long>(max_age.count()), ebus::toString(current_state),
        active_sender->getFd());
    last_error_message_ = "Session exceeded maximum lifetime.";
    stopActiveSession(false);
    if (bus_monitor_)
      bus_monitor_->updateRequest([](auto& m) { m.session_timeouts++; });
    return;
  }

  auto elapsed = now - last_change;
  auto current_timeout = (current_state == SessionState::transmit)
                             ? transmit_timeout_
                             : session_timeout_;

  // Convert timeout to Clock::duration for comparison
  auto timeout_duration =
      std::chrono::duration_cast<Clock::duration>(current_timeout);

  // Stuck-intent rescue (before the idle check): an armed intent that
  // never fires — SYN-timer path starving on a backlogged UART queue
  // while the armed flag locks out the idle fast-path. Withdraw + back
  // to request so the next availability signal re-arms cleanly (the
  // timer ISR re-checks pending, so a late fire is impossible by
  // construction). Transmit is never touched: a live transmission owns
  // its bytes by definition.
  if (request_ && current_state != SessionState::idle &&
      current_state != SessionState::transmit &&
      request_->busRequestPending() &&
      now - armed_at > std::chrono::duration_cast<Clock::duration>(stuck_ms)) {
    const auto stuck_us =
        std::chrono::duration_cast<std::chrono::microseconds>(now - armed_at)
            .count();
    // DEBUG, not INFO: re-arm follows in the same loop pass, so a
    // starving timer rescues every threshold period — INFO would flood
    // serial at that rate. The stuck_withdraws counter tracks rescues.
    EBUS_LOG_DEBUG_F(
        "[ClientManager] Withdrawing stuck intent (unfired %llius), "
        "re-arming for client fd=%d",
        static_cast<long long>(stuck_us), active_sender->getFd());
    request_->withdrawBusRequest();
    {
      platform::LockGuard<platform::Mutex> lock(mutex_);
      if (current_active_sender_ == active_sender) {
        transitSessionState(SessionState::request);
      }
    }
    if (bus_monitor_)
      bus_monitor_->updateRequest([](auto& m) { m.stuck_withdraws++; });
    return;
  }

  if (elapsed > timeout_duration) {
    EBUS_LOG_ERROR_F(
        "[ClientManager] Session timeout in state %s for client fd=%d",
        ebus::toString(current_state), active_sender->getFd());
    last_error_message_ = "Session timed out.";
    stopActiveSession(true);
    if (bus_monitor_)
      bus_monitor_->updateRequest([](auto& m) { m.session_timeouts++; });
  }
}

void ClientManager::handleActiveSenderDisconnected() {
  std::shared_ptr<AbstractClient> old_sender;
  {
    platform::UniqueLock<platform::Mutex> lock(mutex_);
    if (current_active_sender_ && !current_active_sender_->isConnected()) {
      int lost_fd = current_active_sender_->getFd();
      old_sender = current_active_sender_;
      current_active_sender_.reset();
      session_state_ = SessionState::idle;
      old_sender->discardPeekedByte();
      last_error_message_ = "Client disconnected.";
      EBUS_LOG_ERROR_F(
          "[ClientManager] Active sender fd=%d disconnected, aborting "
          "session",
          lost_fd);
      lock.unlock();
      old_sender->stop();
      request_->reset();
    }
  }
}

bool ClientManager::hasConsumersLocked() const {
  if (current_active_sender_) return true;
  auto any_connected = [](const ClientArray& arr) {
    return std::any_of(arr.begin(), arr.end(),
                       [](const auto& c) { return c && c->isConnected(); });
  };
  return any_connected(regular_clients_) || any_connected(readonly_clients_) ||
         any_connected(enhanced_clients_);
}

std::shared_ptr<AbstractClient> ClientManager::findClientByFdLocked(int fd) {
  for (auto& client : regular_clients_)
    if (client && client->getFd() == fd) return client;
  for (auto& client : readonly_clients_)
    if (client && client->getFd() == fd) return client;
  for (auto& client : enhanced_clients_)
    if (client && client->getFd() == fd) return client;

  return nullptr;
}

std::shared_ptr<AbstractClient> ClientManager::findClientByFd(int fd) {
  platform::LockGuard<platform::Mutex> lock(mutex_);
  return findClientByFdLocked(fd);
}

template <typename ClientArrayType>
bool removeFromArrayLocked(const std::shared_ptr<AbstractClient>& client,
                           ClientArrayType& client_array) {
  // mutex_ MUST be locked by caller
  for (size_t i = 0; i < ClientManagerLimits::max_clients; ++i) {
    if (client_array[i] == client) {
      client_array[i].reset();
      return true;
    }
  }
  return false;
}

void ClientManager::removeClientByFd(int fd) {
  std::shared_ptr<AbstractClient> client;
  {
    platform::LockGuard<platform::Mutex> lock(mutex_);
    client = findClientByFdLocked(fd);
    if (!client) return;

    // Remove from all client arrays (only one will match)
    removeFromArrayLocked(client, regular_clients_);
    removeFromArrayLocked(client, readonly_clients_);
    removeFromArrayLocked(client, enhanced_clients_);
  }  // Lock released before stopping client

  EBUS_LOG_INFO_F("[ClientManager] Removing client fd=%d", fd);
  client->stop();
}

std::shared_ptr<AbstractClient> ClientManager::removeClientByFdLocked(int fd) {
  // mutex_ MUST be locked by caller
  auto client = findClientByFdLocked(fd);
  if (!client) return nullptr;

  removeFromArrayLocked(client, regular_clients_);
  removeFromArrayLocked(client, readonly_clients_);
  removeFromArrayLocked(client, enhanced_clients_);

  return client;
}

void ClientManager::removeDisconnectedClients() {
  // Thread 2 only — client arrays not shared, no mutex needed
  ebus::StaticVector<std::shared_ptr<AbstractClient>,
                     ClientManagerLimits::max_clients * 3>
      to_stop;

  auto collect = [&](ClientArray& arr, const char* type_name) {
    for (size_t i = 0; i < ClientManagerLimits::max_clients; ++i) {
      if (arr[i] && !arr[i]->isConnected()) {
        EBUS_LOG_INFO_F(
            "[ClientManager] Removing disconnected %s client fd=%d slot=%zu",
            type_name, arr[i]->getFd(), i);
        to_stop.push_back(arr[i]);
        arr[i].reset();
      }
    }
  };

  collect(regular_clients_, "regular");
  collect(readonly_clients_, "readonly");
  collect(enhanced_clients_, "enhanced");

  for (auto& client : to_stop) {
    client->stop();
  }
}

void ClientManager::addListenerFds(fd_set& readfds, int& max_fd) {
  // Thread 2 only — no mutex needed
  auto add_listener = [&](const std::unique_ptr<platform::Socket>& listener) {
    if (!listener || !listener->isValid()) return;
    int fd = listener->getFd();
    FD_SET(fd, &readfds);
    if (fd > max_fd) max_fd = fd;
  };

  add_listener(listen_socket_regular_);
  add_listener(listen_socket_readonly_);
  add_listener(listen_socket_enhanced_);
}

void ClientManager::addClientFdsToSet(const ClientArray& clients,
                                      fd_set& readfds, fd_set& writefds,
                                      fd_set& exceptfds, int& max_fd) {
  // Thread 2 only — no mutex needed
  for (size_t i = 0; i < ClientManagerLimits::max_clients; ++i) {
    const auto& client = clients[i];
    if (!client || !client->isConnected()) continue;

    int fd = client->getFd();
    FD_SET(fd, &readfds);    // Always monitor for read
    FD_SET(fd, &exceptfds);  // Monitor for errors
    if (client->hasPendingOutgoingData()) {
      FD_SET(fd, &writefds);  // Monitor for write if buffer has data
    }
    if (fd > max_fd) max_fd = fd;
  }
}

int ClientManager::prepareFileDescriptors(fd_set& readfds, fd_set& writefds,
                                          fd_set& exceptfds) {
  FD_ZERO(&readfds);
  FD_ZERO(&writefds);
  FD_ZERO(&exceptfds);

  int max_fd = -1;

  // Add wakeup signal file descriptor
  int wakeup_fd = wakeup_signal_.getReadFd();
  if (wakeup_fd >= 0) {
    FD_SET(wakeup_fd, &readfds);
    max_fd = wakeup_fd;
  }

  // Thread 2 only — client arrays and listen sockets are not touched by other
  // threads here, no mutex needed
  addListenerFds(readfds, max_fd);
  addClientFdsToSet(regular_clients_, readfds, writefds, exceptfds, max_fd);
  addClientFdsToSet(readonly_clients_, readfds, writefds, exceptfds, max_fd);
  addClientFdsToSet(enhanced_clients_, readfds, writefds, exceptfds, max_fd);

  return max_fd;
}

void ClientManager::drainWakeupSignal(fd_set& readfds) {
  int wakeup_fd = wakeup_signal_.getReadFd();
  if (wakeup_fd < 0) return;

  if (FD_ISSET(wakeup_fd, &readfds)) {
    wakeup_signal_.drain();
    // std::cout << "[ClientManager] Wakeup signal drained" << std::endl;
  }
}

void ClientManager::acceptNewConnections(fd_set& readfds) {
  // Thread 2 only — listen sockets and client arrays not shared here
  auto try_accept = [&](std::unique_ptr<platform::Socket>& listener,
                        ClientType type) {
    if (!listener || !listener->isValid()) return;

    int listen_fd = listener->getFd();
    if (!FD_ISSET(listen_fd, &readfds)) return;

    int client_fd = listener->accept(keepalive_idle_sec_,
                                     keepalive_interval_sec_, keepalive_count_);
    if (client_fd >= 0) {
      EBUS_LOG_INFO_F(
          "[ClientManager] Connection accepted on listener fd %d-> client fd "
          "%d (type %d)",
          listen_fd, client_fd, static_cast<int>(type));
      if (!addClient(client_fd, type)) {
        EBUS_LOG_ERROR_F("[ClientManager] Failed to register client fd %d",
                         client_fd);
        platform::close(client_fd);
      }
    } else {
      EBUS_LOG_ERROR_F(
          "[ClientManager] accept() failed on listener fd %d, errno: %d",
          listen_fd, errno);
    }
  };

  try_accept(listen_socket_regular_, ClientType::regular);
  try_accept(listen_socket_readonly_, ClientType::read_only);
  try_accept(listen_socket_enhanced_, ClientType::enhanced);
}

void ClientManager::handleClientIO(fd_set& readfds, fd_set& writefds,
                                   fd_set& exceptfds) {
  // Thread 2 only — client arrays not shared, no mutex needed here
  ebus::StaticVector<std::shared_ptr<AbstractClient>,
                     ClientManagerLimits::max_clients * 3>
      to_stop;

  handleClientActivity(regular_clients_, readfds, writefds, exceptfds, to_stop);
  handleClientActivity(readonly_clients_, readfds, writefds, exceptfds,
                       to_stop);
  handleClientActivity(enhanced_clients_, readfds, writefds, exceptfds,
                       to_stop);

  for (auto& client : to_stop) {
    client->stop();
  }
}

void ClientManager::handleClientActivity(
    ClientArray& clients, fd_set& readfds, fd_set& writefds, fd_set& exceptfds,
    ebus::StaticVector<std::shared_ptr<AbstractClient>,
                       ClientManagerLimits::max_clients * 3>& to_stop) {
  // Thread 2 only — no mutex needed for client array iteration
  for (size_t i = 0; i < ClientManagerLimits::max_clients; ++i) {
    auto& client = clients[i];
    if (!client || !client->isConnected()) continue;

    int fd = client->getFd();

    if (FD_ISSET(fd, &exceptfds)) {
      EBUS_LOG_ERROR("[ClientManager] Exception on client fd=" +
                     std::to_string(fd));
      to_stop.push_back(client);
      client.reset();
      continue;
    }

    if (FD_ISSET(fd, &readfds)) {
      handleSocketInput(fd, client, to_stop);
    }

    if (client && FD_ISSET(fd, &writefds)) {
      handleSocketOutput(fd, client, to_stop);
    }
  }
}

void ClientManager::handleSocketInput(
    int fd, std::shared_ptr<AbstractClient>& client,
    ebus::StaticVector<std::shared_ptr<AbstractClient>,
                       ClientManagerLimits::max_clients * 3>& to_stop) {
  // Thread 2 only — no mutex needed for client array or socket ops
  uint8_t buffer[256];

  while (true) {
    ssize_t bytes_read =
        platform::recv(fd, buffer, sizeof(buffer), platform::Flags::dont_wait);

    if (bytes_read > 0) {
      client->handleIncomingStream(buffer, static_cast<size_t>(bytes_read));

      const bool start_requested = client->consumeStartRequested();
      const bool has_pending =
          start_requested && client->hasPendingIncomingData();
      bool is_active_sender = false;
      bool is_transmit_state = false;
      bool is_request_state = false;
      {
        platform::LockGuard<platform::Mutex> lock(mutex_);
        is_active_sender = (current_active_sender_ == client);
        is_transmit_state = (session_state_ == SessionState::transmit);
        is_request_state = (session_state_ == SessionState::request);
      }

      if (start_requested) {
        // Never pump an explicit START command as a continuation byte.
        // Force a fresh arbitration session if this client was already
        // in transmit/response (or sent START SYN).
        if (is_active_sender && (!has_pending || !is_request_state)) {
          stopActiveSession(false);
        }
        if (has_pending) {
          tryStartSessionForClient(client);
        }
      } else if (is_active_sender && is_transmit_state) {
        trySendNextByte(client);
      } else {
        tryStartSessionForClient(client);
      }
    } else if (bytes_read == 0) {
      EBUS_LOG_INFO_F("[ClientManager] Client fd=%d closed connection", fd);
      to_stop.push_back(client);
      client.reset();
      break;
    } else {
      if (platform::isWouldBlock() || platform::isInterrupted()) {
        break;
      }
      EBUS_LOG_ERROR_F(
          "[ClientManager] recv() failed on client fd=%d, errno=%d", fd, errno);
      to_stop.push_back(client);
      client.reset();
      break;
    }
  }
}

void ClientManager::handleSocketOutput(
    int fd, std::shared_ptr<AbstractClient>& client,
    ebus::StaticVector<std::shared_ptr<AbstractClient>,
                       ClientManagerLimits::max_clients * 3>& to_stop) {
  (void)fd;
  // Thread 2 only — no mutex needed
  // flushOutgoingData acquires io_mutex_ internally (shared with Thread 1)
  if (!client->flushOutgoingData()) {
    to_stop.push_back(client);
    client.reset();
  }
}

void ClientManager::clientIoLoop() {
  fd_set readfds, writefds, exceptfds;

  while (running_.load()) {
    // Loop cadence diagnostic (rate across double dumps distinguishes
    // timeout-driven idling from wakeup spinning). Same per-iteration
    // monitor cost as the max-queue reset below.
    if (bus_monitor_) {
      bus_monitor_->updateClientManager([](auto& m) { m.loop_iterations++; });
    }
    // Phase 1: Prepare file descriptor sets for this iteration
    int max_fd = prepareFileDescriptors(readfds, writefds, exceptfds);

    if (max_fd == -1) {
      platform::sleepMilli(ClientManagerLimits::wake_interval_ms);
      continue;
    }

    // Phase 2: short timeout while serving (session timing needs it),
    // relaxed when idle (session timeouts can only exist with consumers).
    bool consumers = false;
    {
      platform::LockGuard<platform::Mutex> lock(mutex_);
      consumers = hasConsumersLocked();
    }
    struct timeval tv = consumers ? timeval{0, 10000} : timeval{0, 100000};

    // Phase 3: Block on socket events
    int activity = select(max_fd + 1, &readfds, &writefds, &exceptfds, &tv);

    if (!running_.load()) break;

    if (activity < 0) {
      if (errno == EINTR) continue;
      if (errno == EBADF) {
        EBUS_LOG_ERROR(
            "[ClientManager] select() EBADF: a socket fd became invalid, "
            "cleaning up clients");
        removeDisconnectedClients();
        continue;
      }
      EBUS_LOG_ERROR_F("[ClientManager] select() failed: %s", strerror(errno));
      break;
    }

    // Phase 3.5: On timeout, check for session timeout, disconnected clients,
    // and bus availability for pending sessions
    if (activity == 0) {
      checkSessionTimeout();
      handleActiveSenderDisconnected();
      removeDisconnectedClients();
      // Check if we have a session in request state waiting for bus
      // availability This is a fallback for when no bus events are coming in
      {
        platform::UniqueLock<platform::Mutex> lock(mutex_);
        if (session_state_ == SessionState::request && current_active_sender_) {
          lock.unlock();
          handleBusAvailableForSession();
        }
      }
      continue;
    }

    // Phase 4: Drain wakeup signal if triggered
    drainWakeupSignal(readfds);

    // Phase 4.5: Process pending bus events from the queue (decoupled from
    // hot path)
    {
      BusEventInfo bus_info;
      while (bus_queue_.tryPop(bus_info)) {
        processBusEventInfo(bus_info);
        ebus::updateMaxAtomic(max_bus_queue_, bus_queue_.size());
      }
    }

    // Periodically reset interval-based max queue size
    if (bus_monitor_) {
      bus_monitor_->resetMaxClientManagerBusQueueSize(bus_queue_.size());
    }

    // Phase 5: Accept pending new connections
    acceptNewConnections(readfds);

    // Phase 6: Process client read/write activity
    handleClientIO(readfds, writefds, exceptfds);

    // Phase 7: Cleanup disconnected clients (also on activity)
    removeDisconnectedClients();
  }
}

void ClientManager::signalClientIoThread() { wakeup_signal_.signal(); }

}  // namespace ebus::detail
