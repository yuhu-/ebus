/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace lessjson {

namespace detail {
/**
 * SFINAE helper to detect a contiguous byte range (vector, array, ByteView).
 * Declared before ByteView: the generic constructor below is constrained on it.
 */
template <typename T, typename = void>
struct is_byte_range : std::false_type {};

template <typename T>
struct is_byte_range<T, std::void_t<decltype(std::data(std::declval<T&>())),
                                    decltype(std::size(std::declval<T&>()))>>
    : std::is_same<std::decay_t<decltype(*std::data(std::declval<T&>()))>,
                   uint8_t> {};
}  // namespace detail

/// A lightweight, non-owning view of a byte sequence.
/// Similar to std::string_view but for uint8_t.
struct ByteView {
  constexpr ByteView() = default;
  constexpr ByteView(const uint8_t* data, std::size_t size)
      : data_(data), size_(size) {}

  // cppcheck-suppress noExplicitConstructor
  ByteView(const std::vector<uint8_t>& v) : data_(v.data()), size_(v.size()) {}

  /// Implicit conversion from any contiguous byte range (vector, array,
  /// another library's byte view, ...). Keeps call sites conversion-free.
  template <typename T,
            typename = std::enable_if_t<detail::is_byte_range<T>::value>>
  ByteView(const T& r) : data_(std::data(r)), size_(std::size(r)) {}

  constexpr const uint8_t* begin() const noexcept { return data_; }
  constexpr const uint8_t* end() const noexcept { return data_ + size_; }

  constexpr const uint8_t* data() const noexcept { return data_; }

  constexpr std::size_t size() const noexcept { return size_; }
  constexpr bool empty() const noexcept { return size_ == 0; }

  constexpr uint8_t operator[](std::size_t i) const { return data_[i]; }

  bool operator==(ByteView other) const {
    if (this == &other) return true;
    if (size_ != other.size_) return false;
    return size_ == 0 || std::memcmp(data_, other.data_, size_) == 0;
  }
  bool operator!=(ByteView other) const { return !(*this == other); }

 private:
  const uint8_t* data_ = nullptr;
  std::size_t size_ = 0;
};

/**
 * @brief Bounded, owning, allocation-free chunk sink.
 *
 * Type-erases the callable into a fixed inline buffer: the closure is
 * *copied* into this object, so a lambda bound as a temporary (the natural
 * `JsonWriter w([&](...){...});` one-liner) cannot dangle — JsonWriter may
 * flush long after the construction statement ended. No heap, no virtual
 * calls. Callables larger than storage_size, or non-trivially copyable
 * ones (e.g. a by-value std::string capture), are rejected at compile
 * time; capture a pointer to the state instead of the state itself.
 */
class JsonChunkVisitor {
 public:
  /// Inline storage for the bound callable, in bytes.
  static constexpr std::size_t storage_size = 32;

  JsonChunkVisitor() noexcept = default;

  template <typename F,
            typename = std::enable_if_t<
                !std::is_same<std::decay_t<F>, JsonChunkVisitor>::value &&
                std::is_invocable_r_v<void, const std::decay_t<F>&,
                                      std::string_view>>>
  // NOLINTNEXTLINE(google-explicit-constructor) — implicit by design
  JsonChunkVisitor(F&& f) {
    using Callable = std::decay_t<F>;
    static_assert(sizeof(Callable) <= storage_size,
                  "JsonChunkVisitor: callable too large for the inline "
                  "buffer — capture a pointer to the state, not the state "
                  "itself");
    static_assert(std::is_trivially_copyable_v<Callable>,
                  "JsonChunkVisitor: callable must be trivially copyable "
                  "(capturing lambdas are; by-value captures of "
                  "non-trivially-copyable types are not)");
    std::memcpy(buffer_, std::addressof(f), sizeof(Callable));
    invoker_ = &invoke_stub<Callable>;
  }

  void operator()(std::string_view chunk) const { invoker_(buffer_, chunk); }

  /// True when bound to a callable (a default-constructed visitor is empty).
  explicit operator bool() const noexcept { return invoker_ != nullptr; }

 private:
  using Invoker = void (*)(const char*, std::string_view);

  template <typename F>
  static void invoke_stub(const char* buf, std::string_view chunk) {
    (*reinterpret_cast<const F*>(buf))(chunk);
  }

  alignas(std::max_align_t) char buffer_[storage_size]{};
  Invoker invoker_ = nullptr;
};

class JsonWriter;  // Forward declaration for has_to_json trait

namespace detail {
/**
 * SFINAE helper to detect if a type has a toJson method.
 */
template <typename T, typename = void>
struct has_to_json : std::false_type {};

template <typename T>
struct has_to_json<T, std::void_t<decltype(std::declval<T>().toJson(
                          std::declval<JsonWriter&>()))>> : std::true_type {};

}  // namespace detail

}  // namespace lessjson
