#ifndef ESP32S3_WOL_RELIABILITY_H
#define ESP32S3_WOL_RELIABILITY_H

// Pure decision logic for the Telegram/monitoring layer. No Arduino or FreeRTOS
// dependency: every rule here is exercised by tests/telegram_test.cpp on the host.

#include <stddef.h>
#include <stdint.h>

// ---------------------------------------------------------------------------
// Bounded exponential backoff.
//   delays: min, 2*min, 4*min ... capped at max. reset() after any success.
//   `random` (any 32-bit value, 0 = no jitter) spreads retries by roughly +/-20 %
//   so a fleet of devices (or two tasks) does not retry in lockstep.
// ---------------------------------------------------------------------------
class Backoff {
 public:
  Backoff(uint32_t minMs, uint32_t maxMs) : min_(minMs), max_(maxMs), failures_(0) {}

  void reset() { failures_ = 0; }
  uint32_t failures() const { return failures_; }

  uint32_t nextDelayMs(uint32_t random = 0) {
    uint64_t delay = min_;
    for (uint32_t i = 0; i < failures_ && delay < max_; ++i) delay *= 2;
    if (delay > max_) delay = max_;
    if (failures_ < 30) ++failures_;
    if (random != 0) {
      delay = delay * (80 + random % 41) / 100;  // 80 % .. 120 %
    }
    if (delay < min_) delay = min_;
    if (delay > max_) delay = max_;
    return static_cast<uint32_t>(delay);
  }

 private:
  uint32_t min_;
  uint32_t max_;
  uint32_t failures_;
};

// ---------------------------------------------------------------------------
// PC availability as seen from the ESP32 (Sunshine TCP endpoint on the LAN).
//   ONLINE   a probe succeeded.
//   OFFLINE  `failThreshold` consecutive probes failed (one timeout proves nothing).
//   UNKNOWN  nothing decided yet, or the ESP32 itself has no LAN (so a failed probe
//            would say nothing about the PC), or the probe could not even be run.
// ---------------------------------------------------------------------------
enum PcStatus { PC_UNKNOWN = 0, PC_ONLINE, PC_OFFLINE };

inline const char* pcStatusName(PcStatus s) {
  switch (s) {
    case PC_ONLINE: return "ONLINE";
    case PC_OFFLINE: return "OFFLINE";
    case PC_UNKNOWN: break;
  }
  return "UNKNOWN";
}

class PcStatusTracker {
 public:
  explicit PcStatusTracker(uint8_t failThreshold = 3)
      : threshold_(failThreshold == 0 ? 1 : failThreshold), failures_(0), status_(PC_UNKNOWN) {}

  PcStatus status() const { return status_; }
  uint8_t consecutiveFailures() const { return failures_; }

  // All return true if the externally visible status changed.
  bool onProbe(bool reachable) {
    const PcStatus before = status_;
    if (reachable) {
      failures_ = 0;
      status_ = PC_ONLINE;
    } else {
      if (failures_ < 255) ++failures_;
      if (failures_ >= threshold_) status_ = PC_OFFLINE;
    }
    return status_ != before;
  }

  // Probe could not be performed (no socket, no LAN): neither proof nor disproof.
  bool onLanUnavailable() {
    const PcStatus before = status_;
    failures_ = 0;
    status_ = PC_UNKNOWN;
    return status_ != before;
  }

 private:
  uint8_t threshold_;
  uint8_t failures_;
  PcStatus status_;
};

// ---------------------------------------------------------------------------
// After a Wake command: a magic packet being *sent* proves nothing about the PC.
// The dashboard may only say "online" once a later probe actually succeeds.
// ---------------------------------------------------------------------------
class WakeWatch {
 public:
  enum State {
    IDLE = 0,        // no wake being tracked
    WAITING,         // packet sent, PC not seen online yet
    CONFIRMED,       // PC went online after the packet
    TIMED_OUT,       // PC did not come online within the window
    ALREADY_ONLINE   // PC was online when the packet was sent: nothing to confirm
  };

  WakeWatch() : state_(IDLE), startMs_(0), resolvedAfterMs_(0) {}

  void start(uint32_t nowMs, bool pcWasOnline) {
    startMs_ = nowMs;
    resolvedAfterMs_ = 0;
    state_ = pcWasOnline ? ALREADY_ONLINE : WAITING;
  }
  void cancel() { state_ = IDLE; }

  State state() const { return state_; }
  bool waiting() const { return state_ == WAITING; }
  uint32_t resolvedAfterMs() const { return resolvedAfterMs_; }

  // Returns true when the state just changed to CONFIRMED or TIMED_OUT.
  bool update(uint32_t nowMs, bool pcOnline, uint32_t timeoutMs) {
    if (state_ != WAITING) return false;
    const uint32_t elapsed = static_cast<uint32_t>(nowMs - startMs_);  // rollover-safe
    if (pcOnline) {
      state_ = CONFIRMED;
      resolvedAfterMs_ = elapsed;
      return true;
    }
    if (elapsed >= timeoutMs) {
      state_ = TIMED_OUT;
      resolvedAfterMs_ = elapsed;
      return true;
    }
    return false;
  }

 private:
  State state_;
  uint32_t startMs_;
  uint32_t resolvedAfterMs_;
};

// ---------------------------------------------------------------------------
// Telegram update ids are strictly increasing. Anything <= the last accepted id is
// a replay (reconnect, retransmission) and must never execute a second time.
// ---------------------------------------------------------------------------
class UpdateDeduper {
 public:
  UpdateDeduper() : has_(false), last_(0) {}
  bool accept(int64_t updateId) {
    if (has_ && updateId <= last_) return false;
    has_ = true;
    last_ = updateId;
    return true;
  }
  // Next `offset` for getUpdates: confirms everything up to the last accepted id.
  int64_t nextOffset() const { return has_ ? last_ + 1 : 0; }
  bool hasAccepted() const { return has_; }
  void reset() { has_ = false; last_ = 0; }
  // Marks ids up to `id` as seen without executing them (backlog flush).
  void markSeen(int64_t id) {
    if (!has_ || id > last_) {
      has_ = true;
      last_ = id;
    }
  }

 private:
  bool has_;
  int64_t last_;
};

// ---------------------------------------------------------------------------
// Telegram connection phases and the transitions between them.
//
//   NO_CREDENTIALS -> WAIT_WIFI -> WAIT_TIME -> START_SESSION -> POLLING
//
// Rules that make recovery automatic:
//  * No credentials: stay idle (local WoL relay and PC monitoring keep running).
//  * Wi-Fi lost in ANY phase -> WAIT_WIFI; when it returns the path is
//    WAIT_TIME -> START_SESSION again, which opens a brand-new DNS lookup + TCP + TLS
//    session. Nothing is assumed to survive a router reboot or WAN/IP change.
//  * Wall-clock time invalid -> WAIT_TIME (certificate validity needs real time).
//  * POLLING -> START_SESSION when the session was interrupted for too long
//    (`sessionStale`): stale queued taps are flushed instead of executed.
// ---------------------------------------------------------------------------
enum TgPhase {
  TGP_NO_CREDENTIALS = 0,
  TGP_WAIT_WIFI,
  TGP_WAIT_TIME,
  TGP_START_SESSION,
  TGP_POLLING
};

struct TgLinkInputs {
  bool hasCredentials;
  bool wifiUp;
  bool timeValid;
  bool sessionStarted;  // meaningful in START_SESSION: setup steps finished
  bool sessionStale;    // meaningful in POLLING: needs a fresh session
};

inline TgPhase tgNextPhase(TgPhase current, const TgLinkInputs& in) {
  if (!in.hasCredentials) return TGP_NO_CREDENTIALS;
  if (!in.wifiUp) return TGP_WAIT_WIFI;
  if (!in.timeValid) return TGP_WAIT_TIME;
  switch (current) {
    case TGP_NO_CREDENTIALS:
    case TGP_WAIT_WIFI:
    case TGP_WAIT_TIME:
      return TGP_START_SESSION;
    case TGP_START_SESSION:
      return in.sessionStarted ? TGP_POLLING : TGP_START_SESSION;
    case TGP_POLLING:
      return in.sessionStale ? TGP_START_SESSION : TGP_POLLING;
  }
  return TGP_WAIT_WIFI;
}

inline const char* tgPhaseName(TgPhase p) {
  switch (p) {
    case TGP_NO_CREDENTIALS: return "no-credentials";
    case TGP_WAIT_WIFI: return "wait-wifi";
    case TGP_WAIT_TIME: return "wait-time";
    case TGP_START_SESSION: return "start-session";
    case TGP_POLLING: return "polling";
  }
  return "?";
}

// True if the gap since the last successful Telegram exchange is long enough that
// queued button taps must be treated as stale (a person who tapped "Wake" and saw
// nothing happen will have given up; executing it hours later would be a surprise).
inline bool tgSessionIsStale(bool hadSuccess, uint32_t nowMs, uint32_t lastSuccessMs,
                             uint32_t maxGapMs) {
  return hadSuccess && static_cast<uint32_t>(nowMs - lastSuccessMs) >= maxGapMs;
}

// A valid wall clock: anything after 2023-11-14 (the SNTP-less default is 1970).
inline bool timeLooksValid(int64_t unixSeconds) { return unixSeconds >= 1700000000; }

#endif
