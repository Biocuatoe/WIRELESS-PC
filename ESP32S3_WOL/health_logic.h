#ifndef ESP32S3_WOL_HEALTH_LOGIC_H
#define ESP32S3_WOL_HEALTH_LOGIC_H

// Pure decision rules for long-term unattended operation (host-tested in
// tests/health_test.cpp). No Arduino/FreeRTOS dependency. All time arithmetic is
// unsigned and therefore correct across the 49.7-day millis() rollover.

#include <stdint.h>

// ---------------------------------------------------------------------------
// Wi-Fi outage escalation.
//
// A router that is switched off is a NORMAL event: rebooting the ESP32 every few
// minutes would not bring it back. What a reboot can fix is a wedged Wi-Fi driver,
// and restarting just the Wi-Fi stack fixes that too, far more cheaply. So:
//   * every `stackRestartEveryMs` of continuous outage: restart the Wi-Fi stack
//   * once, after `rebootAfterMs`: reboot -- unless a reboot was already tried for
//     this same outage (flag kept in RTC RAM across the reboot, cleared when Wi-Fi
//     comes back). Result: at most ONE reboot per outage, however long it lasts.
// ---------------------------------------------------------------------------
enum WifiRecoveryAction { WIFI_ACT_NONE = 0, WIFI_ACT_RESTART_STACK, WIFI_ACT_REBOOT };

inline WifiRecoveryAction wifiOutageAction(uint32_t outageMs, uint32_t stackRestartsDone,
                                           bool rebootAlreadyTried,
                                           uint32_t stackRestartEveryMs,
                                           uint32_t rebootAfterMs) {
  if (!rebootAlreadyTried && outageMs >= rebootAfterMs) return WIFI_ACT_REBOOT;
  if (stackRestartEveryMs == 0) return WIFI_ACT_NONE;
  const uint64_t nextAt = static_cast<uint64_t>(stackRestartsDone + 1) * stackRestartEveryMs;
  if (outageMs >= nextAt) return WIFI_ACT_RESTART_STACK;
  return WIFI_ACT_NONE;
}

// ---------------------------------------------------------------------------
// Transmit-power policy. The board was measured at RSSI -13 dBm (very close to the
// router), so full 19.5 dBm transmit power only adds supply current peaks and heat.
// Reduce it only while the link is both strong AND has been stable for a while;
// go back to full power immediately when the signal weakens or after any
// disconnect (the caller reconnects at full power).
// ---------------------------------------------------------------------------
struct TxPowerPolicy {
  int reduceAtOrAboveDbm;   // e.g. -45
  int restoreBelowDbm;      // e.g. -60  (hysteresis gap)
  uint32_t stableMs;        // e.g. 10 min connected without a drop
};

inline bool txPowerShouldBeReduced(bool currentlyReduced, int rssiDbm,
                                   uint32_t connectedForMs, const TxPowerPolicy& p) {
  if (rssiDbm == 0 || rssiDbm < -100) return false;  // no/invalid reading: be safe
  if (currentlyReduced) return rssiDbm >= p.restoreBelowDbm;
  return rssiDbm >= p.reduceAtOrAboveDbm && connectedForMs >= p.stableMs;
}

// ---------------------------------------------------------------------------
// "Associated but dead" detection (audit finding H2: the board was once found with
// Wi-Fi nominally connected but answering nothing until reset).
//
// Telegram traffic is the free liveness signal. If no HTTP exchange has succeeded
// for `suspectAfterMs` while Wi-Fi claims to be connected, the gateway is pinged.
// Gateway answers -> the LAN is fine, the problem is WAN/Telegram: do nothing (no
// reboot for an external outage). Gateway silent `failuresToAct` times in a row ->
// force a Wi-Fi reconnect. Only applied if the gateway has been seen answering pings
// at least once (some routers never answer ICMP; then the check stays disabled).
// ---------------------------------------------------------------------------
enum LinkAction { LINK_ACT_NONE = 0, LINK_ACT_CHECK_GATEWAY, LINK_ACT_FORCE_RECONNECT };

class LinkHealth {
 public:
  LinkHealth(uint32_t suspectAfterMs, uint32_t checkEveryMs, uint8_t failuresToAct)
      : suspectAfterMs_(suspectAfterMs), checkEveryMs_(checkEveryMs),
        failuresToAct_(failuresToAct == 0 ? 1 : failuresToAct), failures_(0),
        gatewayPingable_(false), hasChecked_(false), lastCheckMs_(0) {}

  // Call when Wi-Fi (re)connects: the evidence of a previous link is void.
  void onConnected() { failures_ = 0; hasChecked_ = false; }

  // Periodic decision. msSinceTraffic = time since the last successful HTTP exchange
  // (or since Wi-Fi connected, if none yet).
  LinkAction decide(bool wifiUp, uint32_t nowMs, uint32_t msSinceTraffic) {
    if (!wifiUp) return LINK_ACT_NONE;
    if (msSinceTraffic < suspectAfterMs_) {
      failures_ = 0;
      return LINK_ACT_NONE;
    }
    if (hasChecked_ && static_cast<uint32_t>(nowMs - lastCheckMs_) < checkEveryMs_) {
      return LINK_ACT_NONE;
    }
    return LINK_ACT_CHECK_GATEWAY;
  }

  // Report the result of a gateway ping that `decide()` asked for.
  LinkAction onGatewayResult(bool answered, uint32_t nowMs) {
    hasChecked_ = true;
    lastCheckMs_ = nowMs;
    if (answered) {
      gatewayPingable_ = true;
      failures_ = 0;
      return LINK_ACT_NONE;
    }
    if (!gatewayPingable_) return LINK_ACT_NONE;  // never proven pingable: no verdict
    if (++failures_ >= failuresToAct_) {
      failures_ = 0;
      return LINK_ACT_FORCE_RECONNECT;
    }
    return LINK_ACT_NONE;
  }

  // Learning step, done once per connection while the link is healthy.
  void notePingable(bool answered) { if (answered) gatewayPingable_ = true; }

  bool gatewayPingable() const { return gatewayPingable_; }
  uint8_t consecutiveFailures() const { return failures_; }

 private:
  uint32_t suspectAfterMs_;
  uint32_t checkEveryMs_;
  uint8_t failuresToAct_;
  uint8_t failures_;
  bool gatewayPingable_;
  bool hasChecked_;
  uint32_t lastCheckMs_;
};

// ---------------------------------------------------------------------------
// Software watchdog for a task whose individual operations legitimately block for
// tens of seconds (TLS, long polls). The task "feeds" at every operation boundary;
// a genuine hang is a feed older than `timeoutMs`, which must exceed the longest
// single bounded operation by a wide margin. Network outages never starve it,
// because a failing call still returns and the task feeds again.
// ---------------------------------------------------------------------------
// lastFeedMs is written by another task: it can be a few ms NEWER than the caller's
// nowMs. Such a "future" feed must count as fresh, not wrap around to ~49 days and
// trigger a false restart. (Timeouts are far below 2^31 ms.)
inline uint32_t elapsedSinceMs(uint32_t nowMs, uint32_t thenMs) {
  const int32_t d = static_cast<int32_t>(nowMs - thenMs);
  return d > 0 ? static_cast<uint32_t>(d) : 0;
}

inline bool softWatchdogExpired(bool armed, uint32_t nowMs, uint32_t lastFeedMs,
                                uint32_t timeoutMs) {
  return armed && elapsedSinceMs(nowMs, lastFeedMs) >= timeoutMs;
}

// ---------------------------------------------------------------------------
// Heap exhaustion / fragmentation guard. A TLS session needs one contiguous
// ~16 KB receive buffer. If the largest free block stays below the threshold for
// a long time, TLS can never succeed again: that is a genuine fault, and a
// controlled restart (with the reason recorded) is the right recovery.
// ---------------------------------------------------------------------------
class HeapGuard {
 public:
  HeapGuard(uint32_t minLargestBlock, uint32_t sustainedMs)
      : threshold_(minLargestBlock), sustainedMs_(sustainedMs), low_(false), lowSinceMs_(0) {}

  // Returns true when the condition has persisted long enough to act.
  bool update(uint32_t nowMs, uint32_t largestFreeBlock) {
    if (largestFreeBlock >= threshold_) {
      low_ = false;
      return false;
    }
    if (!low_) {
      low_ = true;
      lowSinceMs_ = nowMs;
      return false;
    }
    return static_cast<uint32_t>(nowMs - lowSinceMs_) >= sustainedMs_;
  }

 private:
  uint32_t threshold_;
  uint32_t sustainedMs_;
  bool low_;
  uint32_t lowSinceMs_;
};

// ---------------------------------------------------------------------------
// Application restart reasons, remembered in RTC RAM (survives software resets,
// costs no flash writes) and shown once on the dashboard after the restart.
// ---------------------------------------------------------------------------
enum AppRestartReason {
  APP_RESTART_NONE = 0,
  APP_RESTART_WIFI_OUTAGE,    // one-time recovery reboot after a long Wi-Fi outage
  APP_RESTART_TG_HANG,        // Telegram task stopped making progress
  APP_RESTART_LOW_HEAP,       // largest free block too small for TLS, sustained
  APP_RESTART_COUNT
};

inline const char* appRestartReasonName(int reason) {
  switch (reason) {
    case APP_RESTART_WIFI_OUTAGE: return "Wi-Fi outage recovery";
    case APP_RESTART_TG_HANG: return "Telegram task hang (software watchdog)";
    case APP_RESTART_LOW_HEAP: return "low memory guard";
    default: return "";
  }
}

#endif
