/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "ebus/detail/telegram_transaction.hpp"

#include <algorithm>
#include <cstring>
#include <lessjson/json_writer.hpp>

#include "ebus/utils.hpp"

namespace ebus::detail {
namespace {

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

void writeTransaction(lessjson::JsonWriter& writer, uint32_t session_id,
                      uint64_t timestamp, bool is_error, uint8_t attempts,
                      TelegramType telegram_type, ProtocolError protocol_error,
                      RequestResult result, ByteView master, ByteView slave) {
  auto scope = writer.objectScope();
  writer.writeField("session_id", session_id);
  writer.writeField("status", statusToString(is_error, protocol_error));
  writer.writeField("telegram_type", ebus::toString(telegram_type));
  writer.writeField("attempts", static_cast<uint32_t>(attempts));
  if (!master.empty()) writer.writeFieldHex("master_hex", master);
  if (telegram_type == TelegramType::master_slave && !slave.empty()) {
    writer.writeFieldHex("slave_hex", slave);
  }
  if (is_error) {
    writer.writeField("protocol_error", ebus::toString(protocol_error));
    writer.writeField("result", ebus::toString(result));
  } else {
    writer.writeField("protocol_error", nullptr);
    writer.writeField("result", nullptr);
  }
  writer.writeField("timestamp", timestamp);
}

}  // namespace

void copyTelegramTransaction(TelegramTransaction& transaction,
                             const ProtocolInfo& info) noexcept {
  transaction.session_id = info.session_id;
  transaction.timestamp = info.timestamp;
  transaction.is_error = info.is_error;
  transaction.attempts = info.attempts;
  transaction.telegram_type = info.telegram_type;
  transaction.protocol_error = info.protocol_error;
  transaction.result = info.result;
  transaction.master_size =
      std::min(info.master_view.size(), transaction.master.size());
  transaction.slave_size =
      std::min(info.slave_view.size(), transaction.slave.size());
  if (transaction.master_size > 0) {
    std::memcpy(transaction.master.data(), info.master_view.data(),
                transaction.master_size);
  }
  if (transaction.slave_size > 0) {
    std::memcpy(transaction.slave.data(), info.slave_view.data(),
                transaction.slave_size);
  }
}

void writeTelegramFailure(lessjson::JsonWriter& writer,
                          std::string_view reason) {
  auto scope = writer.objectScope();
  writer.writeField("status", "failed");
  writer.writeField("error", reason);
}

void writeTelegramTransaction(lessjson::JsonWriter& writer,
                              const ProtocolInfo& info) {
  writeTransaction(writer, info.session_id, info.timestamp, info.is_error,
                   info.attempts, info.telegram_type, info.protocol_error,
                   info.result, info.master_view, info.slave_view);
}

void writeTelegramTransaction(lessjson::JsonWriter& writer,
                              const TelegramTransaction& transaction) {
  const size_t master_size =
      std::min(transaction.master_size, transaction.master.size());
  const size_t slave_size =
      std::min(transaction.slave_size, transaction.slave.size());
  writeTransaction(writer, transaction.session_id, transaction.timestamp,
                   transaction.is_error, transaction.attempts,
                   transaction.telegram_type, transaction.protocol_error,
                   transaction.result,
                   ByteView(transaction.master.data(), master_size),
                   ByteView(transaction.slave.data(), slave_size));
}

}  // namespace ebus::detail
