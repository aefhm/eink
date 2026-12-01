// Hourly R2 picture frame for XIAO ePaper Display Board EE02 and T133A01.
// Input: headerless, 1200x1600, 4 bits/pixel, high nibble first.
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <esp_heap_caps.h>
#include <esp_sleep.h>
#include <esp_attr.h>
#include <driver/gpio.h>
#include <time.h>
#include "config.h"
#include "RootCA.h"
#include <Seeed_GFX.h>
#include "board/boards/XIAO_ePaper_Boards.h"
#include "driver/epaper/Driver_T133A01.h"
#include "panel/Panel_EPaper.h"
#include "panel/configs/Seeed_Panel_Configs.h"

constexpr uint16_t FRAME_WIDTH = 1200;
constexpr uint16_t FRAME_HEIGHT = 1600;
constexpr size_t FRAME_BYTES = static_cast<size_t>(FRAME_WIDTH) * FRAME_HEIGHT / 2;
constexpr uint32_t WIFI_TIMEOUT_MS = 25000;
constexpr uint32_t DOWNLOAD_TIMEOUT_MS = 75000;
static uint8_t *frame = nullptr;
static Seeed_GFX display;
RTC_DATA_ATTR static char displayedETag[128] = {};

static const BoardPinConfig panelPins = Config_XIAO_ePaper_EE02_Board::pins();

static void powerOffPanel() {
  pinMode(panelPins.enable, OUTPUT);
  digitalWrite(panelPins.enable, !panelPins.enableActiveHigh);
  const int pins[] = {panelPins.rst, panelPins.cs, panelPins.cs2,
                      panelPins.dc, panelPins.sclk, panelPins.mosi};
  for (int pin : pins) {
    pinMode(pin, OUTPUT);
    digitalWrite(pin, LOW);
  }
}

static void sleepUntilNextHour() {
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  powerOffPanel();
  // Keep the panel's power gate and reset low throughout deep sleep.
  gpio_hold_en(static_cast<gpio_num_t>(panelPins.enable));
  gpio_hold_en(static_cast<gpio_num_t>(panelPins.rst));
  gpio_deep_sleep_hold_en();
  if (frame) { free(frame); frame = nullptr; }
  // Subtract this wake's work: roughly one hour between wake-ups.
  const uint64_t periodUs = REFRESH_SECONDS * 1000000ULL;
  const uint64_t elapsedUs = static_cast<uint64_t>(millis()) * 1000ULL;
  const uint64_t sleepUs = elapsedUs < periodUs ? periodUs - elapsedUs : periodUs;
  Serial.printf("Sleeping for %llu seconds\n", sleepUs / 1000000ULL);
  esp_sleep_enable_timer_wakeup(sleepUs);
  Serial.flush();
  esp_deep_sleep_start();
}

static bool connectWiFi() {
  if (!strcmp(WIFI_SSID, "YOUR_WIFI_NAME")) {
    Serial.println("Set WIFI_SSID and WIFI_PASSWORD in config.h first.");
    return false;
  }
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  Serial.println("Connecting to Wi-Fi...");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  const uint32_t started = millis();
  while (WiFi.status() != WL_CONNECTED) {
    if (millis() - started >= WIFI_TIMEOUT_MS) {
      Serial.println("Wi-Fi timeout; keeping existing picture.");
      return false;
    }
    delay(100);
  }
  Serial.println("Wi-Fi connected; synchronizing clock...");
  // Certificate verification needs a valid clock. RTC retains time in sleep.
  configTime(0, 0, "pool.ntp.org", "time.cloudflare.com");
  const uint32_t timeStarted = millis();
  while (time(nullptr) < 1704067200) {
    if (millis() - timeStarted >= 15000) {
      Serial.println("Clock sync failed; keeping existing picture.");
      return false;
    }
    delay(100);
  }
  return true;
}

static bool downloadFrame(String &responseETag) {
  WiFiClientSecure tls;
  tls.setCACert(ROOT_CA);
  tls.setHandshakeTimeout(15);
  tls.setTimeout(10000);
  HTTPClient http;
  http.useHTTP10(true);  // Request a length-delimited response, not chunked.
  http.setConnectTimeout(10000);
  http.setTimeout(10000);
  // Use the direct R2 URL; do not follow redirects to another host.
  if (!http.begin(tls, IMAGE_URL)) return false;
  http.addHeader("Cache-Control", "no-cache");
  Serial.println("Downloading image over HTTPS...");
  const char *headers[] = {"ETag"};
  http.collectHeaders(headers, 1);
  if (displayedETag[0] != '\0') {
    http.addHeader("If-None-Match", displayedETag);
  }
  const int status = http.GET();
  const int size = http.getSize();
  if (status == HTTP_CODE_NOT_MODIFIED) {
    Serial.println("Image unchanged; skipping refresh.");
    http.end();
    return false;
  }
  if (status != HTTP_CODE_OK || size != static_cast<int>(FRAME_BYTES)) {
    Serial.printf("Rejected response: HTTP %d, bytes %d (expected %u)\n",
                  status, size, static_cast<unsigned>(FRAME_BYTES));
    http.end();
    return false;
  }
  auto *stream = http.getStreamPtr();
  size_t received = 0;
  const uint32_t started = millis();
  uint32_t lastData = started;
  while (received < FRAME_BYTES) {
    const int available = stream->available();
    if (available > 0) {
      size_t count = static_cast<size_t>(available);
      if (count > FRAME_BYTES - received) count = FRAME_BYTES - received;
      if (count > 4096) count = 4096;
      const int got = stream->read(frame + received, count);
      if (got > 0) {
        received += static_cast<size_t>(got);
        lastData = millis();
      }
    } else if (!stream->connected()) {
      break;
    }
    if (millis() - started >= DOWNLOAD_TIMEOUT_MS ||
        millis() - lastData >= 10000) break;
    delay(1);
  }
  responseETag = http.header("ETag");
  http.end();
  if (received != FRAME_BYTES) {
    Serial.printf("Incomplete download: %u bytes; keeping existing picture.\n",
                  static_cast<unsigned>(received));
    return false;
  }
  // Seeed_GFX2 expects internal palette indices in its packed framebuffer.
  // Translate the six raw Spectra 6 codes while validating the input.
  constexpr uint8_t invalid = 0xFF;
  constexpr uint8_t palette[16] = {
    0x0F, 0x00, 0x0B, 0x06, invalid, 0x0D, 0x02, invalid,
    invalid, invalid, invalid, invalid, invalid, invalid, invalid, invalid
  };
  for (size_t i = 0; i < FRAME_BYTES; ++i) {
    const uint8_t left = palette[frame[i] >> 4];
    const uint8_t right = palette[frame[i] & 0x0F];
    if (left == invalid || right == invalid) {
      Serial.printf("Invalid pixel data at byte %u\n", static_cast<unsigned>(i));
      return false;
    }
    frame[i] = static_cast<uint8_t>((left << 4) | right);
  }
  return true;
}

static void renderFrame(const String &responseETag) {
  Serial.println("Initializing display...");
  if (!display.begin<Board_XIAO_ePaper_EE02, Config_Seeed_ePaper_13inch3_Colorful_T133A01>()) {
    Serial.println(display.lastResult().message);
    return;
  }
  display.setRotation(ROTATE_180 ? 2 : 0);
  if (!display.pushImage4BPP(0, 0, FRAME_WIDTH, FRAME_HEIGHT, frame, false)) {
    Serial.println("Packed frame rejected.");
    display.end();
    return;
  }
  free(frame);
  frame = nullptr;
  // A failed refresh can interrupt the display. Force a full retry on wake.
  displayedETag[0] = '\0';
  // Seeed_GFX2 waits for the update and puts the panel to sleep on success.
  const GfxResult result = display.refresh();
  if (!result) {
    Serial.println(result.message);
    return;
  }
  display.end();
  if (responseETag.length() < sizeof(displayedETag)) {
    responseETag.toCharArray(displayedETag, sizeof(displayedETag));
  }
  Serial.println("Refresh complete.");
}

void setup() {
  String responseETag;
  powerOffPanel();
  gpio_hold_dis(static_cast<gpio_num_t>(panelPins.enable));
  gpio_hold_dis(static_cast<gpio_num_t>(panelPins.rst));
  gpio_deep_sleep_hold_dis();
  Serial.begin(115200);
  delay(200);
  Serial.println("Hourly EINK frame starting");
  Serial.printf("PSRAM found: %s, size: %lu bytes\n",
                  psramFound() ? "yes" : "no", ESP.getPsramSize());
  if (!psramFound()) {
    Serial.println("PSRAM missing: select OPI PSRAM in Arduino Tools.");
    sleepUntilNextHour();
  }
  frame = static_cast<uint8_t *>(heap_caps_malloc(
      FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!frame) {
    Serial.println("Frame allocation failed.");
    sleepUntilNextHour();
  }
  if (!connectWiFi() || !downloadFrame(responseETag)) sleepUntilNextHour();
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  renderFrame(responseETag);
  sleepUntilNextHour();
}

void loop() {} // Timer wake starts setup() again.
