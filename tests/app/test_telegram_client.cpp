/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <catch2/catch_all.hpp>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ebus/controller.hpp>
#include <ebus/types.hpp>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "app/telegram_client.hpp"
#include "ebus/detail/telegram_request.hpp"
#include "ebus/utils.hpp"
#include "platform/simulation/bus_simulator.hpp"
#include "platform/socket.hpp"
#include "platform/system.hpp"
#include "test_helpers.hpp"

using namespace ebus::detail;

namespace {

// Read a newline-terminated line from a non-blocking socket.
bool readLine(int fd, std::string& out, int timeout_ms = 5000) {
  out.clear();
  auto start = ebus::Clock::now();
  while (ebus::Clock::now() - start < std::chrono::milliseconds(timeout_ms)) {
    char b;
    ssize_t n = platform::recv(fd, &b, 1, platform::Flags::dont_wait);
    if (n > 0) {
      out.push_back(b);
      if (b == '\n') return true;
    } else if (n == 0) {
      return false;  // closed
    }
    platform::sleepMilli(1);
  }
  return false;
}

void configureTelegramNetwork(ebus::EbusConfig& config, uint16_t port) {
  config.runtime.network.enable_server = true;
  config.runtime.network.enable_telegram_server = true;
  config.runtime.network.port_regular = port - 3;
  config.runtime.network.port_readonly = port - 2;
  config.runtime.network.port_enhanced = port - 1;
  config.runtime.network.port_telegram = port;
  config.runtime.network.session_timeout_ms = 5000;
}

int connectClient(uint16_t port) {
  int client_fd = socket(AF_INET, SOCK_STREAM, 0);
  if (client_fd < 0) return -1;
  platform::setNonBlocking(client_fd);

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(port);
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

  const int result = connect(client_fd, reinterpret_cast<sockaddr*>(&address),
                             sizeof(address));
  if (result < 0 && errno != EINPROGRESS) {
    close(client_fd);
    return -1;
  }

  fd_set write_fds;
  FD_ZERO(&write_fds);
  FD_SET(client_fd, &write_fds);
  timeval timeout{};
  timeout.tv_sec = 2;
  if (select(client_fd + 1, nullptr, &write_fds, nullptr, &timeout) <= 0) {
    close(client_fd);
    return -1;
  }

  int socket_error = 0;
  socklen_t error_size = sizeof(socket_error);
  if (getsockopt(client_fd, SOL_SOCKET, SO_ERROR, &socket_error, &error_size) <
          0 ||
      socket_error != 0) {
    close(client_fd);
    return -1;
  }
  return client_fd;
}

bool sendAll(int fd, std::string_view data) {
  size_t sent = 0;
  const auto deadline = ebus::Clock::now() + std::chrono::seconds(2);
  while (sent < data.size() && ebus::Clock::now() < deadline) {
    const ssize_t count =
        send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
    if (count > 0) {
      sent += static_cast<size_t>(count);
    } else if (count < 0 &&
               (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
      platform::sleepMilli(1);
    } else {
      return false;
    }
  }
  return sent == data.size();
}

bool waitForPeerClose(int fd, int timeout_ms) {
  const auto deadline =
      ebus::Clock::now() + std::chrono::milliseconds(timeout_ms);
  char buffer[128];
  while (ebus::Clock::now() < deadline) {
    const ssize_t count =
        platform::recv(fd, buffer, sizeof(buffer), platform::Flags::dont_wait);
    if (count == 0) return true;
    if (count > 0) return false;
    if (!platform::isWouldBlock() && !platform::isInterrupted()) return false;
    platform::sleepMilli(1);
  }
  return false;
}

uint32_t sessionId(std::string_view json) {
  constexpr std::string_view key = "\"session_id\":";
  const size_t key_pos = json.find(key);
  if (key_pos == std::string_view::npos) return 0;
  const char* begin = json.data() + key_pos + key.size();
  char* end = nullptr;
  const unsigned long value = std::strtoul(begin, &end, 10);
  return end == begin ? 0 : static_cast<uint32_t>(value);
}

size_t schedulerQueueSize(ebus::Controller& controller) {
  size_t size = 0;
  controller.fetchStatus([&](const ebus::SystemResources& status) {
    for (const auto& queue : status.queues) {
      if (std::string_view(queue.name) == "scheduler") size = queue.size;
    }
  });
  return size;
}

}  // namespace

TEST_CASE("TelegramClient: hex line parsing",
          "[app][telegram_client][framing]") {
  // Valid: ZZ PB SB NN [Data]
  uint8_t payload[SequenceLimits::max_telegram_bytes]{};
  size_t payload_size = 0;
  REQUIRE(TelegramClient::parseHexLine("fe070400", payload, sizeof(payload),
                                       payload_size));
  REQUIRE(payload_size == 4);
  REQUIRE(payload[0] == 0xfe);
  REQUIRE(payload[1] == 0x07);
  REQUIRE(payload[2] == 0x04);
  REQUIRE(payload[3] == 0x00);

  // With data bytes
  REQUIRE(TelegramClient::parseHexLine("150704020102", payload, sizeof(payload),
                                       payload_size));
  REQUIRE(payload_size == 6);
  REQUIRE(payload[0] == 0x15);
  REQUIRE(payload[1] == 0x07);
  REQUIRE(payload[2] == 0x04);
  REQUIRE(payload[3] == 0x02);
  REQUIRE(payload[4] == 0x01);
  REQUIRE(payload[5] == 0x02);

  // Spaces between bytes
  REQUIRE(TelegramClient::parseHexLine("fe 07 04 00", payload, sizeof(payload),
                                       payload_size));
  REQUIRE(payload_size == 4);

  // Invalid: odd number of hex digits
  REQUIRE_FALSE(TelegramClient::parseHexLine("fe070", payload, sizeof(payload),
                                             payload_size));
  REQUIRE_FALSE(TelegramClient::parseHexLine("fe0g", payload, sizeof(payload),
                                             payload_size));
  REQUIRE_FALSE(
      TelegramClient::parseHexLine("", payload, sizeof(payload), payload_size));
}

TEST_CASE("TelegramClient: broadcast send and response",
          "[app][telegram_client]") {
  ebus::EbusConfig config;
  config.runtime.address = 0x10;  // master
  config.runtime.bus.syn_gen = true;
  config.runtime.lock_counter = 0;
  config.runtime.device.scan_on_startup = false;
  configureTelegramNetwork(config, 3436);

  ebus::Controller controller(config);
  REQUIRE(controller.isConfigured());
  std::atomic<uint32_t> protocol_callback_count{0};
  std::atomic<uint32_t> last_callback_session{0};
  controller.setProtocolCallback([&](const ebus::ProtocolInfo& info) {
    if (info.session_id != 0) {
      last_callback_session.store(info.session_id);
      protocol_callback_count.fetch_add(1);
    }
  });

  REQUIRE(controller.start());
  REQUIRE((waitCondition([&] { return controller.isRunning(); }, 1000)));

  // Give the IO loop thread time to reach select().
  platform::sleepMilli(100);

  // Connect client to TelegramClient TCP listener.
  int client_fd = socket(AF_INET, SOCK_STREAM, 0);
  REQUIRE(client_fd >= 0);
  platform::setNonBlocking(client_fd);

  struct sockaddr_in addr;
  addr.sin_family = AF_INET;
  addr.sin_port = htons(3436);
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

  int rc = connect(client_fd, reinterpret_cast<struct sockaddr*>(&addr),
                   sizeof(addr));
  REQUIRE((rc == 0 || errno == EINPROGRESS));

  // Wait for connection to complete (non-blocking connect).
  {
    fd_set wfds;
    FD_ZERO(&wfds);
    FD_SET(client_fd, &wfds);
    struct timeval tv;
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    rc = select(client_fd + 1, nullptr, &wfds, nullptr, &tv);
    REQUIRE(rc > 0);
  }

  // Send broadcast telegram: ZZ=0xfe PB=0x07 SB=0x04 NN=0x00
  const char* hex = "fe070400\r\nfe070400\n";
  ssize_t sent = send(client_fd, hex, strlen(hex), MSG_NOSIGNAL);
  REQUIRE(sent == static_cast<ssize_t>(strlen(hex)));

  // Read JSON response line.
  std::string response;
  REQUIRE(readLine(client_fd, response, 5000));
  std::string second_response;
  REQUIRE(readLine(client_fd, second_response, 5000));
  const uint32_t first_session = sessionId(response);
  const uint32_t second_session = sessionId(second_response);
  REQUIRE(first_session != 0);
  REQUIRE(second_session != 0);
  REQUIRE(first_session != second_session);
  REQUIRE(response.find("\"status\":\"ACK\"") != std::string::npos);
  REQUIRE(response.find("\"telegram_type\":\"broadcast\"") !=
          std::string::npos);
  REQUIRE(second_response.find("\"status\":\"ACK\"") != std::string::npos);
  REQUIRE(protocol_callback_count.load() >= 2);
  REQUIRE(last_callback_session.load() == second_session);

  close(client_fd);
  controller.stop();
}

TEST_CASE("TelegramClient: master-slave with slave response",
          "[app][telegram_client]") {
  ebus::EbusConfig config;
  config.runtime.address = 0x10;
  config.runtime.bus.syn_gen = true;
  config.runtime.lock_counter = 0;
  config.runtime.device.scan_on_startup = false;
  configureTelegramNetwork(config, 3536);

  ebus::Controller controller(config);
  REQUIRE(controller.isConfigured());

  REQUIRE(controller.start());
  REQUIRE((waitCondition([&] { return controller.isRunning(); }, 1000)));

  auto& vbus = controller.getVirtualBus();
  // Slave 0x15 responds to master 0x10 command 07 04 with NN=02 data 01 02
  vbus.addSlaveReaction(0x10, "15070400", "020102");

  int client_fd = socket(AF_INET, SOCK_STREAM, 0);
  REQUIRE(client_fd >= 0);
  platform::setNonBlocking(client_fd);

  struct sockaddr_in addr;
  addr.sin_family = AF_INET;
  addr.sin_port = htons(3536);
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

  int rc = connect(client_fd, reinterpret_cast<struct sockaddr*>(&addr),
                   sizeof(addr));
  REQUIRE((rc == 0 || errno == EINPROGRESS));
  {
    fd_set wfds;
    FD_ZERO(&wfds);
    FD_SET(client_fd, &wfds);
    struct timeval tv;
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    rc = select(client_fd + 1, nullptr, &wfds, nullptr, &tv);
    REQUIRE(rc > 0);
  }

  // Send master-slave: ZZ=0x15 PB=0x07 SB=0x04 NN=0x00
  const char* hex = "15070400\n";
  ssize_t sent = send(client_fd, hex, strlen(hex), MSG_NOSIGNAL);
  REQUIRE(sent == static_cast<ssize_t>(strlen(hex)));

  std::string response;
  REQUIRE(readLine(client_fd, response, 5000));

  REQUIRE(response.find("\"session_id\"") != std::string::npos);
  REQUIRE(response.find("\"status\":\"ACK\"") != std::string::npos);
  REQUIRE(response.find("\"telegram_type\":\"master_slave\"") !=
          std::string::npos);
  REQUIRE(response.find("\"slave_hex\":\"020102\"") != std::string::npos);

  close(client_fd);
  controller.stop();
}

TEST_CASE("TelegramClient: invalid input rejected without bus access",
          "[app][telegram_client][validation]") {
  ebus::EbusConfig config;
  config.runtime.address = 0x10;
  config.runtime.bus.syn_gen = true;
  config.runtime.lock_counter = 0;
  configureTelegramNetwork(config, 3636);

  ebus::Controller controller(config);
  REQUIRE(controller.start());
  REQUIRE((waitCondition([&] { return controller.isRunning(); }, 1000)));

  int client_fd = socket(AF_INET, SOCK_STREAM, 0);
  REQUIRE(client_fd >= 0);
  platform::setNonBlocking(client_fd);

  struct sockaddr_in addr;
  addr.sin_family = AF_INET;
  addr.sin_port = htons(3636);
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

  int rc = connect(client_fd, reinterpret_cast<struct sockaddr*>(&addr),
                   sizeof(addr));
  REQUIRE((rc == 0 || errno == EINPROGRESS));
  {
    fd_set wfds;
    FD_ZERO(&wfds);
    FD_SET(client_fd, &wfds);
    struct timeval tv;
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    rc = select(client_fd + 1, nullptr, &wfds, nullptr, &tv);
    REQUIRE(rc > 0);
  }

  const std::vector<std::pair<std::string, std::string>> invalid_inputs = {
      {"zz07\n", "invalid_hex"},         {"fe07\n", "telegram_too_short"},
      {"aa070400\n", "invalid_target"},  {"feaa0400\n", "invalid_command_byte"},
      {"fe070401\n", "length_mismatch"}, {"fe070411\n", "data_too_long"},
  };
  for (const auto& test_case : invalid_inputs) {
    INFO(test_case.second);
    REQUIRE(sendAll(client_fd, test_case.first));
    std::string response;
    REQUIRE(readLine(client_fd, response, 2000));
    REQUIRE(response.find("\"error\":\"" + test_case.second + "\"") !=
            std::string::npos);
  }

  close(client_fd);

  // The client input buffer accepts at most 128 bytes before newline.
  client_fd = connectClient(3636);
  REQUIRE(client_fd >= 0);
  std::string overflow_line(129, '0');
  overflow_line.push_back('\n');
  REQUIRE(sendAll(client_fd, overflow_line));
  std::string response;
  REQUIRE(readLine(client_fd, response, 2000));
  REQUIRE(response.find("\"error\":\"line_too_long\"") != std::string::npos);
  REQUIRE(waitForPeerClose(client_fd, 1000));

  close(client_fd);
  controller.stop();
}

TEST_CASE("TelegramClient: responses stay correlated across clients",
          "[app][telegram_client][response]") {
  ebus::EbusConfig config;
  config.runtime.address = 0x10;
  config.runtime.bus.syn_gen = true;
  config.runtime.lock_counter = 0;
  config.runtime.device.scan_on_startup = false;
  configureTelegramNetwork(config, 3936);

  ebus::Controller controller(config);
  REQUIRE(controller.isConfigured());
  auto& vbus = controller.getVirtualBus();
  vbus.addSlaveReaction(0x10, "15070400", "020102");

  REQUIRE(controller.start());
  REQUIRE((waitCondition([&] { return controller.isRunning(); }, 1000)));

  int master_slave_client = connectClient(3936);
  int broadcast_client = connectClient(3936);
  REQUIRE(master_slave_client >= 0);
  REQUIRE(broadcast_client >= 0);
  REQUIRE(sendAll(master_slave_client, "15070400\n"));
  REQUIRE(sendAll(broadcast_client, "fe070400\n"));

  std::string master_slave_response;
  std::string broadcast_response;
  REQUIRE(readLine(master_slave_client, master_slave_response, 5000));
  REQUIRE(readLine(broadcast_client, broadcast_response, 5000));
  const uint32_t master_slave_session = sessionId(master_slave_response);
  const uint32_t broadcast_session = sessionId(broadcast_response);
  REQUIRE(master_slave_session != 0);
  REQUIRE(broadcast_session != 0);
  REQUIRE(master_slave_session != broadcast_session);
  REQUIRE(master_slave_response.find("\"master_hex\":\"1015070400\"") !=
          std::string::npos);
  REQUIRE(master_slave_response.find("\"slave_hex\":\"020102\"") !=
          std::string::npos);
  REQUIRE(broadcast_response.find("\"telegram_type\":\"broadcast\"") !=
          std::string::npos);
  REQUIRE(broadcast_response.find("\"slave_hex\"") == std::string::npos);

  close(master_slave_client);
  close(broadcast_client);
  controller.stop();
}

TEST_CASE("TelegramClient: rejects enqueue when scheduler queue is full",
          "[app][telegram_client][validation]") {
  ebus::EbusConfig config;
  config.runtime.address = 0x10;
  config.runtime.bus.syn_gen = false;
  config.runtime.lock_counter = 0;
  config.runtime.device.scan_on_startup = false;
  config.runtime.scheduler.max_attempts = 1;
  config.runtime.scheduler.fsm_timeout_ms = 5000;
  config.runtime.scheduler.total_timeout_ms = 10000;
  configureTelegramNetwork(config, 3836);

  ebus::Controller controller(config);
  REQUIRE(controller.isConfigured());
  REQUIRE(controller.start());
  REQUIRE((waitCondition([&] { return controller.isRunning(); }, 1000)));

  const uint8_t blocker[] = {0x15, 0x07, 0x04, 0x00};
  for (size_t i = 0; i < SchedulerLimits::max_items; ++i) {
    REQUIRE(controller.enqueue(1, ebus::ByteView(blocker, sizeof(blocker))) !=
            0);
  }
  REQUIRE((waitCondition(
      [&] {
        return schedulerQueueSize(controller) == SchedulerLimits::max_items;
      },
      1000)));

  int client_fd = connectClient(3836);
  REQUIRE(client_fd >= 0);
  REQUIRE(sendAll(client_fd, "fe070400\n"));
  std::string response;
  REQUIRE(readLine(client_fd, response, 2000));
  REQUIRE(response.find("\"status\":\"failed\"") != std::string::npos);
  REQUIRE(response.find("\"error\":\"queue_full\"") != std::string::npos);

  close(client_fd);
  controller.stop();
}

TEST_CASE("TelegramClient: expires only the unanswered client session",
          "[app][telegram_client][timeout]") {
  ebus::EbusConfig config;
  config.runtime.address = 0x10;
  config.runtime.bus.syn_gen = true;
  config.runtime.bus.watchdog_timeout_ms = 5000;
  config.runtime.lock_counter = 0;
  config.runtime.device.scan_on_startup = false;
  config.runtime.scheduler.max_attempts = 1;
  config.runtime.scheduler.fsm_timeout_ms = 5000;
  config.runtime.scheduler.total_timeout_ms = 10000;
  configureTelegramNetwork(config, 3736);
  config.runtime.network.session_timeout_ms = 100;

  ebus::Controller controller(config);
  REQUIRE(controller.isConfigured());
  REQUIRE(controller.start());
  REQUIRE((waitCondition([&] { return controller.isRunning(); }, 1000)));

  int expired_client = connectClient(3736);
  REQUIRE(expired_client >= 0);
  REQUIRE(sendAll(expired_client, "15070400\n"));
  // The expired request is reported as a JSON failure before the close so
  // the client can tell a dropped session from a dead server.
  std::string expiry;
  REQUIRE(readLine(expired_client, expiry, 1500));
  REQUIRE(expiry.find("\"status\":\"failed\"") != std::string::npos);
  REQUIRE(expiry.find("\"error\":\"session_timeout\"") != std::string::npos);
  REQUIRE(waitForPeerClose(expired_client, 1500));

  int healthy_client = connectClient(3736);
  REQUIRE(healthy_client >= 0);
  REQUIRE(sendAll(healthy_client, "zz\n"));
  std::string response;
  REQUIRE(readLine(healthy_client, response, 2000));
  REQUIRE(response.find("\"error\":\"invalid_hex\"") != std::string::npos);

  close(expired_client);
  close(healthy_client);
  controller.stop();
}

TEST_CASE("TelegramClient: rejects CRC-appended frames and NUL-embedded lines",
          "[app][telegram_client][validation]") {
  // Direct validateTelegramRequest coverage (F-4, F-5, F-10, F-14)
  REQUIRE(std::string_view(toString(TelegramRequestError::none)) == "none");
  REQUIRE(validateTelegramRequest(ebus::ByteView(nullptr, 5)) ==
          TelegramRequestError::invalid_telegram);

  const uint8_t valid_payload[] = {0xfe, 0x07, 0x04, 0x00};
  auto framed = ebus::frameMaster(
      0x10, ebus::ByteView(valid_payload, sizeof(valid_payload)));
  framed.reduce();
  const uint8_t crc_for_0x10 = framed[framed.size() - 1];
  const uint8_t with_crc[] = {0xfe, 0x07, 0x04, 0x00, crc_for_0x10};
  REQUIRE(validateTelegramRequest(ebus::ByteView(with_crc, sizeof(with_crc))) ==
          TelegramRequestError::length_mismatch);

  ebus::EbusConfig config;
  config.runtime.address = 0x10;
  config.runtime.bus.syn_gen = true;
  config.runtime.lock_counter = 0;
  config.runtime.device.scan_on_startup = false;
  configureTelegramNetwork(config, 4036);

  ebus::Controller controller(config);
  REQUIRE(controller.start());
  REQUIRE((waitCondition([&] { return controller.isRunning(); }, 1000)));

  int client_fd = connectClient(4036);
  REQUIRE(client_fd >= 0);

  // Trailing CRC byte (matching 0x10 CRC) must be rejected as length_mismatch.
  char crc_hex[16]{};
  std::snprintf(crc_hex, sizeof(crc_hex), "fe070400%02x\n", crc_for_0x10);
  REQUIRE(sendAll(client_fd, crc_hex));
  std::string response;
  REQUIRE(readLine(client_fd, response, 2000));
  REQUIRE(response.find("\"error\":\"length_mismatch\"") != std::string::npos);

  // Embedded NUL byte must not truncate line before hex decoding (F-15).
  const std::string nul_line("fe070400\0garbage\n", 17);
  REQUIRE(sendAll(client_fd, nul_line));
  REQUIRE(readLine(client_fd, response, 2000));
  REQUIRE(response.find("\"error\":\"invalid_hex\"") != std::string::npos);

  // 128-byte payload terminated by CRLF must succeed (F-15).
  std::string padded_line(120, ' ');
  padded_line += "fe070400\r\n";
  REQUIRE(padded_line.size() == 130);
  REQUIRE(sendAll(client_fd, padded_line));
  REQUIRE(readLine(client_fd, response, 5000));
  REQUIRE(response.find("\"status\":\"ACK\"") != std::string::npos);

  close(client_fd);
  controller.stop();
}

TEST_CASE("TelegramClient: keeps other pending sessions open on one expiry",
          "[app][telegram_client][timeout]") {
  ebus::EbusConfig config;
  config.runtime.address = 0x00;
  config.runtime.bus.syn_gen = true;
  config.runtime.bus.watchdog_timeout_ms = 1200;
  config.runtime.lock_counter = 0;
  config.runtime.device.scan_on_startup = false;
  config.runtime.scheduler.max_attempts = 1;
  config.runtime.scheduler.fsm_timeout_ms = 1500;
  config.runtime.scheduler.total_timeout_ms = 2500;
  configureTelegramNetwork(config, 4136);
  config.runtime.network.session_timeout_ms = 600;

  ebus::Controller controller(config);
  auto& vbus = controller.getVirtualBus();
  // Delay the slave response past the 600ms session timeout so the first
  // request expires (~600ms) while the bus is occupied (~805ms), then clears
  // for the second (~885ms < 1100ms expiry).
  vbus.addSlaveReaction(0x00, "15070400", "020102", 1, 700);

  REQUIRE(controller.start());
  REQUIRE((waitCondition([&] { return controller.isRunning(); }, 1000)));

  int client_fd = connectClient(4136);
  REQUIRE(client_fd >= 0);

  REQUIRE(sendAll(client_fd, "15070400\n"));
  platform::sleepMilli(500);
  REQUIRE(sendAll(client_fd, "fe070400\n"));

  // The connection must survive expiration of the first session: the
  // expiry is reported first, then the broadcast response for the second
  // session.
  std::string response;
  REQUIRE(readLine(client_fd, response, 5000));
  REQUIRE(response.find("\"status\":\"failed\"") != std::string::npos);
  REQUIRE(response.find("\"error\":\"session_timeout\"") != std::string::npos);
  REQUIRE(readLine(client_fd, response, 5000));
  REQUIRE(response.find("\"status\":\"ACK\"") != std::string::npos);
  REQUIRE(response.find("\"telegram_type\":\"broadcast\"") !=
          std::string::npos);

  close(client_fd);
  controller.stop();
}

TEST_CASE("TelegramClient: retries succeed without premature error response",
          "[app][telegram_client][retry]") {
  ebus::EbusConfig config;
  config.runtime.address = 0x10;
  config.runtime.bus.syn_gen = true;
  config.runtime.lock_counter = 0;
  config.runtime.device.scan_on_startup = false;
  config.runtime.scheduler.max_attempts = 3;
  config.runtime.scheduler.base_backoff_ms = 50;
  config.runtime.scheduler.fsm_timeout_ms = 1000;
  config.runtime.scheduler.total_timeout_ms = 5000;
  configureTelegramNetwork(config, 4236);

  ebus::Controller controller(config);
  auto& vbus = controller.getVirtualBus();
  // First attempt fails after 2 NAKs (initial + spec §7.4 repeat); retry
  // succeeds with slave payload.
  vbus.addNakReaction(0x10, "15070400", 2);
  vbus.addSlaveReaction(0x10, "15070400", "020102", 1);

  REQUIRE(controller.start());
  REQUIRE((waitCondition([&] { return controller.isRunning(); }, 1000)));

  int client_fd = connectClient(4236);
  REQUIRE(client_fd >= 0);
  REQUIRE(sendAll(client_fd, "15070400\n"));

  std::string response;
  REQUIRE(readLine(client_fd, response, 5000));
  REQUIRE(response.find("\"status\":\"ACK\"") != std::string::npos);
  REQUIRE(response.find("\"slave_hex\":\"020102\"") != std::string::npos);

  close(client_fd);
  controller.stop();
}

TEST_CASE("TelegramClient: delivers error response when LogLevel is none",
          "[app][telegram_client][logging]") {
  ebus::EbusConfig config;
  config.runtime.log_level = ebus::LogLevel::none;
  config.runtime.address = 0x10;
  config.runtime.bus.syn_gen = true;
  config.runtime.lock_counter = 0;
  config.runtime.device.scan_on_startup = false;
  config.runtime.scheduler.max_attempts = 1;
  config.runtime.scheduler.fsm_timeout_ms = 200;
  config.runtime.scheduler.total_timeout_ms = 1000;
  configureTelegramNetwork(config, 4336);

  ebus::Controller controller(config);
  REQUIRE(controller.start());
  REQUIRE((waitCondition([&] { return controller.isRunning(); }, 1000)));

  int client_fd = connectClient(4336);
  REQUIRE(client_fd >= 0);
  REQUIRE(sendAll(client_fd, "15070400\n"));

  std::string response;
  REQUIRE(readLine(client_fd, response, 5000));
  REQUIRE(response.find("\"session_id\"") != std::string::npos);
  REQUIRE(response.find("\"status\":\"bus_error\"") != std::string::npos);
  REQUIRE(response.find("\"protocol_error\":\"Active master ACK error\"") !=
          std::string::npos);

  close(client_fd);
  controller.stop();
}

TEST_CASE("TelegramClient: runtime timeout update, status, and pending cap",
          "[app][telegram_client][config]") {
  ebus::EbusConfig config;
  config.runtime.address = 0x10;
  config.runtime.bus.syn_gen = false;
  config.runtime.lock_counter = 0;
  config.runtime.device.scan_on_startup = false;
  config.runtime.scheduler.max_attempts = 1;
  config.runtime.scheduler.fsm_timeout_ms = 5000;
  config.runtime.scheduler.total_timeout_ms = 10000;
  configureTelegramNetwork(config, 4436);

  ebus::Controller controller(config);
  REQUIRE(controller.start());
  REQUIRE((waitCondition([&] { return controller.isRunning(); }, 1000)));

  // fetchStatus includes TelegramClient worker thread (F-18).
  bool has_telegram_thread = false;
  controller.fetchStatus([&](const ebus::SystemResources& status) {
    for (const auto& thread : status.threads) {
      if (std::string_view(thread.name) == "telegram_client") {
        has_telegram_thread = true;
      }
    }
  });
  REQUIRE(has_telegram_thread);

  // Per-client pending cap (4) prevents starving other clients (DC-1).
  int greedy_client = connectClient(4436);
  int other_client = connectClient(4436);
  REQUIRE(greedy_client >= 0);
  REQUIRE(other_client >= 0);

  for (int i = 0; i < 4; ++i) {
    REQUIRE(sendAll(greedy_client, "fe070400\n"));
  }
  REQUIRE(
      waitCondition([&] { return schedulerQueueSize(controller) == 4; }, 1000));
  REQUIRE(sendAll(greedy_client, "fe070400\n"));
  std::string response;
  REQUIRE(readLine(greedy_client, response, 2000));
  REQUIRE(response.find("\"error\":\"queue_full\"") != std::string::npos);

  REQUIRE(sendAll(other_client, "fe070400\n"));
  REQUIRE(
      waitCondition([&] { return schedulerQueueSize(controller) == 5; }, 1000));

  // Runtime setSessionTimeout propagates to TelegramClient (F-16).
  controller.setSessionTimeout(100);
  // Each pending request is reported as expired before its close.
  int reported = 0;
  while (readLine(greedy_client, response, 1500)) {
    REQUIRE(response.find("\"error\":\"session_timeout\"") !=
            std::string::npos);
    ++reported;
  }
  REQUIRE(reported > 0);
  REQUIRE(waitForPeerClose(greedy_client, 1500));
  REQUIRE(readLine(other_client, response, 1500));
  REQUIRE(response.find("\"error\":\"session_timeout\"") != std::string::npos);
  REQUIRE(waitForPeerClose(other_client, 1500));

  close(greedy_client);
  close(other_client);
  controller.stop();
}
