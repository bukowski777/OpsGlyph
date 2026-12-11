#include "net/provisioning.hpp"

#include <Preferences.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <new>

namespace opsglyph {
namespace {

constexpr std::array<std::uint8_t, 8> kMagic{'O', 'P', 'S', 'G', 'C', 'F', 'G', '1'};
constexpr const char* kBlobKey = "config_v1";

std::uint32_t crc32(const std::uint8_t* bytes, std::size_t length) {
  std::uint32_t crc = 0xFFFFFFFFU;
  for (std::size_t index = 0; index < length; ++index) {
    crc ^= bytes[index];
    for (unsigned bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1U) ^ (0xEDB88320U & (0U - (crc & 1U)));
    }
  }
  return ~crc;
}

std::uint16_t readU16(const std::uint8_t* bytes) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[0]) << 8U) | bytes[1]);
}

std::uint32_t readU32(const std::uint8_t* bytes) {
  return (static_cast<std::uint32_t>(bytes[0]) << 24U) |
         (static_cast<std::uint32_t>(bytes[1]) << 16U) |
         (static_cast<std::uint32_t>(bytes[2]) << 8U) | bytes[3];
}

template <std::size_t Size>
bool readBounded(Preferences& preferences, const char* key, std::array<char, Size>& output,
                 bool allow_empty = false) {
  const auto length = preferences.getStringLength(key);
  if ((!allow_empty && length == 0) || length >= Size) {
    return false;
  }
  output.fill('\0');
  return preferences.getString(key, output.data(), output.size()) == length;
}

bool isHttps(const std::array<char, 257>& endpoint) {
  constexpr char prefix[] = "https://";
  const auto* authority = endpoint.data() + sizeof(prefix) - 1;
  return std::strncmp(endpoint.data(), prefix, sizeof(prefix) - 1) == 0 && *authority != '\0' &&
         *authority != '/' && std::strchr(authority, '@') == nullptr &&
         std::strchr(authority, '#') == nullptr;
}

bool isPem(const std::array<char, 4097>& pem) {
  constexpr char begin[] = "-----BEGIN CERTIFICATE-----\n";
  constexpr char end[] = "-----END CERTIFICATE-----";
  auto length = std::strlen(pem.data());
  while (length > 0 && (pem[length - 1] == '\r' || pem[length - 1] == '\n')) {
    --length;
  }
  return std::strncmp(pem.data(), begin, sizeof(begin) - 1) == 0 && length >= sizeof(end) - 1 &&
         std::memcmp(pem.data() + length - (sizeof(end) - 1), end, sizeof(end) - 1) == 0;
}

template <std::size_t Size>
bool safeText(const std::array<char, Size>& value) {
  for (const auto* byte = reinterpret_cast<const unsigned char*>(value.data()); *byte != 0; ++byte) {
    if (*byte < 32 || *byte == 127) {
      return false;
    }
  }
  return true;
}

bool validConfig(const DeviceConfig& config) {
  return isHttps(config.endpoint) && isPem(config.ca_pem) && safeText(config.ssid) &&
         safeText(config.wifi_password) && safeText(config.endpoint) &&
         safeText(config.device_id) && safeText(config.device_token) &&
         safeText(config.ntp_server) &&
         std::strpbrk(config.ntp_server.data(), " /:@") == nullptr;
}

template <std::size_t Size>
bool readField(const std::uint8_t* blob, std::size_t payload_end, std::size_t& offset,
               std::array<char, Size>& output, bool allow_empty = false) {
  if (offset + 2 > payload_end) {
    return false;
  }
  const auto length = readU16(blob + offset);
  offset += 2;
  if ((!allow_empty && length == 0) || length >= Size || offset + length > payload_end ||
      std::memchr(blob + offset, 0, length) != nullptr) {
    return false;
  }
  output.fill('\0');
  std::memcpy(output.data(), blob + offset, length);
  offset += length;
  return true;
}

bool decodeBlob(const std::uint8_t* blob, std::size_t length, DeviceConfig* config) {
  if (blob == nullptr || length < kMagic.size() + 7 * 2 + 4 ||
      length > max_config_blob_bytes ||
      !std::equal(kMagic.begin(), kMagic.end(), blob)) {
    return false;
  }
  const auto payload_end = length - 4;
  if (readU32(blob + payload_end) != crc32(blob, payload_end)) {
    return false;
  }
  auto* next = new (std::nothrow) DeviceConfig;
  if (next == nullptr) {
    return false;
  }
  std::size_t offset = kMagic.size();
  const bool decoded =
      readField(blob, payload_end, offset, next->ssid) &&
      readField(blob, payload_end, offset, next->wifi_password, true) &&
      readField(blob, payload_end, offset, next->endpoint) &&
      readField(blob, payload_end, offset, next->ca_pem) &&
      readField(blob, payload_end, offset, next->device_id) &&
      readField(blob, payload_end, offset, next->device_token) &&
      readField(blob, payload_end, offset, next->ntp_server) && offset == payload_end &&
      validConfig(*next);
  if (decoded && config != nullptr) {
    *config = *next;
  }
  delete next;
  return decoded;
}

bool storeBlob(const std::uint8_t* blob, std::size_t length) {
  if (!decodeBlob(blob, length, nullptr)) {
    return false;
  }
  Preferences preferences;
  if (!preferences.begin("opsglyph", false)) {
    return false;
  }
  const bool stored = preferences.putBytes(kBlobKey, blob, length) == length;
  const auto stored_length = preferences.getBytesLength(kBlobKey);
  auto* verify = stored && stored_length == length ? new (std::nothrow) std::uint8_t[length] : nullptr;
  const bool verified = verify != nullptr && preferences.getBytes(kBlobKey, verify, length) == length &&
                        std::memcmp(blob, verify, length) == 0;
  delete[] verify;
  preferences.end();
  return stored && verified;
}

bool loadLegacy(Preferences& preferences, DeviceConfig& config) {
  auto* next = new (std::nothrow) DeviceConfig;
  if (next == nullptr) {
    return false;
  }
  const bool valid =
      preferences.getBool("ready", false) && readBounded(preferences, "ssid", next->ssid) &&
      readBounded(preferences, "wifi_pass", next->wifi_password, true) &&
      readBounded(preferences, "endpoint", next->endpoint) &&
      readBounded(preferences, "ca_pem", next->ca_pem) &&
      readBounded(preferences, "device_id", next->device_id) &&
      readBounded(preferences, "device_token", next->device_token) &&
      readBounded(preferences, "ntp_server", next->ntp_server) && validConfig(*next);
  if (valid) {
    config = *next;
  }
  delete next;
  return valid;
}

}  // namespace

bool loadDeviceConfig(DeviceConfig& config) {
  Preferences preferences;
  if (!preferences.begin("opsglyph", true)) {
    preferences.end();
    return false;
  }
  if (preferences.isKey(kBlobKey)) {
    const auto blob_length = preferences.getBytesLength(kBlobKey);
    if (blob_length == 0) {
      preferences.end();
      return false;
    }
    if (blob_length > max_config_blob_bytes) {
      preferences.end();
      return false;
    }
    auto* blob = new (std::nothrow) std::uint8_t[blob_length];
    const bool valid = blob != nullptr &&
                       preferences.getBytes(kBlobKey, blob, blob_length) == blob_length &&
                       decodeBlob(blob, blob_length, &config);
    delete[] blob;
    preferences.end();
    return valid;
  }
  const bool valid = loadLegacy(preferences, config);
  preferences.end();
  return valid;
}

bool ProvisioningSession::consume(std::uint8_t byte, Print& output, const char* chip_model,
                                  std::uint32_t flash_bytes) {
  last_activity_ms_ = millis();
  if (state_ == State::blob) {
    blob_[received_size_++] = byte;
    if (received_size_ == expected_size_) {
      const bool valid_transport = crc32(blob_, expected_size_) == expected_crc_;
      const bool stored = valid_transport && storeBlob(blob_, expected_size_);
      output.println(stored ? "OPSGlyph PROVISION STORED 1 reboot-required" :
                              "OPSGlyph PROVISION ERROR 1 invalid-or-write-failed");
      reset();
    }
    return true;
  }

  if (state_ == State::idle) {
    if (byte != 'O') {
      return false;
    }
    state_ = State::command;
    command_size_ = 0;
  }
  if (byte == '\r') {
    return true;
  }
  if (byte == '\n') {
    command_[command_size_] = '\0';
    processCommand(output, chip_model, flash_bytes);
    return true;
  }
  if (command_size_ + 1 >= command_.size()) {
    output.println("OPSGlyph PROVISION ERROR 1 command-too-long");
    reset();
    return true;
  }
  command_[command_size_++] = static_cast<char>(byte);
  return true;
}

void ProvisioningSession::tick(Print& output) {
  if ((state_ != State::idle || identified_) && millis() - last_activity_ms_ > 10'000) {
    output.println("OPSGlyph PROVISION ERROR 1 timeout");
    reset();
  }
}

void ProvisioningSession::processCommand(Print& output, const char* chip_model,
                                         std::uint32_t flash_bytes) {
  if (std::strcmp(command_.data(), "OPSGlyph PROVISION HELLO 1") == 0) {
    identified_ = true;
    output.print("OPSGlyph PROVISION ID 1 product=OpsGlyph chip=");
    output.print(chip_model);
    output.print(" flash=");
    output.println(flash_bytes);
    state_ = State::idle;
    command_size_ = 0;
    return;
  }

  unsigned long length = 0;
  unsigned long checksum = 0;
  char extra = '\0';
  const int fields = std::sscanf(command_.data(), "OPSGlyph PROVISION WRITE 1 %lu %lx %c",
                                 &length, &checksum, &extra);
  if (!identified_ || fields != 2 || length == 0 || length > max_config_blob_bytes) {
    output.println("OPSGlyph PROVISION ERROR 1 rejected");
    reset();
    return;
  }
  blob_ = new (std::nothrow) std::uint8_t[length];
  if (blob_ == nullptr) {
    output.println("OPSGlyph PROVISION ERROR 1 allocation-failed");
    reset();
    return;
  }
  expected_size_ = length;
  received_size_ = 0;
  expected_crc_ = checksum;
  state_ = State::blob;
  output.print("OPSGlyph PROVISION READY 1 ");
  output.println(length);
}

void ProvisioningSession::reset() {
  delete[] blob_;
  blob_ = nullptr;
  state_ = State::idle;
  command_size_ = 0;
  expected_size_ = 0;
  received_size_ = 0;
  expected_crc_ = 0;
  identified_ = false;
}

}  // namespace opsglyph
