#include "health.h"

#include <Arduino.h>
#include <esp_attr.h>
#include <esp_system.h>

namespace {

constexpr uint32_t RTC_MAGIC = 0x57414B45u;  // "WAKE"

struct RtcRecord {
  uint32_t magic;
  uint32_t bootsSincePowerOn;
  uint32_t pendingReason;     // AppRestartReason set just before esp_restart()
  uint32_t wifiRebootTried;   // 1 while a Wi-Fi-outage reboot was used for this outage
  uint32_t check;             // magic ^ fields: rejects random power-on contents
};

RTC_NOINIT_ATTR RtcRecord rtc;

esp_reset_reason_t resetReason = ESP_RST_UNKNOWN;
AppRestartReason appReason = APP_RESTART_NONE;

uint32_t checksum(const RtcRecord& r) {
  return r.magic ^ r.bootsSincePowerOn ^ (r.pendingReason << 8) ^ (r.wifiRebootTried << 16) ^
         0xA5A5A5A5u;
}

void seal() { rtc.check = checksum(rtc); }

const char* resetName(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_EXT: return "external reset pin";
    case ESP_RST_SW: return "software restart";
    case ESP_RST_PANIC: return "panic (crash)";
    case ESP_RST_INT_WDT: return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_DEEPSLEEP: return "deep sleep wake";
    case ESP_RST_BROWNOUT: return "brownout (supply voltage dip)";
    case ESP_RST_SDIO: return "SDIO reset";
    case ESP_RST_USB: return "USB reset";
    case ESP_RST_JTAG: return "JTAG reset";
    case ESP_RST_EFUSE: return "eFuse error";
    case ESP_RST_PWR_GLITCH: return "power glitch";
    case ESP_RST_CPU_LOCKUP: return "CPU lockup";
    default: return "unknown";
  }
}

}  // namespace

void healthInit() {
  resetReason = esp_reset_reason();
  const bool coldStart = resetReason == ESP_RST_POWERON || resetReason == ESP_RST_BROWNOUT ||
                         resetReason == ESP_RST_PWR_GLITCH;
  if (coldStart || rtc.magic != RTC_MAGIC || rtc.check != checksum(rtc)) {
    rtc.magic = RTC_MAGIC;
    rtc.bootsSincePowerOn = 0;
    rtc.pendingReason = APP_RESTART_NONE;
    rtc.wifiRebootTried = 0;
  }
  if (resetReason == ESP_RST_SW && rtc.pendingReason > APP_RESTART_NONE &&
      rtc.pendingReason < APP_RESTART_COUNT) {
    appReason = static_cast<AppRestartReason>(rtc.pendingReason);
  }
  rtc.pendingReason = APP_RESTART_NONE;
  ++rtc.bootsSincePowerOn;
  seal();
}

const char* healthResetSummary() {
  if (appReason != APP_RESTART_NONE) return appRestartReasonName(appReason);
  return resetName(resetReason);
}

bool healthResetWasAbnormal() {
  if (appReason != APP_RESTART_NONE) return true;
  switch (resetReason) {
    case ESP_RST_PANIC: case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT:
    case ESP_RST_BROWNOUT: case ESP_RST_PWR_GLITCH: case ESP_RST_CPU_LOCKUP:
      return true;
    default:
      return false;
  }
}

uint32_t healthBootsSincePowerOn() { return rtc.bootsSincePowerOn; }

void healthRestart(AppRestartReason reason) {
  rtc.pendingReason = static_cast<uint32_t>(reason);
  seal();
  Serial.printf("RESTARTING: %s\n", appRestartReasonName(reason));
  Serial.flush();
  esp_restart();
}

bool healthWifiRebootTried() { return rtc.wifiRebootTried != 0; }

void healthSetWifiRebootTried(bool tried) {
  const uint32_t v = tried ? 1u : 0u;
  if (rtc.wifiRebootTried == v) return;
  rtc.wifiRebootTried = v;
  seal();
}
