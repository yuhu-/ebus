/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <cstdint>
#include <ebus/callbacks.hpp>
#include <ebus/config.hpp>
#include <ebus/detail/protocol_limits.hpp>
#include <ebus/status.hpp>
#include <ebus/types.hpp>
#include <memory>
#include <string>
#include <vector>

#include "app/enhanced_protocol.hpp"
#include "core/request.hpp"
#include "platform/mutex.hpp"
#include "platform/queue.hpp"
#include "platform/socket.hpp"

namespace ebus::detail {

class Request;

enum class BridgeAction {
  keep_active,   // Sniffing or heartbeat: stay in current wait state
  stop_session,  // Error or collision: drop client
  bypass_wait    // Wait phase complete (echo OK or arbitration won):
                 // move to transmit state for the next byte
};

/**
 * Abstract base for WiFi/Network clients (e.g. enhanced-protocol bridges).
 */
class AbstractClient {
 public:
  // Lifecycle
  AbstractClient(std::unique_ptr<platform::Socket> socket, Request* request,
                 bool write_capable, size_t max_buffer);
  virtual ~AbstractClient();
  void stop();

  // Special Members & Operators
  AbstractClient(const AbstractClient&) = delete;
  AbstractClient& operator=(const AbstractClient&) = delete;

  // Configuration
  int getFd() const { return socket_->getFd(); }
  bool isWriteCapable() const { return write_capable_; }

  // Working Methods
  virtual void onSessionStart(uint32_t session_id) { (void)session_id; }
  virtual void handleIncomingStream(const uint8_t* data, size_t len) = 0;
  virtual bool hasPendingIncomingData() const = 0;
  virtual bool popPendingIncomingData(uint8_t& out) = 0;
  // Non-destructive read of the oldest queued byte (pop+stash internally):
  // lets the manager arm the arbitration intent for a byte before
  // consuming it, so a refused arm never loses data. The next pop
  // returns the peeked byte first, preserving order.
  virtual bool peekPendingIncomingData(uint8_t& out) = 0;
  // Drops a peeked-but-unconsumed byte (session died before firing it;
  // a stale stash would otherwise corrupt the next session on this
  // client with a dead request's QQ).
  virtual void discardPeekedByte() = 0;
  // Returns true (and clears the flag) if the latest incoming stream bytes
  // included an explicit arbitration start/reset command that must not be
  // pumped as a continuation byte.
  virtual bool consumeStartRequested() { return false; }

  // Logic to determine if the client wants to continue sending after a byte
  virtual BridgeAction onBusByte(const BusEventInfo& info,
                                 bool waiting_for_echo) = 0;
  virtual void enqueueOutgoingData(ByteView data) = 0;
  bool hasPendingOutgoingData() const { return count_ > 0; }
  bool flushOutgoingData();

  // Status/Telemetry
  bool isConnected() const;
  virtual ClientStatus getClientStatus() const = 0;

  // ONE-SHOT SYN filter control
  // inline void armSynFilter() { filter_next_syn_ = true; }

 protected:
  std::unique_ptr<platform::Socket> socket_;
  Request* request_;
  bool write_capable_;
  size_t max_buffer_size_;
  std::unique_ptr<uint8_t[]> outbound_buffer_;  // Fixed-size circular storage
  size_t head_ = 0;                             // Index of the oldest byte
  size_t count_ = 0;                  // Current number of bytes stored
  mutable platform::Mutex io_mutex_;  // Protects outbound_buffer_
  bool filter_next_syn_ = false;      // ONE-SHOT: Filter next SYN (0xAA) only

  bool flushLocked();  // Internal flush logic; returns false if connection lost
};

/**
 * ReadOnly Client: Only reads from the bus, never writes back. Ideal for
 * monitoring or logging applications that don't need to interact with the bus.
 */
class ReadOnlyClient : public AbstractClient {
 public:
  // Lifecycle
  ReadOnlyClient(std::unique_ptr<platform::Socket> socket, Request* request,
                 size_t max_buffer);

  // Working Methods
  void handleIncomingStream(const uint8_t* data, size_t len) override;
  bool hasPendingIncomingData() const override;
  bool popPendingIncomingData(uint8_t& out) override;
  bool peekPendingIncomingData(uint8_t& out) override {
    (void)out;
    return false;  // Never called for read-only clients
  }
  void discardPeekedByte() override {}

  BridgeAction onBusByte(const BusEventInfo& info,
                         bool waiting_for_echo) override;
  void enqueueOutgoingData(ByteView data) override;

  // Status/Telemetry
  ClientStatus getClientStatus() const override;
};

/**
 * Regular Client: A simple byte-for-byte bridge. No special protocol, just
 * forwards bytes between the bus and the client.
 */
class RegularClient : public AbstractClient {
 public:
  // Lifecycle
  RegularClient(std::unique_ptr<platform::Socket> socket, Request* request,
                size_t max_buffer);

  // Working Methods
  void handleIncomingStream(const uint8_t* data, size_t len) override;
  bool hasPendingIncomingData() const override;
  bool popPendingIncomingData(uint8_t& out) override;
  bool peekPendingIncomingData(uint8_t& out) override;
  void discardPeekedByte() override;

  BridgeAction onBusByte(const BusEventInfo& info,
                         bool waiting_for_echo) override;
  void enqueueOutgoingData(ByteView data) override;

  // Status/Telemetry
  ClientStatus getClientStatus() const override;

 private:
  platform::Queue<uint8_t> inbound_buffer_;
  uint8_t last_sent_byte_ = 0;  // last sent inbound byte on the bus
  // Peek stash: pop+hold for non-destructive reads, guarded by io_mutex_
  // like the queue itself.
  bool peeked_valid_ = false;
  uint8_t peeked_byte_ = 0;
};

/**
 * Enhanced Client: Implements the ebusd binary protocol.
 * Supports 2-byte escaped commands and encoded response status.
 */
class EnhancedClient : public AbstractClient {
 public:
  // Lifecycle
  EnhancedClient(std::unique_ptr<platform::Socket> socket, Request* request,
                 size_t max_buffer);
  void onSessionStart(uint32_t session_id) override;

  // Working Methods
  void handleIncomingStream(const uint8_t* data, size_t len) override;
  bool hasPendingIncomingData() const override;
  bool popPendingIncomingData(uint8_t& out) override;
  bool peekPendingIncomingData(uint8_t& out) override;
  void discardPeekedByte() override;
  bool consumeStartRequested() override;

  BridgeAction onBusByte(const BusEventInfo& info,
                         bool waiting_for_echo) override;
  void enqueueOutgoingData(ByteView data) override;

  // Status/Telemetry
  ClientStatus getClientStatus() const override;

 private:
  // The Enhanced protocol accumulation buffer (max 2 bytes for escaped
  // sequences)
  uint8_t incoming_buf_[detail::EnhancedProtocolLimits::max_sequence_len];
  size_t incoming_len_ = 0;

  platform::Queue<uint8_t> inbound_buffer_;
  uint8_t last_sent_byte_ = 0;  // last sent inbound byte on the bus
  // Peek stash: pop+hold for non-destructive reads, guarded by io_mutex_
  // like the queue itself.
  bool peeked_valid_ = false;
  uint8_t peeked_byte_ = 0;
  bool start_requested_ = false;

  void createEnhancedResponse(enhanced::Response res, uint8_t val);
};

std::unique_ptr<AbstractClient> createClient(
    std::unique_ptr<platform::Socket> socket, Request* req, ClientType type,
    size_t max_buffer);

}  // namespace ebus::detail