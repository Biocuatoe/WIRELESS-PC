#ifndef ESP32S3_WOL_WAKE_SERVICE_H
#define ESP32S3_WOL_WAKE_SERVICE_H

// The clean internal interface between the Telegram task and the existing Wake-on-LAN
// relay. The relay owns the broadcast socket and runs in loopTask; the Telegram task
// must never touch that socket (the relay closes/recreates it on errors). Instead:
//
//   Telegram task:  WakeResult r = wakeServiceRequest(3000);
//   loopTask:       if (wakeServicePending()) wakeServiceComplete(<runs the existing
//                   sendLanMagicPacket()>);
//
// One requester at a time (calls are serialised by an internal mutex).

#include <stdint.h>

#include "wake_decision.h"

struct WakeResult {
  WakeResultCode code;
  uint32_t secondsSinceLast;  // for WAKE_COOLDOWN: how long ago the earlier wake was sent
};

void wakeServiceInit();  // call once from setup()

// Any task: asks the relay loop to send a magic packet and waits up to timeoutMs.
WakeResult wakeServiceRequest(uint32_t timeoutMs);

// loopTask only:
bool wakeServicePending();
void wakeServiceComplete(const WakeResult& result);

#endif
