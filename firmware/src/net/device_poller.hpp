#pragma once

#include "model/snapshot.hpp"
#include "net/provisioning.hpp"

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <cstdint>
#include <memory>

namespace opsglyph {

enum class PollEventKind : std::uint8_t {
  updated,
  not_modified,
  offline,
  wifi_unavailable,
  clock_invalid,
  body_rejected,
  response_rejected,
};

struct PollEvent {
  PollEventKind kind = PollEventKind::offline;
  Snapshot snapshot{};
  std::uint64_t received_ms = 0;
  std::uint64_t project_age_s = 0;
};

class DevicePoller {
 public:
  bool start(const DeviceConfig& config);
  bool takeLatest(PollEvent& event);
  bool active() const { return task_ != nullptr; }
  std::uint32_t stackHighWaterBytes() const;

  DevicePoller(const DevicePoller&) = delete;
  DevicePoller& operator=(const DevicePoller&) = delete;
  DevicePoller() = default;

 private:
  static void taskEntry(void* context);
  void run();
  void publish(const PollEvent& event);

  struct WorkerStorage {
    DeviceConfig config;
    std::array<char, max_snapshot_bytes + 1> body;
  };

  std::unique_ptr<WorkerStorage> storage_;
  PollEvent latest_{};
  SemaphoreHandle_t latest_mutex_ = nullptr;
  TaskHandle_t task_ = nullptr;
  bool has_latest_ = false;
};

}  // namespace opsglyph
