#pragma once

#include <Arduino.h>

#include <array>
#include <cstddef>
#include <cstdint>

namespace opsglyph {

struct DeviceConfig {
  std::array<char, 33> ssid{};
  std::array<char, 65> wifi_password{};
  std::array<char, 257> endpoint{};
  std::array<char, 4097> ca_pem{};
  std::array<char, 65> device_id{};
  std::array<char, 257> device_token{};
  std::array<char, 65> ntp_server{};
};

inline constexpr std::size_t max_config_blob_bytes = 4'900;

// Reads a complete, explicitly marked configuration. Partial values are rejected.
// Secrets remain in NVS/RAM and are never emitted by this module.
bool loadDeviceConfig(DeviceConfig& config);

class ProvisioningSession {
 public:
  bool consume(std::uint8_t byte, Print& output, const char* chip_model,
               std::uint32_t flash_bytes);
  void tick(Print& output);

 private:
  enum class State : std::uint8_t { idle, command, blob };

  void processCommand(Print& output, const char* chip_model, std::uint32_t flash_bytes);
  void reset();

  State state_ = State::idle;
  std::array<char, 160> command_{};
  std::size_t command_size_ = 0;
  std::uint8_t* blob_ = nullptr;
  std::size_t expected_size_ = 0;
  std::size_t received_size_ = 0;
  std::uint32_t expected_crc_ = 0;
  std::uint32_t last_activity_ms_ = 0;
  bool identified_ = false;
};

}  // namespace opsglyph
