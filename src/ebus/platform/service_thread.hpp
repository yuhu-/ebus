/*
 * Copyright (C) 2026 Roland Jax
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <ebus/detail/delegate.hpp>
#include <ebus/detail/protocol_limits.hpp>
#include <memory>
#include <string>
#include <string_view>

#if defined(ESP_PLATFORM)
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#elif defined(POSIX)
#include <thread>
#endif

#include "utils/logger.hpp"

namespace ebus::detail::platform {

/**
 * Platform-independent abstraction for a background worker.
 * Wraps std::thread on POSIX and FreeRTOS tasks on ESP_PLATFORM.
 */
class ServiceThread {
 public:
  // Public Types & Constants
  struct Status {
    // -1 if not available
    std::string_view name;
    int32_t task_stack_bytes;       // configured stack size in bytes
    int32_t task_stack_free_bytes;  // free stack (high-water) in bytes
  };

  // Lifecycle
  ServiceThread(std::string name, Delegate<void()> func,
                uint32_t stack_size = OrchestrationLimits::default_stack_size,
                uint8_t priority = OrchestrationLimits::default_priority,
                int core = -1);
  ~ServiceThread() { join(); }
  void start() {
#if defined(ESP_PLATFORM)
    if (done_sem_ != nullptr) join();
    done_sem_ = xSemaphoreCreateBinary();
    if (done_sem_ == nullptr) {
      EBUS_LOG_ERROR_F(
          "ServiceThread '%s' failed to create completion semaphore",
          name_.c_str());
      return;
    }

    completed_.store(false, std::memory_order_release);
    BaseType_t result = xTaskCreatePinnedToCore(
        [](void* arg) {
          auto* self = static_cast<ServiceThread*>(arg);
          self->func_();
          self->completed_.store(true, std::memory_order_release);
          self->handle_ = nullptr;
          xSemaphoreGive(self->done_sem_);
          vTaskDelete(NULL);
        },
        name_.c_str(), stack_size_, this, priority_, &handle_,
        (core_ >= 0) ? core_ : tskNO_AFFINITY);
    if (result != pdPASS) {
      completed_.store(true, std::memory_order_release);
      vSemaphoreDelete(done_sem_);
      done_sem_ = nullptr;
      handle_ = nullptr;
      EBUS_LOG_ERROR_F("ServiceThread '%s' failed to start", name_.c_str());
    }
#elif defined(POSIX)
    if (thread_.joinable()) thread_.join();
    thread_ = std::thread(func_);
#endif
  }

  void join() {
#if defined(ESP_PLATFORM)
    if (done_sem_ != nullptr) {
      const TickType_t wait_ticks =
          pdMS_TO_TICKS(OrchestrationLimits::termination_timeout_ms);
      uint32_t waited_ms = 0;
      while (xSemaphoreTake(done_sem_, wait_ticks) != pdTRUE) {
        waited_ms += OrchestrationLimits::termination_timeout_ms;
        EBUS_LOG_ERROR_F(
            "ServiceThread '%s' still running after %u ms; waiting before "
            "releasing its resources",
            name_.c_str(), static_cast<unsigned>(waited_ms));
      }
      vSemaphoreDelete(done_sem_);
      done_sem_ = nullptr;
      handle_ = nullptr;
    }
#elif defined(POSIX)
    if (thread_.joinable()) {
      thread_.join();
    }
#endif
  }

  // Status/Telemetry
  inline Status status() const {
    Status s;
    s.name = name_;
#if defined(ESP_PLATFORM)
    // configured stack bytes
    s.task_stack_bytes =
        static_cast<int32_t>(stack_size_ * sizeof(StackType_t));
    // if task handle exists, get high water mark (words) -> bytes.
    if (handle_ && !completed_.load(std::memory_order_acquire)) {
      UBaseType_t words_free = uxTaskGetStackHighWaterMark(handle_);
      s.task_stack_free_bytes =
          static_cast<int32_t>(words_free * sizeof(StackType_t));
    } else {
      // task not created yet; report full configured stack as free
      s.task_stack_free_bytes = s.task_stack_bytes;
    }
#elif defined(POSIX)
    s.task_stack_bytes = -1;
    s.task_stack_free_bytes = -1;
#endif
    return s;
  }

 private:
  std::string name_;
  Delegate<void()> func_;
  uint32_t stack_size_;
  uint8_t priority_;
  int core_;

#if defined(ESP_PLATFORM)
  TaskHandle_t handle_ = nullptr;
  SemaphoreHandle_t done_sem_ = nullptr;
  std::atomic<bool> completed_{true};
#elif defined(POSIX)
  std::thread thread_{};
#endif
};

inline ServiceThread::ServiceThread(std::string name, Delegate<void()> func,
                                    uint32_t stack_size, uint8_t priority,
                                    int core)
    : name_(std::move(name)),
      func_(std::move(func)),
      stack_size_(stack_size),
      priority_(priority),
      core_(core) {}

}  // namespace ebus::detail::platform
