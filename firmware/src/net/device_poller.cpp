#include "net/device_poller.hpp"

#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_timer.h>

#include <algorithm>
#include <array>
#include <ctime>
#include <new>
#include <string_view>
#include <utility>

namespace opsglyph {
namespace {

constexpr std::uint32_t kPollMs = 5'000;
constexpr std::uint32_t kMaximumBackoffMs = 60'000;
constexpr std::uint32_t kWifiDeadlineMs = 10'000;
constexpr std::uint32_t kClockDeadlineMs = 12'000;
constexpr std::uint32_t kRequestDeadlineMs = 3'000;
constexpr std::time_t kMinimumTrustedTime = 1'704'067'200;  // 2024-01-01 UTC.

std::uint64_t monotonicMs() {
  return static_cast<std::uint64_t>(esp_timer_get_time()) / 1'000;
}

bool waitForWifi(const DeviceConfig& config) {
  if (WiFi.status() == WL_CONNECTED) {
    return true;
  }
  WiFi.mode(WIFI_STA);
  WiFi.begin(config.ssid.data(), config.wifi_password.data());
  const auto started = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - started < kWifiDeadlineMs) {
    vTaskDelay(pdMS_TO_TICKS(100));
  }
  return WiFi.status() == WL_CONNECTED;
}

bool ensureTrustedClock(const DeviceConfig& config) {
  if (std::time(nullptr) >= kMinimumTrustedTime) {
    return true;
  }
  configTime(0, 0, config.ntp_server.data());
  const auto started = millis();
  while (std::time(nullptr) < kMinimumTrustedTime && millis() - started < kClockDeadlineMs) {
    vTaskDelay(pdMS_TO_TICKS(100));
  }
  return std::time(nullptr) >= kMinimumTrustedTime;
}

std::optional<PollEventKind> readBoundedBody(HTTPClient& request,
    std::array<char, max_snapshot_bytes + 1>& body, std::size_t& size,
    std::uint32_t request_started_ms) {
  const auto declared = request.getSize();
  if (declared > static_cast<int>(max_snapshot_bytes)) {
    return PollEventKind::body_too_large;
  }
  const auto expired = [&] { return millis() - request_started_ms >= kRequestDeadlineMs; };
  if (expired()) return PollEventKind::body_timeout;
  auto* stream = request.getStreamPtr();
  if (stream == nullptr) return PollEventKind::body_incomplete;
  size = 0;
  while (request.connected() || stream->available() > 0) {
    if (declared >= 0 && size == static_cast<std::size_t>(declared)) break;
    if (expired()) return PollEventKind::body_timeout;
    const auto available = stream->available();
    if (available <= 0) {
      vTaskDelay(pdMS_TO_TICKS(1));
      continue;
    }
    if (size == max_snapshot_bytes) return PollEventKind::body_too_large;
    const auto limit = declared >= 0 ? static_cast<std::size_t>(declared) : max_snapshot_bytes;
    const auto chunk = std::min<std::size_t>(static_cast<std::size_t>(available), limit - size);
    const auto received = stream->readBytes(reinterpret_cast<std::uint8_t*>(body.data() + size), chunk);
    if (received == 0) return expired() ? PollEventKind::body_timeout : PollEventKind::body_incomplete;
    size += received;
  }
  if (expired()) return PollEventKind::body_timeout;
  if (size == 0 || (declared >= 0 && size != static_cast<std::size_t>(declared))) {
    return PollEventKind::body_incomplete;
  }
  body[size] = '\0';
  return std::nullopt;
}

PollEventKind fetch(const DeviceConfig& config, String& etag,
           std::array<char, max_snapshot_bytes + 1>& body, PollEvent& event) {
  event.received_ms = monotonicMs();
  std::size_t size = 0;
  PollEventKind result = PollEventKind::offline;
  std::uint32_t request_started_ms = 0;
  String response_etag;
  {
    WiFiClientSecure client;
    client.setCACert(config.ca_pem.data());
    client.setHandshakeTimeout(3);
    client.setTimeout(kRequestDeadlineMs);

    HTTPClient request;
    request.setConnectTimeout(1'500);
    request.setTimeout(kRequestDeadlineMs);
    request.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
    request.useHTTP10(true);
    if (!request.begin(client, config.endpoint.data())) {
      return PollEventKind::offline;
    }
    const char* response_headers[] = {"ETag", "X-OpsGlyph-Project-Age"};
    request.collectHeaders(response_headers, std::size(response_headers));
    request.addHeader("Accept", "application/json");
    request.addHeader("Accept-Encoding", "identity");
    request.addHeader("X-OpsGlyph-View", "projects");
    request.addHeader("Authorization", String("Bearer ") + config.device_token.data());
    request.addHeader("X-OpsGlyph-Device", config.device_id.data());
    if (!etag.isEmpty()) {
      request.addHeader("If-None-Match", etag);
    }

    request_started_ms = millis();
    const auto status = request.GET();
    // Only revalidate an established link. The retry clears the ETag, so a
    // persistent connection failure falls back to one attempt per backoff.
    if (!etag.isEmpty() && (status == HTTPC_ERROR_CONNECTION_REFUSED ||
                            status == HTTPC_ERROR_SEND_HEADER_FAILED ||
                            status == HTTPC_ERROR_NOT_CONNECTED ||
                            status == HTTPC_ERROR_CONNECTION_LOST ||
                            status == HTTPC_ERROR_READ_TIMEOUT)) {
      result = PollEventKind::transport_interrupted;
    } else if (status == HTTP_CODE_NOT_MODIFIED) {
      if (!etag.isEmpty() && request.header("ETag") == etag) {
        result = PollEventKind::not_modified;
      } else {
        etag = "";
        result = PollEventKind::response_rejected;
      }
    } else if (status == HTTP_CODE_OK) {
      if (const auto failure = readBoundedBody(request, body, size, request_started_ms)) {
        result = *failure;
      } else {
        result = PollEventKind::updated;
        const auto project_age = request.header("X-OpsGlyph-Project-Age");
        event.project_age_s = project_age_from_header({project_age.c_str(), project_age.length()});
        response_etag = request.header("ETag");
      }
    }
    request.end();
  }

  // Release the TLS buffers before deserializing the response into the poll event.
  if (result == PollEventKind::updated) {
    if (parse_snapshot(std::string_view(body.data(), size), event.snapshot)) {
      if (response_etag.length() <= 256 && response_etag.indexOf('\r') < 0 &&
          response_etag.indexOf('\n') < 0) {
        etag = std::move(response_etag);
      } else {
        etag = "";
      }
      const auto request_ms = millis() - request_started_ms + 1U;
      event.project_age_s = project_age_at_receipt(event.project_age_s, request_ms);
    } else {
      result = PollEventKind::response_rejected;
    }
  }
  event.received_ms = monotonicMs();
  return result;
}

}  // namespace

bool DevicePoller::start(const DeviceConfig& config) {
  if (task_ != nullptr) {
    return true;
  }
  storage_.reset(new (std::nothrow) WorkerStorage);
  if (!storage_) {
    return false;
  }
  storage_->config = config;
  latest_mutex_ = xSemaphoreCreateMutex();
  if (latest_mutex_ == nullptr) {
    storage_.reset();
    return false;
  }
  if (xTaskCreate(taskEntry, "opsglyph-net", 12'288, this, 1, &task_) != pdPASS) {
    vSemaphoreDelete(latest_mutex_);
    latest_mutex_ = nullptr;
    storage_.reset();
    return false;
  }
  return true;
}

bool DevicePoller::takeLatest(PollEvent& event) {
  if (latest_mutex_ == nullptr || xSemaphoreTake(latest_mutex_, 0) != pdTRUE) {
    return false;
  }
  const bool available = has_latest_;
  if (available) {
    event = latest_;
    has_latest_ = false;
  }
  xSemaphoreGive(latest_mutex_);
  return available;
}

std::uint32_t DevicePoller::stackHighWaterBytes() const {
  return task_ == nullptr ? 0 : uxTaskGetStackHighWaterMark(task_);
}

void DevicePoller::taskEntry(void* context) {
  static_cast<DevicePoller*>(context)->run();
}

void DevicePoller::publish(const PollEvent& event) {
  if (xSemaphoreTake(latest_mutex_, portMAX_DELAY) == pdTRUE) {
    latest_ = event;
    has_latest_ = true;
    xSemaphoreGive(latest_mutex_);
  }
}

void DevicePoller::run() {
  String etag;
  std::uint32_t backoff_ms = kPollMs;
  while (true) {
    PollEvent event;
    if (!waitForWifi(storage_->config)) {
      event.result.kind = PollEventKind::wifi_unavailable;
    } else if (!ensureTrustedClock(storage_->config)) {
      event.result.kind = PollEventKind::clock_invalid;
    } else {
      event.result = pollWithRetry([&](bool force_full) {
        if (force_full) etag = "";
        return fetch(storage_->config, etag, storage_->body, event);
      });
    }
    publish(event);
    const bool connected = event.result.kind == PollEventKind::updated ||
                           event.result.kind == PollEventKind::not_modified;
    const auto delay_ms = connected ? kPollMs : backoff_ms;
    backoff_ms = connected ? kPollMs : std::min(backoff_ms * 2, kMaximumBackoffMs);
    vTaskDelay(pdMS_TO_TICKS(delay_ms));
    if (event.result.kind == PollEventKind::updated) {
      // The one-slot handoff can lose an unread 200. Request a full body until it is taken.
      bool delivered = false;
      if (xSemaphoreTake(latest_mutex_, portMAX_DELAY) == pdTRUE) {
        delivered = !has_latest_;
        xSemaphoreGive(latest_mutex_);
      }
      if (!delivered) etag = "";
    }
  }
}

}  // namespace opsglyph
