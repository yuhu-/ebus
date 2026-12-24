/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <charconv>
#include <cmath>
#include <cstring>
#include <optional>
#include <string_view>

namespace lessjson {

/**
 * @brief Zero-allocation string-to-number converter.
 * Lenient: stops at the first non-numeric character. Returns 0 on error.
 */
template <typename T, typename = std::enable_if_t<std::is_arithmetic_v<T>>>
inline T toNum(std::string_view s) {
  if (s.empty() || s == "null") return 0;
  T val = 0;
  if constexpr (std::is_floating_point_v<T>) {
    // Fallback for environments (like ESP32-C3) missing floating-point
    // std::from_chars.
    char buf[64];
    const size_t len = (s.size() < sizeof(buf)) ? s.size() : sizeof(buf) - 1;
    std::memcpy(buf, s.data(), len);
    buf[len] = '\0';
    char* end;
    if constexpr (std::is_same_v<T, float>)
      val = std::strtof(buf, &end);
    else
      val = static_cast<T>(std::strtod(buf, &end));
  } else {
    std::string_view sv = s;
    int base = (sv.size() > 2 && sv[0] == '0' && (sv[1] == 'x' || sv[1] == 'X'))
                   ? 16
                   : 10;
    if (base == 16) {
      sv.remove_prefix(2);
    }
    std::from_chars(sv.data(), sv.data() + sv.size(), val, base);
  }
  return val;
}

/**
 * @brief Strict string-to-number converter.
 * @return std::optional containing the value if the entire string was numeric,
 *         otherwise nullopt.
 */
template <typename T, typename = std::enable_if_t<std::is_arithmetic_v<T>>>
inline std::optional<T> toNumStrict(std::string_view s) {
  if (s.empty() || s == "null") return std::nullopt;
  T val = 0;

  if constexpr (!std::is_floating_point_v<T>) {
    std::string_view sv = s;
    int base = 10;
    if (sv.size() > 2 && sv[0] == '0' && (sv[1] == 'x' || sv[1] == 'X')) {
      sv.remove_prefix(2);
      base = 16;
    }
    auto [ptr, ec] =
        std::from_chars(sv.data(), sv.data() + sv.size(), val, base);
    if (ec != std::errc{} || ptr != sv.data() + sv.size()) return std::nullopt;
    return val;
  }
  // Floats: strtod with full-consumption check (from_chars lacks FP on
  // ESP32, hence no from_chars path). Rejects trailing garbage, inf/nan,
  // and inputs too long to validate exactly.
  char buf[64];
  if (s.size() >= sizeof(buf)) return std::nullopt;
  std::memcpy(buf, s.data(), s.size());
  buf[s.size()] = '\0';
  char* end = nullptr;
  const double d = std::strtod(buf, &end);
  if (end != buf + s.size() || !std::isfinite(d)) return std::nullopt;
  return static_cast<T>(d);
}

}  // namespace lessjson
