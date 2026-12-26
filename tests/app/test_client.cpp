/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <sys/socket.h>
#include <unistd.h>

#include <catch2/catch_all.hpp>
#include <chrono>
#include <ebus/detail/protocol_limits.hpp>
#include <ebus/types.hpp>
#include <vector>

#include "app/client.hpp"
#include "app/enhanced_protocol.hpp"
#include "core/request.hpp"

using namespace ebus::detail;

TEST_CASE("ReadOnlyClient: capability checks", "[app][client][readonly]") {
  int sv[2];
  REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);

  Request req;
  ReadOnlyClient client(std::make_unique<platform::Socket>(sv[0]), &req,
                        ebus::RuntimeConfig{}.network.outbound_buffer_size);

  REQUIRE(!client.isWriteCapable());
  REQUIRE(!client.hasPendingIncomingData());

  close(sv[0]);
  close(sv[1]);
}

TEST_CASE("RegularClient forwards slave data and mismatched echoes",
          "[app][client][regular]") {
  int sv[2];
  REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  Request req;
  RegularClient client(std::make_unique<platform::Socket>(sv[0]), &req,
                       ebus::RuntimeConfig{}.network.outbound_buffer_size);
  const uint8_t sent = 0xd1;
  client.handleIncomingStream(&sent, 1);
  uint8_t popped = 0;
  REQUIRE(client.popPendingIncomingData(popped));
  REQUIRE(popped == sent);

  auto observe = [&](uint8_t byte, bool waiting) {
    return client.onBusByte(
        {byte, ebus::HandlerState::passive_receive_master,
         ebus::RequestState::observe, ebus::RequestResult::observe_data, 0,
         ebus::Clock::now()},
        waiting);
  };
  CHECK(observe(sent, true) == BridgeAction::bypass_wait);
  CHECK(observe(0x00, false) == BridgeAction::keep_active);
  CHECK(observe(0x0a, false) == BridgeAction::keep_active);
  CHECK(observe(sent, false) == BridgeAction::keep_active);
  CHECK(observe(0x55, true) == BridgeAction::stop_session);
  REQUIRE(client.flushOutgoingData());
  uint8_t received[5]{};
  REQUIRE(recv(sv[1], received, sizeof(received), MSG_WAITALL) ==
          sizeof(received));
  CHECK(std::vector<uint8_t>(received, received + 5) ==
        std::vector<uint8_t>{0xd1, 0x00, 0x0a, 0xd1, 0x55});
  close(sv[1]);
}

TEST_CASE("EnhancedClient: Protocol basics", "[app][client][enhanced]") {
  int sv[2];
  REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  Request req;
  EnhancedClient client(std::make_unique<platform::Socket>(sv[0]), &req,
                        ebus::RuntimeConfig{}.network.outbound_buffer_size);

  // Simple data byte (< 0x80)
  uint8_t data = 0x15;
  send(sv[1], &data, 1, 0);
  {
    uint8_t in_buf;
    ssize_t in_nr = recv(client.getFd(), &in_buf, 1, 0);
    REQUIRE(in_nr == 1);
    client.handleIncomingStream(&in_buf, 1);
    uint8_t data;
    REQUIRE(client.popPendingIncomingData(data));
    REQUIRE(data == 0x15);
  }

  // Enhanced escape sequence (CMD_SEND 0x01, value 0xaa)
  uint8_t escaped[2];
  ebus::detail::enhanced::Protocol::encode(0x01, 0xaa, escaped);
  send(sv[1], escaped, 2, 0);
  {
    uint8_t in_buf[2];
    ssize_t in_nr = recv(client.getFd(), in_buf, 2, 0);
    REQUIRE(in_nr == 2);
    client.handleIncomingStream(in_buf, 2);
    uint8_t data;
    REQUIRE(client.popPendingIncomingData(data));
    REQUIRE(data == 0xaa);
  }

  // CMD_INIT should cause return false and client to send RESP_RESETTED
  uint8_t init_cmd[2];
  ebus::detail::enhanced::Protocol::encode(0x00, 0x00, init_cmd);
  send(sv[1], init_cmd, 2, 0);
  {
    uint8_t in_buf[2];
    ssize_t in_nr = recv(client.getFd(), in_buf, 2, 0);
    REQUIRE(in_nr == 2);
    client.handleIncomingStream(in_buf, 2);
    REQUIRE(!client.hasPendingIncomingData());  // false
    REQUIRE(client.flushOutgoingData());
    uint8_t init_resp[2];
    ssize_t nr_resp = recv(sv[1], init_resp, 2, 0);
    REQUIRE(nr_resp == 2);
    REQUIRE(init_resp[0] == 0xc0);
    REQUIRE(init_resp[1] == 0x80);
  }

  close(sv[0]);
  close(sv[1]);
}

TEST_CASE("EnhancedClient: Encoded responses mapping",
          "[app][client][enhanced][responses]") {
  int sv[2];
  REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);

  Request req;
  req.setLockCounter(0);
  EnhancedClient client(std::make_unique<platform::Socket>(sv[0]), &req,
                        ebus::RuntimeConfig{}.network.outbound_buffer_size);

  // 1. Test: Arbitration Win
  if (req.busAvailable()) req.requestBus(0x33, true);
  req.busRequestCompleted();

  // Transparent Sniffer: Bridge client must see the SYN that opens the window
  req.run(ebus::Symbols::syn);
  client.onBusByte({ebus::Symbols::syn,
                    ebus::HandlerState::passive_receive_master, req.getState(),
                    req.getResult(), req.getLockCounter(), ebus::Clock::now()},
                   false);

  {
    REQUIRE(client.flushOutgoingData());
    uint8_t resp[2];
    ssize_t nr = recv(sv[1], resp, 2, 0);
    REQUIRE(nr == 2);
    REQUIRE(resp[0] == 0xc6);
    REQUIRE(resp[1] == 0xaa);
  }

  req.run(0x33);  // Move FSM to firstWon

  client.onBusByte(
      {0x33, ebus::HandlerState::passive_receive_master, req.getState(),
       req.getResult(), req.getLockCounter(), ebus::Clock::now()},
      false);

  {
    REQUIRE(client.flushOutgoingData());
    uint8_t resp[2];
    ssize_t nr = recv(sv[1], resp, 2, 0);
    REQUIRE(nr == 2);
    REQUIRE(resp[0] == 0xc8);
    REQUIRE(resp[1] == 0xb3);
  }

  // 2. Test: Short-form observation
  req.run(0x15);  // Move FSM to observeData
  client.onBusByte(
      {0x15, ebus::HandlerState::passive_receive_master, req.getState(),
       req.getResult(), req.getLockCounter(), ebus::Clock::now()},
      false);

  {
    REQUIRE(client.flushOutgoingData());
    uint8_t short_resp;
    ssize_t nr = recv(sv[1], &short_resp, 1, 0);
    REQUIRE(nr == 1);
    REQUIRE(short_resp == 0x15);
  }

  // 3. Test: Long-form observation (>= 0x80) should be encoded
  req.run(0xaa);  // Move FSM to observeSyn
  client.onBusByte(
      {0xaa, ebus::HandlerState::passive_receive_master, req.getState(),
       req.getResult(), req.getLockCounter(), ebus::Clock::now()},
      false);

  {
    REQUIRE(client.flushOutgoingData());
    uint8_t resp[2];
    ssize_t nr = recv(sv[1], resp, 2, 0);
    REQUIRE(nr == 2);
    REQUIRE(resp[0] == 0xc6);
    REQUIRE(resp[1] == 0xaa);
  }

  close(sv[0]);
  close(sv[1]);
}

TEST_CASE("EnhancedClient: Invalid protocol handling",
          "[app][client][enhanced][invalid]") {
  int sv[2];
  REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);

  Request req;
  EnhancedClient client(std::make_unique<platform::Socket>(sv[0]), &req,
                        ebus::RuntimeConfig{}.network.outbound_buffer_size);

  // Invalid first-byte prefix
  uint8_t invalid_b1_prefix[] = {0x80, 0xaa};
  send(sv[1], invalid_b1_prefix, 2, 0);
  {
    uint8_t in_buf[2];
    ssize_t in_nr = recv(client.getFd(), in_buf, 2, 0);
    REQUIRE(in_nr == 2);

    client.handleIncomingStream(in_buf, 2);
    REQUIRE(!client.hasPendingIncomingData());
    REQUIRE(!client.isConnected());
  }

  close(sv[0]);
  close(sv[1]);

  // Re-establish and test invalid second-byte prefix
  REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  EnhancedClient client2(std::make_unique<platform::Socket>(sv[0]), &req,
                         ebus::RuntimeConfig{}.network.outbound_buffer_size);

  uint8_t invalid_b2_prefix[] = {0xc6, 0x00};
  send(sv[1], invalid_b2_prefix, 2, 0);
  {
    uint8_t in_buf[2];
    ssize_t in_nr = recv(client2.getFd(), in_buf, 2, 0);
    REQUIRE(in_nr == 2);
    client2.handleIncomingStream(in_buf, 2);

    REQUIRE(!client2.hasPendingIncomingData());
    REQUIRE(!client2.isConnected());
  }

  close(sv[0]);
  close(sv[1]);
}

TEST_CASE("EnhancedClient: START drains stale queue",
          "[app][client][enhanced]") {
  int sv[2];
  REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  Request req;
  req.setLockCounter(0);
  req.reset();
  EnhancedClient client(std::make_unique<platform::Socket>(sv[0]), &req,
                        ebus::RuntimeConfig{}.network.outbound_buffer_size);

  uint8_t start_qq[2];
  ebus::detail::enhanced::Protocol::encode(
      static_cast<uint8_t>(ebus::detail::enhanced::Command::start), 0x31,
      start_qq);

  // Three superseded attempts (armed, defused/withdrawn, never consumed):
  // without draining, the transmit pump would serve these ghosts ahead
  // of the fresh QQ (live: 31 31 31 burst -> ebusd "wrong symbol").
  for (int i = 0; i < 3; ++i) client.handleIncomingStream(start_qq, 2);
  REQUIRE(client.hasPendingIncomingData());

  // A pending old intent is withdrawn by the fresh START ...
  REQUIRE(req.requestBus(0x31) == true);
  REQUIRE(req.busRequestPending() == true);
  client.handleIncomingStream(start_qq, 2);
  REQUIRE(req.busRequestPending() == false);

  // ... and only the fresh QQ remains: exactly one pop, then empty.
  uint8_t b = 0;
  REQUIRE(client.popPendingIncomingData(b));
  REQUIRE(b == 0x31);
  REQUIRE(!client.hasPendingIncomingData());
  CHECK(client.consumeStartRequested());
  CHECK_FALSE(client.consumeStartRequested());

  // START SYN clears queued bytes and requests a reset/stop.
  client.handleIncomingStream(start_qq, 2);
  REQUIRE(client.consumeStartRequested());
  REQUIRE(client.hasPendingIncomingData());
  uint8_t start_syn[2];
  ebus::detail::enhanced::Protocol::encode(
      static_cast<uint8_t>(ebus::detail::enhanced::Command::start),
      ebus::Symbols::syn, start_syn);
  client.handleIncomingStream(start_syn, 2);
  CHECK(client.consumeStartRequested());
  CHECK_FALSE(client.hasPendingIncomingData());

  close(sv[0]);
  close(sv[1]);
}

TEST_CASE("EnhancedClient respects waiting_for_echo on observe_data",
          "[app][client][enhanced]") {
  int sv[2];
  REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  Request req;
  EnhancedClient client(std::make_unique<platform::Socket>(sv[0]), &req,
                        ebus::RuntimeConfig{}.network.outbound_buffer_size);

  const uint8_t sent = 0x31;
  client.handleIncomingStream(&sent, 1);
  uint8_t popped = 0;
  REQUIRE(client.popPendingIncomingData(popped));
  REQUIRE(popped == sent);

  auto observe = [&](uint8_t byte, bool waiting) {
    return client.onBusByte(
        {byte, ebus::HandlerState::passive_receive_master,
         ebus::RequestState::observe, ebus::RequestResult::observe_data, 0,
         ebus::Clock::now()},
        waiting);
  };

  CHECK(observe(sent, false) == BridgeAction::keep_active);
  CHECK(observe(0x15, true) == BridgeAction::keep_active);
  CHECK(observe(sent, true) == BridgeAction::bypass_wait);

  close(sv[0]);
  close(sv[1]);
}
