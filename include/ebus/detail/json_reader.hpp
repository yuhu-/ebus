/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// Deprecated compatibility shim. JSON support lives in the vendored lessjson
// library; this header only re-exports the former ebus::detail names so
// existing includes keep compiling. New code should include
// <lessjson/json_reader.hpp> directly. See doc/private/separate_json.md.

#include <lessjson/json_reader.hpp>

#include "ebus/utils.hpp"  // historical transitive include, kept for callers

namespace ebus::detail {

using lessjson::JsonReader;

}  // namespace ebus::detail
