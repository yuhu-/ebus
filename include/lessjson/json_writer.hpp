/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <cassert>
#include <charconv>
#include <cstring>
#include <functional>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

#include "lessjson/limits.hpp"
#include "lessjson/types.hpp"

namespace lessjson {

// Forward declarations for functions used by JsonWriter but defined elsewhere
char* formatFloat(float value, int precision, char* buffer, size_t buffer_size,
                  float lower_threshold, float upper_threshold);

class JsonWriter;  // Forward declaration for detail functions

namespace detail {

// Declarations of functions that will be moved with JsonWriter
void writeEscapedJson(std::string_view s, const JsonChunkVisitor& visitor);
void appendHexFieldToWriter(JsonWriter& writer, ByteView data);

}  // namespace detail

/**
 * @brief Helper for zero-allocation streaming JSON generation.
 * Buffers small parts and flushes to the JsonChunkVisitor to minimize calls.
 * Optimized for ESP32-C3 stack usage (fixed-size stack buffer, sized by
 * JsonLimits::writer_buffer_size).
 */
class JsonWriter {
 public:
  /**
   * @brief RAII helper to ensure JSON containers (objects/arrays) are closed.
   */
  class Scope {
   public:
    enum Type { object, array };

    Scope(JsonWriter& writer, Type type) : writer_(writer), type_(type) {
      if (type_ == object) {
        writer_.startObject();
      } else {
        writer_.startArray();
      }
    }

    ~Scope() {
      if (type_ == object) {
        writer_.endObject();
      } else {
        writer_.endArray();
      }
    }

    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

   private:
    JsonWriter& writer_;
    Type type_;
  };

  explicit JsonWriter(JsonChunkVisitor v, bool pretty = false)
      : visitor_(std::move(v)), buffer_{}, pretty_(pretty) {}

  ~JsonWriter() { flush(); }

  /**
   * @brief Returns a RAII scope for an object.
   */
  Scope objectScope() { return Scope(*this, Scope::object); }

  /**
   * @brief Returns a RAII scope for an array.
   */
  Scope arrayScope() { return Scope(*this, Scope::array); }

  /**
   * @brief Writes a key and returns a RAII scope for a nested object.
   */
  Scope objectScope(std::string_view key) {
    appendKey(key);
    return Scope(*this, Scope::object);
  }

  /**
   * @brief Writes a key and returns a RAII scope for a nested array.
   */
  Scope arrayScope(std::string_view key) {
    appendKey(key);
    return Scope(*this, Scope::array);
  }

  void write(std::string_view s) {
    if (pos_ + s.size() > sizeof(buffer_)) {
      flush();
      if (s.size() > sizeof(buffer_)) {
        visitor_(s);
        return;
      }
    }
    std::memcpy(buffer_ + pos_, s.data(), s.size());
    pos_ += s.size();
  }

  void flush() {
    if (pos_ > 0) {
      visitor_(std::string_view(buffer_, pos_));
      pos_ = 0;
    }
  }

  /**
   * @brief Completes a value produced outside this writer.
   *
   * Use after appendKey() when the value bytes were emitted by another
   * writer sharing the same chunk visitor (e.g. a nested fetchDevices
   * call): flush() this writer first so chunk order stays valid, let the
   * other writer complete, then call this to restore a consistent state.
   * Emits nothing itself.
   */
  void externalValue() {
    beforeValue();
    afterValue();
  }

  void startObject() {
    beforeValue();
    write("{");
    if (pretty_) indent_level_++;
    first_ = true;
  }

  void endObject() {
    if (pretty_) {
      indent_level_--;
      writeIndent();
    }
    write("}");
    flush();
    first_ = false;
    after_key_ = false;
  }

  void startArray() {
    beforeValue();
    write("[");
    if (pretty_) indent_level_++;
    first_ = true;
  }

  void endArray() {
    if (pretty_) {
      indent_level_--;
      writeIndent();
    }
    write("]");
    flush();
    first_ = false;
    after_key_ = false;
  }

  void appendKey(std::string_view key) {
    assert(!after_key_ && "afterValue() missing before next appendKey()");
    if (!first_) write(",");
    if (pretty_) writeIndent();
    write("\"");
    write(key);
    write("\":");
    if (pretty_) write(" ");
    first_ = true;  // The following value is the 'first' for this key
    after_key_ = true;
  }

  void writeEscaped(std::string_view s) {
    // Optimized: Use a lambda to route chunks back through write() for
    // buffering, instead of calling the raw visitor directly and bypassing the
    // writer buffer.
    lessjson::detail::writeEscapedJson(
        s, [this](std::string_view chunk) { this->write(chunk); });
  }

  // --- Value Writers (for arrays or raw values) ---

  /**
   * @brief Writes a null value.
   */
  void writeValue(std::monostate) {
    beforeValue();
    write("null");
    afterValue();
  }

  /**
   * @brief Writes a value from a variant.
   */
  template <typename... Ts>
  void writeValue(const std::variant<Ts...>& val) {
    std::visit([this](const auto& arg) { this->writeValue(arg); }, val);
  }

  void writeValue(std::string_view val) {
    beforeValue();
    write("\"");
    writeEscaped(val);
    write("\"");
    afterValue();
  }

  template <typename T>
  std::enable_if_t<detail::has_to_json<T>::value, void> writeValue(
      const T& val) {
    beforeValue();
    first_ = true;  // Inform child toJson that comma is already handled
    flush();
    val.toJson(*this);
    afterValue();
  }

  template <typename T>
  std::enable_if_t<std::is_same_v<std::decay_t<T>, bool>, void> writeValue(
      T val) {
    beforeValue();
    write(val ? "true" : "false");
    afterValue();
  }

  /**
   * @brief Overload to allow float usage in generic/variant contexts.
   */
  void writeValue(float val) { writeValueFloat(val); }

  template <typename T>
  std::enable_if_t<std::is_integral_v<std::decay_t<T>> &&
                       !std::is_same_v<std::decay_t<T>, bool>,
                   void>
  writeValue(T val) {
    beforeValue();
    char buf[24];
    auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), val);
    if (ec == std::errc{}) {
      write(std::string_view(buf, ptr - buf));
    }
    afterValue();
  }

  void writeValueFloat(float val, int precision = 2) {
    beforeValue();
    char buf[lessjson::JsonLimits::formatting_buffer_size]{};
    const char* end = lessjson::formatFloat(
        val, precision, buf, sizeof(buf),
        lessjson::FormattingLimits::float_lower_threshold,
        lessjson::FormattingLimits::float_upper_threshold);
    write(std::string_view(buf, end - buf));
    afterValue();
  }

  void writeHexValue(ByteView data) {
    beforeValue();
    write("\"");
    lessjson::detail::appendHexFieldToWriter(*this, data);
    write("\"");
    afterValue();
  }

  // --- Field Writers (for objects) ---

  void writeRaw(std::string_view s) {
    if (pretty_ && !after_key_ && indent_level_ > 0) writeIndent();
    after_key_ = false;
    write(s);
    afterValue();
  }

  void writeField(std::string_view key, std::string_view val) {
    appendKey(key);
    write("\"");
    writeEscaped(val);
    write("\"");
    afterValue();
  }

  /**
   * @brief Writes a field containing a variant value.
   * Automatically handles the correct type mapping via std::visit.
   */
  template <typename... Ts>
  void writeField(std::string_view key, const std::variant<Ts...>& val) {
    appendKey(key);
    // Pass directly to variant writeValue to reuse dispatch logic
    writeValue(val);
    afterValue();
  }

  template <typename T>
  std::enable_if_t<detail::has_to_json<T>::value, void> writeField(
      std::string_view key, const T& val) {
    appendKey(key);
    first_ = true;  // Inform child toJson that comma is already handled
    flush();
    val.toJson(*this);
    afterValue();
  }

  void writeField(std::string_view key, const char* val) {
    appendKey(key);
    if (val) {
      write("\"");
      writeEscaped(val);
      write("\"");
    } else {
      write("null");
    }
    afterValue();
  }

  template <typename T>
  std::enable_if_t<std::is_same_v<std::decay_t<T>, bool>, void> writeField(
      std::string_view key, T val) {
    appendKey(key);
    write(val ? "true" : "false");
    afterValue();
  }

  template <typename T>
  std::enable_if_t<std::is_integral_v<std::decay_t<T>> &&
                       !std::is_same_v<std::decay_t<T>, bool>,
                   void>
  writeField(std::string_view key, T val) {
    appendKey(key);
    char buf[24];
    auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), val);
    if (ec == std::errc{}) {
      write(std::string_view(buf, ptr - buf));
    }
    afterValue();
  }

  /**
   * @brief Overload to allow float usage in generic/variant contexts.
   */
  void writeField(std::string_view key, float val) {
    writeFieldFloat(key, val);
  }

  void writeFieldFloat(std::string_view key, float val, int precision = 2) {
    appendKey(key);
    char buf[lessjson::JsonLimits::formatting_buffer_size]{};
    // Pass thresholds explicitly to match the forward declaration without
    // defaults
    const char* end = lessjson::formatFloat(
        val, precision, buf, sizeof(buf),
        lessjson::FormattingLimits::float_lower_threshold,
        lessjson::FormattingLimits::float_upper_threshold);
    write(std::string_view(buf, end - buf));
    afterValue();
  }

  void writeHexField(std::string_view key, ByteView data) {
    appendKey(key);
    write("\"");
    lessjson::detail::appendHexFieldToWriter(*this, data);
    write("\"");
    afterValue();
  }

  /**
   * @brief Alias for writeHexField for naming consistency.
   */
  void writeFieldHex(std::string_view key, ByteView data) {
    writeHexField(key, data);
  }

  void writeTimestampField(std::string_view key, uint64_t ms);

  bool isFirst() const { return first_; }

 private:
  JsonChunkVisitor visitor_;
  char buffer_[lessjson::JsonLimits::writer_buffer_size];  // Optimized for
                                                           // ESP32-C3 stack
                                                           // usage
  size_t pos_ = 0;
  bool first_ = true;
  bool pretty_ = false;
  int indent_level_ = 0;
  bool after_key_ = false;

  void beforeValue() {
    if (!first_) write(",");
    if (pretty_ && !after_key_ && indent_level_ > 0) writeIndent();
    after_key_ = false;
  }

  void afterValue() {
    first_ = false;
    after_key_ = false;
  }

  void writeIndent() {
    if (!pretty_) return;
    write("\n");
    for (int i = 0; i < indent_level_ * lessjson::JsonLimits::indent_spaces;
         ++i)
      write(" ");
  }
};

}  // namespace lessjson
