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

bool readBoundedBody(HTTPClient& request, std::array<char, max_snapshot_bytes + 1>& body,
                     std::size_t& size, std::uint32_t request_started_ms) {
  const auto declared = request.getSize();
  if (declared > static_cast<int>(max_snapshot_bytes)) {
    return false;
  }
  auto* stream = request.getStreamPtr();
  if (stream == nullptr) {
    return false;
  }
  size = 0;
  while ((request.connected() || stream->available() > 0) &&
         millis() - request_started_ms < kRequestDeadlineMs) {
    if (declared >= 0 && size == static_cast<std::size_t>(declared)) {
      break;
    }
    const auto available = stream->available();
    if (available <= 0) {
      vTaskDelay(pdMS_TO_TICKS(1));
      continue;
    }
    if (size == max_snapshot_bytes) {
      return false;
    }
    const auto limit = declared >= 0 ? static_cast<std::size_t>(declared) : max_snapshot_bytes;
    const auto capacity = limit - size;
    const auto chunk = std::min<std::size_t>(static_cast<std::size_t>(available), capacity);
    const auto received = stream->readBytes(reinterpret_cast<std::uint8_t*>(body.data() + size), chunk);
    if (received == 0) {
      return false;
    }
    size += received;
  }
  if ((declared >= 0 && size != static_cast<std::size_t>(declared)) ||
      (request.connected() && millis() - request_started_ms >= kRequestDeadlineMs)) {
    return false;
  }
  body[size] = '\0';
  return size > 0;
}

void fetch(const DeviceConfig& config, String& etag,
           std::array<char, max_snapshot_bytes + 1>& body, PollEvent& event) {
  event.received_ms = monotonicMs();
  std::size_t size = 0;
  bool body_ready = false;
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
      return;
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
    if (status == HTTP_CODE_NOT_MODIFIED) {
      if (!etag.isEmpty() && request.header("ETag") == etag) {
        event.kind = PollEventKind::not_modified;
      } else {
        etag = "";
        event.kind = PollEventKind::response_rejected;
      }
    } else if (status == HTTP_CODE_OK) {
      body_ready = millis() - request_started_ms < kRequestDeadlineMs &&
                   readBoundedBody(request, body, size, request_started_ms);
      if (body_ready) {
        const auto project_age = request.header("X-OpsGlyph-Project-Age");
        event.project_age_s = project_age_from_header({project_age.c_str(), project_age.length()});
        response_etag = request.header("ETag");
      } else {
        event.kind = PollEventKind::body_rejected;
      }
    }
    request.end();
  }

  // Release the TLS buffers before deserializing the response into the poll event.
  if (body_ready) {
    if (parse_snapshot(std::string_view(body.data(), size), event.snapshot)) {
      event.kind = PollEventKind::updated;
      if (response_etag.length() <= 256 && response_etag.indexOf('\r') < 0 &&
          response_etag.indexOf('\n') < 0) {
        etag = std::move(response_etag);
      } else {
        etag = "";
      }
      const auto request_ms = millis() - request_started_ms + 1U;
      event.project_age_s = project_age_at_receipt(event.project_age_s, request_ms);
    } else {
      event.kind = PollEventKind::response_rejected;
    }
  }
  event.received_ms = monotonicMs();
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
      event.kind = PollEventKind::wifi_unavailable;
    } else if (!ensureTrustedClock(storage_->config)) {
      event.kind = PollEventKind::clock_invalid;
    } else {
      fetch(storage_->config, etag, storage_->body, event);
    }
    publish(event);
    const bool connected = event.kind == PollEventKind::updated ||
                           event.kind == PollEventKind::not_modified;
    const auto delay_ms = connected ? kPollMs : backoff_ms;
    backoff_ms = connected ? kPollMs : std::min(backoff_ms * 2, kMaximumBackoffMs);
    vTaskDelay(pdMS_TO_TICKS(delay_ms));
    if (event.kind == PollEventKind::updated) {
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
