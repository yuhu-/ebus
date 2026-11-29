/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <cstdint>

namespace ebus::priority {

/**
 * Conventional scheduler levels; higher values are scheduled first.
 * Controller::enqueue() also accepts custom priorities across uint8_t.
 */
inline constexpr uint8_t fullscan = 1;
inline constexpr uint8_t scan = 2;
inline constexpr uint8_t schedule = 3;
inline constexpr uint8_t send = 4;
inline constexpr uint8_t internal = 5;

static_assert(fullscan < scan && scan < schedule && schedule < send &&
              send < internal);

}  // namespace ebus::priority
