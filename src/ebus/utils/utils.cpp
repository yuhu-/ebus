/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <charconv>
#include <cmath>
#include <cstring>
#include <ctime>
#include <ebus/detail/json_reader.hpp>
#include <ebus/detail/json_writer.hpp>
#include <ebus/sequence.hpp>
#include <ebus/types.hpp>
#include <ebus/utils.hpp>

namespace ebus {

namespace {
static constexpr char hex_lookup_table[256][3] = {
    "00", "01", "02", "03", "04", "05", "06", "07", "08", "09", "0a", "0b",
    "0c", "0d", "0e", "0f", "10", "11", "12", "13", "14", "15", "16", "17",
    "18", "19", "1a", "1b", "1c", "1d", "1e", "1f", "20", "21", "22", "23",
    "24", "25", "26", "27", "28", "29", "2a", "2b", "2c", "2d", "2e", "2f",
    "30", "31", "32", "33", "34", "35", "36", "37", "38", "39", "3a", "3b",
    "3c", "3d", "3e", "3f", "40", "41", "42", "43", "44", "45", "46", "47",
    "48", "49", "4a", "4b", "4c", "4d", "4e", "4f", "50", "51", "52", "53",
    "54", "55", "56", "57", "58", "59", "5a", "5b", "5c", "5d", "5e", "5f",
    "60", "61", "62", "63", "64", "65", "66", "67", "68", "69", "6a", "6b",
    "6c", "6d", "6e", "6f", "70", "71", "72", "73", "74", "75", "76", "77",
    "78", "79", "7a", "7b", "7c", "7d", "7e", "7f", "80", "81", "82", "83",
    "84", "85", "86", "87", "88", "89", "8a", "8b", "8c", "8d", "8e", "8f",
    "90", "91", "92", "93", "94", "95", "96", "97", "98", "99", "9a", "9b",
    "9c", "9d", "9e", "9f", "a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7",
    "a8", "a9", "aa", "ab", "ac", "ad", "ae", "af", "b0", "b1", "b2", "b3",
    "b4", "b5", "b6", "b7", "b8", "b9", "ba", "bb", "bc", "bd", "be", "bf",
    "c0", "c1", "c2", "c3", "c4", "c5", "c6", "c7", "c8", "c9", "ca", "cb",
    "cc", "cd", "ce", "cf", "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7",
    "d8", "d9", "da", "db", "dc", "dd", "de", "df", "e0", "e1", "e2", "e3",
    "e4", "e5", "e6", "e7", "e8", "e9", "ea", "eb", "ec", "ed", "ee", "ef",
    "f0", "f1", "f2", "f3", "f4", "f5", "f6", "f7", "f8", "f9", "fa", "fb",
    "fc", "fd", "fe", "ff"};
}  // namespace

std::string escapeJson(std::string_view s) {
  std::string res;
  res.reserve(s.length());
  appendEscapedJson(res, s);
  return res;
}

void writeEscapedJson(std::string_view s, const JsonChunkVisitor& visitor) {
  detail::writeEscapedJson(s, visitor);
}

void appendEscapedJson(std::string& out, std::string_view s) {
  writeEscapedJson(s, [&out](std::string_view chunk) { out.append(chunk); });
}

const char* toString(uint8_t byte) { return hex_lookup_table[byte]; }

void byteToChar(std::string& out, ByteView data) {
  out.append(reinterpret_cast<const char*>(data.data()), data.size());
}

void appendHex(std::string& out, ByteView data) {
  std::for_each(data.begin(), data.end(), [&out](uint8_t b) {
    const char* hex = hex_lookup_table[b];
    out.push_back(hex[0]);
    out.push_back(hex[1]);
  });
}

HexDecodeResult decodeHex(std::string_view hex, uint8_t* out,
                          size_t out_capacity, size_t& out_size,
                          size_t max_input_size) noexcept {
  out_size = 0;
  if (hex.size() > max_input_size) return HexDecodeResult::input_too_long;
  if (out == nullptr) return HexDecodeResult::invalid_hex;

  size_t decoded_size = 0;
  for (size_t i = 0; i < hex.size();) {
    while (i < hex.size() && (hex[i] == ' ' || hex[i] == '\t')) ++i;
    if (i == hex.size()) break;
    if (i + 1 >= hex.size()) return HexDecodeResult::invalid_hex;

    uint8_t value = 0;
    const char* first = hex.data() + i;
    const char* last = first + 2;
    const auto result = std::from_chars(first, last, value, 16);
    if (result.ec != std::errc{} || result.ptr != last) {
      return HexDecodeResult::invalid_hex;
    }
    if (decoded_size >= out_capacity) {
      return HexDecodeResult::output_too_small;
    }

    out[decoded_size++] = value;
    i += 2;
  }

  if (decoded_size == 0) return HexDecodeResult::invalid_hex;
  out_size = decoded_size;
  return HexDecodeResult::success;
}

size_t toBytes(std::string_view hex, uint8_t* out, size_t out_size) {
  if (hex.empty() || out == nullptr || out_size == 0) return 0;
  size_t n = hex.size() / 2;
  if (n > out_size) n = out_size;
  for (size_t i = 0; i < n; i++) {
    uint8_t value = 0;
    std::from_chars(hex.data() + i * 2, hex.data() + i * 2 + 2, value, 16);
    out[i] = value;
  }
  return n;
}

std::vector<uint8_t> toVector(std::string_view str) {
  if (str.empty()) return {};
  std::vector<uint8_t> result;
  result.reserve(str.size() / 2);
  for (size_t i = 0; i + 1 < str.size(); i += 2) {
    uint8_t value = 0;
    auto [ptr, ec] =
        std::from_chars(str.data() + i, str.data() + i + 2, value, 16);
    if (ec == std::errc{}) result.push_back(value);
  }
  return result;
}

void formatIso8601Fast(uint64_t ms_since_epoch, char* out) {
  time_t seconds = static_cast<time_t>(ms_since_epoch / 1000);
  int ms = static_cast<int>(ms_since_epoch % 1000);
  struct tm tm_info{};
  gmtime_r(&seconds, &tm_info);

  auto write_2d = [](int val, char* p) {
    p[0] = static_cast<char>('0' + (val / 10));
    p[1] = static_cast<char>('0' + (val % 10));
  };

  int year = tm_info.tm_year + 1900;
  out[0] = static_cast<char>('0' + (year / 1000));
  out[1] = static_cast<char>('0' + ((year / 100) % 10));
  out[2] = static_cast<char>('0' + ((year / 10) % 10));
  out[3] = static_cast<char>('0' + (year % 10));
  out[4] = '-';
  write_2d(tm_info.tm_mon + 1, out + 5);
  out[7] = '-';
  write_2d(tm_info.tm_mday, out + 8);
  out[10] = 'T';
  write_2d(tm_info.tm_hour, out + 11);
  out[13] = ':';
  write_2d(tm_info.tm_min, out + 14);
  out[16] = ':';
  write_2d(tm_info.tm_sec, out + 17);
  out[19] = '.';
  out[20] = static_cast<char>('0' + (ms / 100));
  out[21] = static_cast<char>('0' + ((ms / 10) % 10));
  out[22] = static_cast<char>('0' + (ms % 10));
  out[23] = 'Z';
  out[24] = '\0';
}

char* formatFloat(float value, int precision, char* buffer, size_t buffer_size,
                  float lower_threshold, float upper_threshold) {
  if (buffer_size == 0) return buffer;
  buffer[0] = '\0';  // Ensure buffer is empty initially

  if (std::isnan(value)) {
    std::strncpy(buffer, "null", buffer_size);
    buffer[buffer_size - 1] = '\0';
    return buffer + std::min(buffer_size - 1, (size_t)4);
  }
  if (std::isinf(value)) {
    if (value < 0) {
      std::strncpy(buffer, "-inf", buffer_size);
      buffer[buffer_size - 1] = '\0';
      return buffer + std::min(buffer_size - 1, (size_t)4);
    } else {
      std::strncpy(buffer, "inf", buffer_size);
      buffer[buffer_size - 1] = '\0';
      return buffer + std::min(buffer_size - 1, (size_t)3);
    }
  }

  size_t current_len = 0;
  bool success = false;

#if !defined(ESP_PLATFORM)
  // Attempt std::to_chars for platforms where it's fully supported for floats
  if ((std::abs(value) > 0 && std::abs(value) < lower_threshold) ||
      std::abs(value) >= upper_threshold) {
    auto res = std::to_chars(buffer, buffer + buffer_size, value,
                             std::chars_format::scientific, precision);
    if (res.ec == std::errc{}) {
      current_len = res.ptr - buffer;
      success = true;
    }
  } else {
    auto res = std::to_chars(buffer, buffer + buffer_size, value,
                             std::chars_format::fixed, precision);
    if (res.ec == std::errc{}) {
      current_len = res.ptr - buffer;
      success = true;
    }
  }
#endif

  // cppcheck-suppress knownConditionTrueFalse
  if (!success) {
    // Fallback for ESP32 or if to_chars failed: use snprintf.
    // Use literals directly to avoid "format-nonliteral" warnings.
    int n = 0;
    if (((std::abs(value) > 0 && std::abs(value) < lower_threshold) ||
         std::abs(value) >= upper_threshold)) {
      n = std::snprintf(buffer, buffer_size, "%.*e", precision, value);
    } else {
      n = std::snprintf(buffer, buffer_size, "%.*f", precision, value);
    }
    if (n > 0 && static_cast<size_t>(n) < buffer_size) {
      current_len = static_cast<size_t>(n);
      success = true;
    }
  }

  if (success) {
    if (current_len == 0) {
      std::strncpy(buffer, "0", buffer_size);
      buffer[buffer_size - 1] = '\0';
      return buffer + 1;
    }

    // Post-processing: remove trailing zeros and decimal point if no fractional
    // part
    bool is_scientific = std::any_of(buffer, buffer + current_len, [](char c) {
      return c == 'e' || c == 'E';
    });

    if (!is_scientific) {
      if (const char* dot_ptr = std::find(buffer, buffer + current_len, '.');
          dot_ptr != buffer + current_len) {
        const size_t decimal_pos = static_cast<size_t>(dot_ptr - buffer);
        // Remove trailing zeros
        while (current_len > decimal_pos + 1 &&
               buffer[current_len - 1] == '0') {
          current_len--;
        }
        // Remove trailing decimal point if no digits follow
        if (current_len > decimal_pos && buffer[current_len - 1] == '.') {
          current_len--;
        }
      }
    }

    // Ensure null termination and return end pointer
    buffer[current_len] = '\0';
    return buffer + current_len;
  }

  std::strncpy(buffer, "ERR_FLOAT_FORMAT", buffer_size);
  buffer[buffer_size - 1] = '\0';
  return buffer + std::min(buffer_size - 1, (size_t)16);
}

Sequence frameMaster(uint8_t source, ByteView payload) {
  Sequence msg;
  msg.push_back(source, false);
  msg.append(makeSequence(payload));
  msg.push_back(msg.crc(), false);
  msg.extend();
  return msg;
}

std::string frameMasterHex(uint8_t source, ByteView payload) {
  return byteToHex(frameMaster(source, payload));
}

std::string frameMasterHex(uint8_t source, const std::string& payload) {
  uint8_t hex_buf[128];
  size_t hex_len = toBytes(payload, hex_buf, sizeof(hex_buf));
  return frameMasterHex(source, ByteView(hex_buf, hex_len));
}

Sequence frameSlave(ByteView payload) {
  Sequence msg;
  msg.append(makeSequence(payload));
  msg.push_back(msg.crc(), false);
  msg.extend();
  return msg;
}

std::string frameSlaveHex(ByteView payload) {
  return byteToHex(frameSlave(payload));
}

std::string frameSlaveHex(const std::string& payload) {
  uint8_t hex_buf[128];
  size_t hex_len = toBytes(payload, hex_buf, sizeof(hex_buf));
  return frameSlaveHex(ByteView(hex_buf, hex_len));
}

float roundDigits(float value, uint8_t digits) noexcept {
  float decimals = std::pow(10.0f, static_cast<float>(digits));
  return std::round(value * decimals) / decimals;
}

/**
 * Finds a key safely using the token-based JsonReader.
 * Note: This implementation follows the object structure correctly.
 */
size_t findKey(std::string_view json, std::string_view key) {
  detail::JsonReader reader(json);
  if (reader.next() != detail::JsonReader::Token::object_start)
    return std::string_view::npos;
  if (reader.findKey(key)) {
    // We return the offset of the value start by finding the colon relative to
    // the key.
    size_t key_pos = json.find(key);
    size_t colon = json.find(':', key_pos + key.size());
    return (colon == std::string_view::npos) ? std::string_view::npos
                                             : colon + 1;
  }
  return std::string_view::npos;
}

std::string_view extract(std::string_view json, std::string_view key) {
  detail::JsonReader reader(json);
  return (reader.get(key) != detail::JsonReader::Token::error) ? reader.value()
                                                               : "";
}

std::string_view extractSub(std::string_view json, std::string_view key) {
  detail::JsonReader reader(json);
  if (reader.next() != detail::JsonReader::Token::object_start) return "";
  return reader.findKey(key) ? reader.rawValue() : "";
}

}  // namespace ebus
