/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "ebus/types.hpp"

namespace ebus::detail {

inline constexpr size_t max_telegram_request_hex_chars = 128;

enum class TelegramRequestError : uint8_t {
  none,
  invalid_hex,
  line_too_long,
  telegram_too_short,
  invalid_target,
  data_too_long,
  invalid_command_byte,
  length_mismatch,
  invalid_telegram
};

TelegramRequestError parseTelegramRequestHex(std::string_view hex,
                                             uint8_t* payload, size_t capacity,
                                             size_t& payload_size) noexcept;
TelegramRequestError validateTelegramRequest(ByteView payload) noexcept;
const char* toString(TelegramRequestError error) noexcept;

}  // namespace ebus::detail
