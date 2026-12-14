#include <Arduino.h>
#include <LovyanGFX.hpp>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lvgl.h>

#include <array>
#include <cstdint>
#include <new>
#include <optional>

#include "model/demo_replay.hpp"
#include "net/device_poller.hpp"
#include "net/provisioning.hpp"
#include "opsglyph_demo_fixtures.hpp"
#include "ui/overview.hpp"

namespace {

constexpr int32_t kDisplayWidth = 480;
constexpr int32_t kDisplayHeight = 320;
constexpr int32_t kRenderLines = 20;
constexpr uint32_t kSpiWriteHz = 10'000'000;
constexpr uint32_t kI2cHz = 100'000;

class OpsGlyphDisplay final : public lgfx::LGFX_Device {
 public:
  OpsGlyphDisplay() {
    auto busConfig = bus_.config();
    busConfig.spi_host = VSPI_HOST;
    busConfig.spi_mode = 0;
    busConfig.freq_write = kSpiWriteHz;
    busConfig.freq_read = 5'000'000;
    busConfig.spi_3wire = false;
    busConfig.use_lock = true;
    busConfig.dma_channel = 1;
    busConfig.pin_sclk = 18;
    busConfig.pin_mosi = 23;
    busConfig.pin_miso = 19;
    busConfig.pin_dc = 27;
    bus_.config(busConfig);
    panel_.setBus(&bus_);

    auto panelConfig = panel_.config();
    panelConfig.pin_cs = 13;
    panelConfig.pin_rst = 26;
    panelConfig.pin_busy = -1;
    panelConfig.memory_width = 320;
    panelConfig.memory_height = 480;
    panelConfig.panel_width = 320;
    panelConfig.panel_height = 480;
    panelConfig.offset_x = 0;
    panelConfig.offset_y = 0;
    panelConfig.offset_rotation = 0;
    panelConfig.readable = false;
    panelConfig.invert = true;
    panelConfig.rgb_order = false;
    panelConfig.dlen_16bit = false;
    panelConfig.bus_shared = false;
    panel_.config(panelConfig);

    auto lightConfig = light_.config();
    lightConfig.pin_bl = 25;
    lightConfig.invert = false;
    lightConfig.freq = 1'200;
    lightConfig.pwm_channel = 7;
    light_.config(lightConfig);
    panel_.setLight(&light_);

    auto touchConfig = touch_.config();
    touchConfig.x_min = 0;
    touchConfig.x_max = 319;
    touchConfig.y_min = 0;
    touchConfig.y_max = 479;
    touchConfig.pin_int = 33;
    touchConfig.pin_rst = 32;
    touchConfig.bus_shared = false;
    touchConfig.offset_rotation = 0;
    touchConfig.i2c_port = 0;
    touchConfig.pin_sda = 21;
    touchConfig.pin_scl = 22;
    touchConfig.i2c_addr = 0x5D;
    touchConfig.freq = kI2cHz;
    touch_.config(touchConfig);
    panel_.setTouch(&touch_);

    setPanel(&panel_);
  }

 private:
  lgfx::Bus_SPI bus_;
  lgfx::Panel_ST7796 panel_;
  lgfx::Light_PWM light_;
  lgfx::Touch_GT911 touch_;
};

OpsGlyphDisplay display;
uint16_t* renderBuffer = nullptr;

enum class AppMode : uint8_t { hardware_error, diagnostic, touch_test, lvgl };

AppMode appMode = AppMode::hardware_error;
lv_display_t* lvDisplay = nullptr;
uint32_t lastLvTickMs = 0;
uint32_t lastMetricsMs = 0;
uint32_t flushCount = 0;
uint64_t totalFlushUs = 0;
uint32_t maxFlushUs = 0;
uint16_t matchedTouchTargets = 0;
bool touchWasDown = false;
opsglyph::Overview* overviewUi = nullptr;
opsglyph::DemoReplay demoReplay;
opsglyph::DevicePoller devicePoller;
opsglyph::ProvisioningSession provisioningSession;
opsglyph::SnapshotState networkState;
uint64_t lastNetworkRenderMs = 0;
opsglyph::LinkIssue linkIssue = opsglyph::LinkIssue::unconfigured;
opsglyph::DisplaySettings displaySettings;
constexpr const char* kDisplayKey = "display_v1";

void loadDisplaySettings() {
  Preferences storage;
  if (storage.begin("opsglyph", true)) {
    displaySettings = opsglyph::DisplaySettings(storage.getUChar(kDisplayKey, displaySettings.encoded()));
    storage.end();
  }
  display.setBrightness(displaySettings.brightness());
}

// Keep PWM and NVS access outside LVGL callbacks. Coalesce taps into one write.
void updateDisplaySettings(uint32_t nowMs) {
  static auto persisted = displaySettings.encoded();
  static uint32_t changedMs = 0;
  static bool pending = false;
  static bool failed = false;
  static std::optional<uint32_t> lastSampleMs;
  static auto lastIssue = linkIssue;
  const auto next = overviewUi->display_settings();
  if (next.encoded() != displaySettings.encoded()) {
    displaySettings = next;
    display.setBrightness(next.brightness());
    changedMs = nowMs;
    pending = next.encoded() != persisted;
    failed = false;
    lastSampleMs.reset();
  }
  if (pending && nowMs - changedMs >= 1'000) {
    pending = false;
    Preferences storage;
    failed = !storage.begin("opsglyph", false) ||
             storage.putUChar(kDisplayKey, next.encoded()) != 1 ||
             storage.getUChar(kDisplayKey, 255) != next.encoded();
    storage.end();
    if (!failed) persisted = next.encoded();
    lastSampleMs.reset();
  }
  if (!lastSampleMs || linkIssue != lastIssue || nowMs - *lastSampleMs >= 1'000) {
    lastSampleMs = nowMs;
    lastIssue = linkIssue;
    const auto heap = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    overviewUi->update_device({static_cast<uint64_t>(esp_timer_get_time()) / 1'000'000,
                               heap, linkIssue, failed});
  }
}

struct TouchTarget {
  int16_t x;
  int16_t y;
};

constexpr std::array<TouchTarget, 9> kTouchTargets{{
    {24, 24}, {240, 24}, {455, 24},
    {24, 160}, {240, 160}, {455, 160},
    {24, 295}, {240, 295}, {455, 295},
}};

void printMemoryAndTiming(const char* phase) {
  const uint32_t averageFlushUs = flushCount == 0 ? 0 : totalFlushUs / flushCount;
  constexpr uint32_t internal8Bit = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  Serial.printf(
      "METRIC phase=%s heap_internal_free=%lu heap_internal_min=%lu "
      "heap_internal_largest=%lu stack_bytes=%u flush_count=%lu "
      "flush_avg_us=%lu flush_max_us=%lu net_stack_bytes=%lu\n",
      phase, static_cast<unsigned long>(heap_caps_get_free_size(internal8Bit)),
      static_cast<unsigned long>(heap_caps_get_minimum_free_size(internal8Bit)),
      static_cast<unsigned long>(heap_caps_get_largest_free_block(internal8Bit)),
      static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)),
      static_cast<unsigned long>(flushCount), static_cast<unsigned long>(averageFlushUs),
      static_cast<unsigned long>(maxFlushUs),
      static_cast<unsigned long>(devicePoller.stackHighWaterBytes()));
}

void drawCross(int32_t x, int32_t y, uint16_t color) {
  display.drawLine(x - 8, y, x + 8, y, color);
  display.drawLine(x, y - 8, x, y + 8, color);
  display.drawCircle(x, y, 11, color);
}

void drawTouchTargets() {
  display.fillScreen(TFT_BLACK);
  display.setTextColor(TFT_WHITE, TFT_BLACK);
  display.setTextSize(1);
  display.setCursor(135, 4);
  display.print("TOUCH EACH TARGET - SERIAL: l=LVGL");
  for (size_t index = 0; index < kTouchTargets.size(); ++index) {
    const auto& target = kTouchTargets[index];
    const uint16_t color = (matchedTouchTargets & (1U << index)) != 0 ? TFT_GREEN : TFT_CYAN;
    drawCross(target.x, target.y, color);
  }
}

void runLcdDiagnostic() {
  constexpr std::array<uint16_t, 3> colors{TFT_RED, TFT_GREEN, TFT_BLUE};
  constexpr std::array<const char*, 3> names{"RED", "GREEN", "BLUE"};

  for (size_t index = 0; index < colors.size(); ++index) {
    const uint32_t startedUs = micros();
    display.fillScreen(colors[index]);
    const uint32_t elapsedUs = micros() - startedUs;
    Serial.printf("LCD fill=%s elapsed_us=%lu\n", names[index],
                  static_cast<unsigned long>(elapsedUs));
    delay(350);
  }

  display.fillScreen(TFT_BLACK);
  for (int32_t x = 0; x < kDisplayWidth; x += 40) {
    display.drawFastVLine(x, 0, kDisplayHeight, TFT_DARKGREY);
  }
  for (int32_t y = 0; y < kDisplayHeight; y += 40) {
    display.drawFastHLine(0, y, kDisplayWidth, TFT_DARKGREY);
  }
  display.drawRect(0, 0, kDisplayWidth, kDisplayHeight, TFT_WHITE);
  display.setTextColor(TFT_WHITE, TFT_BLACK);
  display.setTextSize(2);
  display.setCursor(94, 146);
  display.print("480x320 SPI 10 MHz");
  printMemoryAndTiming("lcd-diagnostic");
}

void updateTouchTest() {
  uint16_t x = 0;
  uint16_t y = 0;
  const bool touching = display.getTouch(&x, &y) != 0;
  if (!touching) {
    touchWasDown = false;
    return;
  }
  if (touchWasDown) {
    return;
  }
  touchWasDown = true;

  int32_t bestDistanceSquared = INT32_MAX;
  size_t bestIndex = 0;
  for (size_t index = 0; index < kTouchTargets.size(); ++index) {
    const int32_t dx = static_cast<int32_t>(x) - kTouchTargets[index].x;
    const int32_t dy = static_cast<int32_t>(y) - kTouchTargets[index].y;
    const int32_t distanceSquared = dx * dx + dy * dy;
    if (distanceSquared < bestDistanceSquared) {
      bestDistanceSquared = distanceSquared;
      bestIndex = index;
    }
  }

  const bool matched = bestDistanceSquared <= 30 * 30;
  if (matched) {
    const uint16_t targetBit = static_cast<uint16_t>(1U << bestIndex);
    if ((matchedTouchTargets & targetBit) == 0) {
      matchedTouchTargets |= targetBit;
      drawCross(kTouchTargets[bestIndex].x, kTouchTargets[bestIndex].y, TFT_GREEN);
    }
  }
  Serial.printf("TOUCH x=%u y=%u nearest=%u matched=%s mask=0x%03x\n", x, y,
                static_cast<unsigned>(bestIndex + 1), matched ? "yes" : "no",
                matchedTouchTargets);
  if (matchedTouchTargets == 0x01FF) {
    Serial.println("TOUCH result=PASS targets=9/9");
    printMemoryAndTiming("touch-9-point");
  }
}

void flushLvgl(lv_display_t* lvDisplayHandle, const lv_area_t* area, uint8_t* pixels) {
  const int32_t width = area->x2 - area->x1 + 1;
  const int32_t height = area->y2 - area->y1 + 1;
  const uint32_t startedUs = micros();

  display.startWrite();
  display.pushImage(area->x1, area->y1, width, height,
                    reinterpret_cast<const uint16_t*>(pixels));
  display.endWrite();

  const uint32_t elapsedUs = micros() - startedUs;
  ++flushCount;
  totalFlushUs += elapsedUs;
  if (elapsedUs > maxFlushUs) {
    maxFlushUs = elapsedUs;
  }
  lv_display_flush_ready(lvDisplayHandle);
}

void readLvglTouch(lv_indev_t*, lv_indev_data_t* data) {
  uint16_t x = 0;
  uint16_t y = 0;
  if (display.getTouch(&x, &y) != 0) {
    data->state = LV_INDEV_STATE_PRESSED;
    data->point.x = x;
    data->point.y = y;
  } else {
    data->state = LV_INDEV_STATE_RELEASED;
  }
}

void startLvgl(const opsglyph::Snapshot* demoSnapshot = nullptr) {
  if (appMode == AppMode::hardware_error || appMode == AppMode::lvgl) {
    return;
  }

  Serial.printf("MODE entering=lvgl render=partial buffer_lines=%ld\n", static_cast<long>(kRenderLines));
  if (renderBuffer == nullptr) {
    renderBuffer = static_cast<uint16_t*>(heap_caps_malloc(
        kDisplayWidth * kRenderLines * sizeof(uint16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  }
  if (renderBuffer == nullptr) {
    Serial.println("ERROR LVGL render buffer allocation failed");
    return;
  }
  lv_init();
  lvDisplay = lv_display_create(kDisplayWidth, kDisplayHeight);
  if (lvDisplay == nullptr) {
    Serial.println("ERROR lv_display_create failed");
    lv_deinit();
    return;
  }
  lv_display_set_color_format(lvDisplay, LV_COLOR_FORMAT_RGB565);
  lv_display_set_buffers(lvDisplay, renderBuffer, nullptr,
                         kDisplayWidth * kRenderLines * sizeof(uint16_t),
                         LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(lvDisplay, flushLvgl);

  lv_indev_t* touchInput = lv_indev_create();
  if (touchInput == nullptr) {
    Serial.println("ERROR lv_indev_create failed");
    lv_deinit();
    lvDisplay = nullptr;
    return;
  }
  lv_indev_set_type(touchInput, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(touchInput, readLvglTouch);
  lv_indev_set_display(touchInput, lvDisplay);

  static opsglyph::Overview overview(lv_screen_active(), nullptr, displaySettings);
  overviewUi = &overview;
  updateDisplaySettings(millis());
  if (demoSnapshot != nullptr) {
    overview.show(*demoSnapshot);
  }

  appMode = AppMode::lvgl;
  lastLvTickMs = millis();
  lastMetricsMs = lastLvTickMs;
  lv_timer_handler();
  printMemoryAndTiming("lvgl-start");
}

uint64_t monotonicMs() {
  return static_cast<uint64_t>(esp_timer_get_time()) / 1'000;
}

void updateNetworkView(uint64_t nowMs) {
  if (overviewUi == nullptr) {
    return;
  }
  overviewUi->show(networkState.snapshot(),
                   {networkState.online(), networkState.stale(nowMs),
                    networkState.age_seconds(nowMs), networkState.has_snapshot(), false,
                    networkState.projects_age_seconds(nowMs)});
  lastNetworkRenderMs = nowMs;
}

template <std::size_t Size>
std::string_view embeddedFixture(const unsigned char (&bytes)[Size]) {
  return {reinterpret_cast<const char*>(bytes), Size};
}

void advanceDemo() {
  if (appMode == AppMode::hardware_error) {
    return;
  }
  if (devicePoller.active()) {
    Serial.println("DEMO refused reason=network-poller-active");
    return;
  }

  const opsglyph::DemoReplay::Fixtures fixtures{
      embeddedFixture(opsglyph::demo_fixtures::healthy),
      embeddedFixture(opsglyph::demo_fixtures::incident),
      embeddedFixture(opsglyph::demo_fixtures::recovered),
  };
  auto next = demoReplay;
  opsglyph::Snapshot snapshot;
  if (!next.advance(fixtures, snapshot)) {
    Serial.println("DEMO rejected reason=invalid-fixture");
    return;
  }
  if (appMode == AppMode::lvgl) {
    overviewUi->show(snapshot);
  } else {
    startLvgl(&snapshot);
  }
  if (appMode == AppMode::lvgl) {
    demoReplay = next;
    Serial.printf("DEMO sequence=%llu\n", static_cast<unsigned long long>(snapshot.sequence));
  }
}

void consumeNetwork(uint64_t nowMs) {
  opsglyph::PollEvent event;
  if (!devicePoller.takeLatest(event)) {
    if (nowMs - lastNetworkRenderMs >= 1'000) {
      updateNetworkView(nowMs);
    }
    return;
  }

  if (event.result.retry_reason) {
    const auto reason = *event.result.retry_reason;
    Serial.printf("NETWORK retry=1 reason=%s\n",
                  reason == opsglyph::PollEventKind::transport_interrupted ? "connection" :
                  reason == opsglyph::PollEventKind::body_timeout ? "body-timeout" : "body-incomplete");
  }
  switch (event.result.kind) {
    case opsglyph::PollEventKind::updated:
      linkIssue = opsglyph::LinkIssue::none;
      networkState.accept_snapshot(event.snapshot, event.received_ms, event.project_age_s);
      Serial.printf("NETWORK state=updated sequence=%llu projects=%u\n",
                    static_cast<unsigned long long>(event.snapshot.sequence),
                    static_cast<unsigned>(event.snapshot.project_count));
      break;
    case opsglyph::PollEventKind::not_modified:
      linkIssue = networkState.has_snapshot() ? opsglyph::LinkIssue::none : opsglyph::LinkIssue::response;
      Serial.println(networkState.confirm_not_modified() ? "NETWORK state=not-modified" :
                                                    "NETWORK state=rejected reason=empty-cache");
      break;
    case opsglyph::PollEventKind::wifi_unavailable:
      linkIssue = opsglyph::LinkIssue::wifi;
      networkState.mark_offline();
      Serial.println("NETWORK state=offline reason=wifi");
      break;
    case opsglyph::PollEventKind::clock_invalid:
      linkIssue = opsglyph::LinkIssue::clock;
      networkState.mark_offline();
      Serial.println("NETWORK state=offline reason=clock-invalid");
      break;
    case opsglyph::PollEventKind::body_timeout:
    case opsglyph::PollEventKind::body_incomplete:
    case opsglyph::PollEventKind::body_too_large:
      linkIssue = opsglyph::LinkIssue::body;
      networkState.mark_offline();
      Serial.printf("NETWORK state=offline reason=%s\n",
                    event.result.kind == opsglyph::PollEventKind::body_timeout ? "body-timeout" :
                    event.result.kind == opsglyph::PollEventKind::body_incomplete ? "body-incomplete" :
                                                                                 "body-too-large");
      break;
    case opsglyph::PollEventKind::response_rejected:
      linkIssue = opsglyph::LinkIssue::response;
      networkState.mark_offline();
      Serial.println("NETWORK state=offline reason=response-rejected");
      break;
    case opsglyph::PollEventKind::transport_interrupted:
    case opsglyph::PollEventKind::offline:
      linkIssue = opsglyph::LinkIssue::transport;
      networkState.mark_offline();
      Serial.println("NETWORK state=offline reason=connection");
      break;
  }
  updateNetworkView(nowMs);
}

void startProvisionedNetwork(bool displayReady) {
  auto* deviceConfig = new (std::nothrow) opsglyph::DeviceConfig;
  if (deviceConfig == nullptr) {
    linkIssue = opsglyph::LinkIssue::worker;
    Serial.println("NETWORK state=offline reason=config-allocation");
    return;
  }
  if (opsglyph::loadDeviceConfig(*deviceConfig)) {
    linkIssue = opsglyph::LinkIssue::starting;
    Serial.println("NETWORK provisioning=valid secrets=redacted");
    if (displayReady) {
      startLvgl();
    }
    if (!devicePoller.start(*deviceConfig)) {
      linkIssue = opsglyph::LinkIssue::worker;
      Serial.println("NETWORK state=offline reason=worker-start");
    }
  }
  delete deviceConfig;
}

void printCommands() {
  Serial.println("COMMANDS r=RGB/grid t=9-point-touch l=LVGL d=advance-local-DEMO m=metrics");
}

void handleSerial() {
  provisioningSession.tick(Serial);
  while (Serial.available() > 0) {
    const auto byte = static_cast<std::uint8_t>(Serial.read());
    if (provisioningSession.consume(byte, Serial, ESP.getChipModel(), ESP.getFlashChipSize())) {
      continue;
    }
    switch (byte) {
      case 'r':
      case 'R':
        if (appMode != AppMode::hardware_error && appMode != AppMode::lvgl) {
          appMode = AppMode::diagnostic;
          runLcdDiagnostic();
        }
        break;
      case 't':
      case 'T':
        if (appMode != AppMode::hardware_error && appMode != AppMode::lvgl) {
          appMode = AppMode::touch_test;
          matchedTouchTargets = 0;
          touchWasDown = false;
          drawTouchTargets();
          Serial.println("MODE entering=touch-test targets=9 i2c_hz=100000 addresses=0x5d|0x14");
        }
        break;
      case 'l':
      case 'L':
        if (demoReplay.active()) {
          demoReplay.reset();
          updateNetworkView(monotonicMs());
        } else {
          startLvgl();
        }
        break;
      case 'd':
      case 'D':
        advanceDemo();
        break;
      case 'm':
      case 'M':
        printMemoryAndTiming("manual");
        break;
      case '\r':
      case '\n':
        break;
      default:
        printCommands();
        break;
    }
  }
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(250);
  Serial.println("OpsGlyph classic ESP32 display");
  Serial.printf(
      "BOARD chip=%s revision=%u cores=%u cpu_mhz=%lu flash_bytes=%lu "
      "sketch_bytes=%lu sketch_free_bytes=%lu reset_reason=%d idf=%s\n",
      ESP.getChipModel(), static_cast<unsigned>(ESP.getChipRevision()),
      static_cast<unsigned>(ESP.getChipCores()),
      static_cast<unsigned long>(ESP.getCpuFreqMHz()),
      static_cast<unsigned long>(ESP.getFlashChipSize()),
      static_cast<unsigned long>(ESP.getSketchSize()),
      static_cast<unsigned long>(ESP.getFreeSketchSpace()),
      static_cast<int>(esp_reset_reason()), esp_get_idf_version());

  const bool initialized = display.init();
  display.setRotation(1);
  loadDisplaySettings();
  display.setSwapBytes(true);
  Serial.printf("LCD init=%s width=%ld height=%ld spi_hz=%lu i2c_hz=%lu\n",
                initialized ? "ok" : "failed", static_cast<long>(display.width()),
                static_cast<long>(display.height()), static_cast<unsigned long>(kSpiWriteHz),
                static_cast<unsigned long>(kI2cHz));
  Serial.println("LCD flush=synchronous dma_source_buffer=disabled fallback=measured-blocking-push");
  if (!initialized) {
    Serial.println("ERROR display/touch initialization failed; keep power off and verify revision/pin 1/wiring");
    printMemoryAndTiming("hardware-error");
    startProvisionedNetwork(false);
    return;
  }

  appMode = AppMode::diagnostic;
  Serial.println("TOUCH driver=LovyanGFX_GT911 addresses=0x5d|0x14 product_id=not-exposed");
  runLcdDiagnostic();
  startProvisionedNetwork(true);
  printCommands();
  if (appMode != AppMode::lvgl) {
    Serial.println("MODE waiting=serial-command send 't' for touch, 'l' for LVGL or 'd' for DEMO");
  }
}

void loop() {
  handleSerial();
  if (devicePoller.active()) {
    consumeNetwork(monotonicMs());
  }

  if (appMode == AppMode::touch_test) {
    updateTouchTest();
    delay(5);
    return;
  }

  if (appMode == AppMode::lvgl) {
    const uint32_t nowMs = millis();
    const uint32_t elapsedMs = nowMs - lastLvTickMs;
    if (elapsedMs > 0) {
      lv_tick_inc(elapsedMs);
      lastLvTickMs = nowMs;
    }
    lv_timer_handler();
    updateDisplaySettings(nowMs);
    if (nowMs - lastMetricsMs >= 5'000) {
      printMemoryAndTiming("lvgl-running");
      lastMetricsMs = nowMs;
    }
    delay(5);
    return;
  }

  delay(10);
}
