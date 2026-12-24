/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "ebus/callbacks.hpp"
#include "ebus/detail/protocol_limits.hpp"
#include "ebus/types.hpp"

namespace ebus::detail {

/**
 * Owned, bounded snapshot of a completed transaction. Byte views from
 * ProtocolInfo are copied into the arrays so queued results remain valid.
 */
struct TelegramTransaction {
  uint32_t session_id = 0;
  uint64_t timestamp = 0;
  bool is_error = false;
  uint8_t attempts = 0;
  TelegramType telegram_type = TelegramType::undefined;
  ProtocolError protocol_error = ProtocolError::none;
  RequestResult result = RequestResult::observe_data;
  std::array<uint8_t, SequenceLimits::max_telegram_bytes> master{};
  std::array<uint8_t, SequenceLimits::max_telegram_bytes> slave{};
  size_t master_size = 0;
  size_t slave_size = 0;
};

/** Copies transaction fields and bounded master/slave telegram data. */
void copyTelegramTransaction(TelegramTransaction& transaction,
                             const ProtocolInfo& info) noexcept;
void writeTelegramFailure(lessjson::JsonWriter& writer,
                          std::string_view reason);
void writeTelegramTransaction(lessjson::JsonWriter& writer,
                              const ProtocolInfo& info);
void writeTelegramTransaction(lessjson::JsonWriter& writer,
                              const TelegramTransaction& transaction);

}  // namespace ebus::detail
