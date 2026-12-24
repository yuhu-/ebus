/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <cstddef>

namespace lessjson {

/// Limits for JSON reader recursion depth and indentation.
namespace JsonLimits {
inline constexpr std::size_t max_recursion_depth = 32;
inline constexpr int indent_spaces = 2;
inline constexpr std::size_t writer_buffer_size = 128;
inline constexpr std::size_t formatting_buffer_size = 64;
}  // namespace JsonLimits

/// Thresholds for float formatting (fixed vs scientific switching).
namespace FormattingLimits {
inline constexpr float float_lower_threshold = 1e-6f;
inline constexpr float float_upper_threshold = 1e10f;
inline constexpr std::size_t iso8601_buffer_size = 26;
inline constexpr int default_precision = 2;
inline constexpr int detailed_precision = 4;
}  // namespace FormattingLimits

}  // namespace lessjson
