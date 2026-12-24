/*
 * Copyright (C) 2025 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// Deprecated compatibility shim. JSON support lives in the vendored lessjson
// library; this header only re-exports the former ebus::detail names so
// existing includes keep compiling. New code should include
// <lessjson/json_writer.hpp> directly. See doc/private/separate_json.md.

#include <lessjson/formatting.hpp>
#include <lessjson/json_writer.hpp>

namespace ebus {

using lessjson::formatFloat;

namespace detail {

using lessjson::JsonWriter;
using lessjson::detail::appendHexFieldToWriter;
using lessjson::detail::writeEscapedJson;

// The limits live in namespaces; aliases keep ebus::detail::JsonLimits::...
// and ebus::detail::FormattingLimits::... call sites working.
namespace JsonLimits = lessjson::JsonLimits;
namespace FormattingLimits = lessjson::FormattingLimits;

}  // namespace detail
}  // namespace ebus
