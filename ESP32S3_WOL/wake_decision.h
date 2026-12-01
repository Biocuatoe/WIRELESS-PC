#ifndef ESP32S3_WOL_WAKE_DECISION_H
#define ESP32S3_WOL_WAKE_DECISION_H

// Decision logic for a Telegram-initiated wake. The packet itself is built and sent
// by the EXISTING code (buildMagicPacket() in wol_protocol.h, sendLanMagicPacket() in
// the sketch); this header only decides whether to send now, reusing the existing
// wolRelayAllowed() cooldown so Moonlight-triggered and Telegram-triggered wakes
// share one rate limit.

#include <stdint.h>

#include "wol_protocol.h"

enum WakeResultCode {
  WAKE_SENT = 0,        // magic packet handed to the LAN broadcast
  WAKE_COOLDOWN,        // another wake was sent within the cooldown: not sent again
  WAKE_NO_WIFI,         // Wi-Fi down or broadcast socket not ready
  WAKE_SEND_FAILED,     // sendto() failed
  WAKE_NOT_CONFIGURED,  // PC_ETHERNET_MAC is invalid
  WAKE_NO_REPLY         // the relay loop did not answer in time (should not happen)
};

enum WakeGate {
  WAKE_GATE_GO = 0,
  WAKE_GATE_COOLDOWN,
  WAKE_GATE_NO_WIFI,
  WAKE_GATE_NOT_CONFIGURED
};

inline WakeGate wakeGate(bool macConfigured, bool wifiUp, bool broadcastSocketOpen,
                         bool hasRelayed, uint32_t lastRelayMs, uint32_t nowMs,
                         uint32_t cooldownMs) {
  if (!macConfigured) return WAKE_GATE_NOT_CONFIGURED;
  if (!wifiUp || !broadcastSocketOpen) return WAKE_GATE_NO_WIFI;
  if (!wolRelayAllowed(hasRelayed, lastRelayMs, nowMs, cooldownMs)) {
    return WAKE_GATE_COOLDOWN;
  }
  return WAKE_GATE_GO;
}

#endif
