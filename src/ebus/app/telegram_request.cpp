/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "ebus/detail/telegram_request.hpp"

#include "core/telegram.hpp"
#include "ebus/address.hpp"
#include "ebus/detail/protocol_limits.hpp"
#include "ebus/utils.hpp"

namespace ebus::detail {

TelegramRequestError parseTelegramRequestHex(std::string_view hex,
                                             uint8_t* payload, size_t capacity,
                                             size_t& payload_size) noexcept {
  const HexDecodeResult decode_result =
      ebus::decodeHex(hex, payload, capacity, payload_size,
                      TelegramRequestLimits::max_hex_chars);
  switch (decode_result) {
    case HexDecodeResult::success:
      break;
    case HexDecodeResult::input_too_long:
    case HexDecodeResult::output_too_small:
      return TelegramRequestError::line_too_long;
    case HexDecodeResult::invalid_hex:
      return TelegramRequestError::invalid_hex;
  }

  return validateTelegramRequest(ByteView(payload, payload_size));
}

TelegramRequestError validateTelegramRequest(ByteView payload) noexcept {
  if (payload.data() == nullptr && payload.size() > 0) {
    return TelegramRequestError::invalid_telegram;
  }
  if (payload.size() < 4) return TelegramRequestError::telegram_too_short;

  if (payload[3] > SequenceLimits::max_data_bytes) {
    return TelegramRequestError::data_too_long;
  }
  if (payload.size() != 4 + static_cast<size_t>(payload[3])) {
    return TelegramRequestError::length_mismatch;
  }

  TelegramImpl<SequenceLimits::model_capacity> telegram;
  // The request omits the source address; use a valid address only for parsing.
  telegram.createMaster(0x10, payload);

  switch (telegram.getMasterState()) {
    case SequenceState::seq_ok:
      return TelegramRequestError::none;
    case SequenceState::err_target_address:
      return TelegramRequestError::invalid_target;
    case SequenceState::err_data_byte:
      if (payload[1] == Symbols::syn || payload[1] == Symbols::ext ||
          payload[2] == Symbols::syn || payload[2] == Symbols::ext) {
        return TelegramRequestError::invalid_command_byte;
      }
      return TelegramRequestError::data_too_long;
    case SequenceState::err_seq_too_short:
    case SequenceState::err_seq_too_long:
      return TelegramRequestError::length_mismatch;
    default:
      return TelegramRequestError::invalid_telegram;
  }
}

const char* toString(TelegramRequestError error) noexcept {
  switch (error) {
    case TelegramRequestError::none:
      return "none";
    case TelegramRequestError::invalid_hex:
      return "invalid_hex";
    case TelegramRequestError::line_too_long:
      return "line_too_long";
    case TelegramRequestError::telegram_too_short:
      return "telegram_too_short";
    case TelegramRequestError::invalid_target:
      return "invalid_target";
    case TelegramRequestError::data_too_long:
      return "data_too_long";
    case TelegramRequestError::invalid_command_byte:
      return "invalid_command_byte";
    case TelegramRequestError::length_mismatch:
      return "length_mismatch";
    case TelegramRequestError::invalid_telegram:
    default:
      return "invalid_telegram";
  }
}

}  // namespace ebus::detail
