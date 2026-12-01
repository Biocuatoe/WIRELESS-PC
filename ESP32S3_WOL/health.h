#ifndef ESP32S3_WOL_HEALTH_H
#define ESP32S3_WOL_HEALTH_H

// Reset-cause diagnostics and controlled restarts.
//
// Nothing here writes flash. The "why did I restart" record lives in RTC RAM
// (RTC_NOINIT), which survives software resets, panics and watchdog resets but is
// lost on power-off -- exactly when it is not needed, because esp_reset_reason()
// then says "power-on" or "brownout" by itself. A panic additionally leaves an ELF
// core dump in the "coredump" flash partition (Arduino core default), written only
// at the moment of the crash.

#include <stdint.h>

#include "health_logic.h"

void healthInit();  // call first thing in setup()

// Short human text for the cause of the last reset, e.g. "power-on", "brownout",
// "panic", "Wi-Fi outage recovery". Valid after healthInit().
const char* healthResetSummary();
// True for resets that indicate a problem (panic, watchdog, brownout, app guards).
bool healthResetWasAbnormal();
uint32_t healthBootsSincePowerOn();

// Records the reason in RTC RAM, logs it, and restarts.
[[noreturn]] void healthRestart(AppRestartReason reason);

// "A reboot has already been tried for the current Wi-Fi outage" (RTC RAM flag).
bool healthWifiRebootTried();
void healthSetWifiRebootTried(bool tried);

#endif
