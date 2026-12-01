#ifndef ESP32S3_WOL_TG_SERVICE_H
#define ESP32S3_WOL_TG_SERVICE_H

// Telegram dashboard service: one FreeRTOS task (pinned to core 0, away from the
// Wake-on-LAN relay in loopTask on core 1). It never blocks the relay, never reboots
// the board, and keeps retrying with bounded backoff for as long as Telegram or the
// Internet is unreachable.

#include <stdint.h>

#include "reliability.h"

struct TgServiceInfo {
  TgPhase phase;
  bool hasCredentials;
  uint32_t sessions;       // sessions (re)started since boot
  uint32_t pollsOk;        // successful getUpdates calls
  uint32_t failures;       // failed Telegram calls (any kind)
  uint32_t unauthorized;   // updates ignored because the sender is not the owner
  uint32_t wakes;          // Wake commands executed
  uint32_t discarded;      // stale queued commands discarded after an outage/boot
  uint32_t stackFreeBytes; // minimum free stack of the Telegram task so far
};

void tgServiceStart();
// Call after credentials were stored/cleared (from any task).
void tgServiceNotifyCredentialsChanged();
// Wi-Fi connected/disconnected: wakes the task so it reacts at once (no polling).
void tgServiceNotifyNetworkEvent();
TgServiceInfo tgServiceInfo();

// Supervision (read by the loopTask supervisor):
//  - software watchdog: the task feeds at every operation boundary; every single
//    operation is bounded (connect 8 s, TLS 10 s, reads <= 35 s, DNS), so a feed older
//    than a few minutes means a genuine hang, never a network outage.
bool tgServiceWatchdogArmed();
uint32_t tgServiceLastProgressMs();
//  - link evidence: millis() of the last HTTP response of any status. False if none.
bool tgServiceLastTraffic(uint32_t* msOut);

#endif
