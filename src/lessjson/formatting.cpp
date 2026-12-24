/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "lessjson/formatting.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace lessjson {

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

char* formatFloat(float value, int precision, char* buffer,
                  std::size_t buffer_size, float lower_threshold,
                  float upper_threshold) {
  if (buffer_size == 0) return buffer;
  buffer[0] = '\0';  // Ensure buffer is empty initially

  if (std::isnan(value)) {
    std::strncpy(buffer, "null", buffer_size);
    buffer[buffer_size - 1] = '\0';
    return buffer + std::min(buffer_size - 1, (std::size_t)4);
  }
  if (std::isinf(value)) {
    if (value < 0) {
      std::strncpy(buffer, "-inf", buffer_size);
      buffer[buffer_size - 1] = '\0';
      return buffer + std::min(buffer_size - 1, (std::size_t)4);
    } else {
      std::strncpy(buffer, "inf", buffer_size);
      buffer[buffer_size - 1] = '\0';
      return buffer + std::min(buffer_size - 1, (std::size_t)3);
    }
  }

  std::size_t current_len = 0;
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
    if (n > 0 && static_cast<std::size_t>(n) < buffer_size) {
      current_len = static_cast<std::size_t>(n);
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
        const std::size_t decimal_pos =
            static_cast<std::size_t>(dot_ptr - buffer);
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
  return buffer + std::min(buffer_size - 1, (std::size_t)16);
}

}  // namespace lessjson
