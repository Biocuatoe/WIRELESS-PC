#include "tg_service.h"

#include "app_config.h"
#include "health.h"
#include "pc_monitor.h"
#include "reliability.h"
#include "tg_dashboard.h"
#include "tg_net.h"
#include "tg_protocol.h"
#include "tg_store.h"
#include "wake_service.h"

#include <WiFi.h>
#include <esp_random.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <string.h>
#include <time.h>

namespace {

// ---- static work buffers (kept off the task stack) ------------------------
constexpr size_t RESPONSE_BYTES = 8192;  // oversize replies are rejected, never buffered
char respBuf[RESPONSE_BYTES];
char bodyBuf[1400];
char textBuf[640];
TgResponse resp;

// ---- published counters (read by loopTask for the status line) -------------
volatile bool credentialsChanged = true;  // forces the first load
volatile TgPhase publishedPhase = TGP_NO_CREDENTIALS;
volatile bool publishedHasCreds = false;
volatile uint32_t cSessions = 0, cPollsOk = 0, cFailures = 0, cUnauthorized = 0, cWakes = 0,
                  cDiscarded = 0, cStackFree = 0;

// Supervision signals (single writer: this task; read by the loopTask supervisor).
TaskHandle_t taskHandle = nullptr;
volatile uint32_t lastProgressMs = 0;   // software-watchdog feed
volatile bool watchdogArmed = false;
volatile uint32_t lastTrafficMs = 0;    // last HTTP response of any status (link proof)
volatile bool hadTraffic = false;

void feedWatchdog() { lastProgressMs = millis(); }

// Counters have a single writer (this task); readers only print them. Plain
// read-modify-write on a volatile is deprecated in C++20, so spell it out.
inline void bump(volatile uint32_t& counter, uint32_t by = 1) { counter = counter + by; }

// ---- task state -------------------------------------------------------------
struct State {
  TgNet* net = nullptr;
  TgCredentials creds;
  bool haveCreds = false;
  TgPhase phase = TGP_WAIT_WIFI;

  // session
  bool stepMeDone = false;
  bool stepFlushDone = false;
  bool stepDashDone = false;
  bool flushPending = true;
  bool everFlushed = false;
  bool firstSessionSinceBoot = true;
  uint32_t sessionEnteredMs = 0;
  uint32_t lastSntpKickMs = 0;
  bool sntpKicked = false;
  bool noCredsHinted = false;

  // polling / dedupe
  UpdateDeduper dedupe;
  Backoff backoff{2000, 60000};
  uint32_t holdUntilMs = 0;  // Telegram told us to wait (429) / credential problems
  bool holding = false;
  bool hadSuccess = false;
  uint32_t lastSuccessMs = 0;
  uint8_t badParseStreak = 0;

  // dashboard
  int64_t dashboardId = 0;
  bool recreateWanted = false;
  bool hasRecreated = false;
  uint32_t lastRecreateMs = 0;
  bool dirty = false;
  bool hasEdited = false;
  uint32_t lastEditMs = 0;
  uint32_t nextDashboardTryMs = 0;
  uint32_t renderedVersion = 0;
  char esp32Note[64] = "";
  char lastCommand[112] = "";
  uint32_t lastRefreshMs = 0;
  bool hasRefreshed = false;

  WakeWatch watch;
};
State s;

// ---- helpers ------------------------------------------------------------------

void formatClock(char* out, size_t size) {
  const time_t now = time(nullptr);
  if (!timeLooksValid(static_cast<int64_t>(now))) {
    snprintf(out, size, "--:--:--");
    return;
  }
  struct tm tmLocal;
  localtime_r(&now, &tmLocal);
  strftime(out, size, "%H:%M:%S", &tmLocal);
}

void setLastCommand(const char* text) {
  snprintf(s.lastCommand, sizeof s.lastCommand, "%s", text);
  s.dirty = true;
}

void setLastCommandWithTime(const char* prefix, const char* suffix) {
  char clock[16];
  char line[sizeof s.lastCommand];
  formatClock(clock, sizeof clock);
  snprintf(line, sizeof line, "%s %s%s", prefix, clock, suffix);
  setLastCommand(line);
}

void freeCredentials() {
  memset(&s.creds, 0, sizeof s.creds);
  s.haveCreds = false;
}

// Blocks on the task notification (Wi-Fi events and credential changes notify this
// task), so idle waits cost no CPU. Feeds the software watchdog at least every 30 s.
void waitForEvent(uint32_t ms) {
  feedWatchdog();
  if (ms > 30000) ms = 30000;
  ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(ms));
  feedWatchdog();
}

// Sleeps up to `ms`, returning early (false) if the situation changed so the main loop
// can re-evaluate: Wi-Fi dropped or credentials were replaced.
bool sleepUnlessChanged(uint32_t ms) {
  const uint32_t start = millis();
  for (;;) {
    if (credentialsChanged || WiFi.status() != WL_CONNECTED) return false;
    const uint32_t elapsed = static_cast<uint32_t>(millis() - start);
    if (elapsed >= ms) return true;
    waitForEvent(ms - elapsed);
  }
}

// Remaining time of a hold (429 / backoff), 0 if it is over.
uint32_t holdRemainingMs() {
  const int32_t left = static_cast<int32_t>(s.holdUntilMs - millis());
  return left > 0 ? static_cast<uint32_t>(left) : 0;
}

// Every HTTPS exchange goes through here: feed the watchdog before the (bounded but
// possibly long) call, and record any HTTP response as proof the link works.
TgHttpResult netPost(const char* token, const char* method, const char* body, size_t bodyLen,
                     char* respOut, size_t respSize, uint32_t readTimeoutMs) {
  feedWatchdog();
  const TgHttpResult r =
      s.net->post(token, method, body, bodyLen, respOut, respSize, readTimeoutMs);
  feedWatchdog();
  if (r.httpCode > 0) {
    lastTrafficMs = millis();
    hadTraffic = true;
  }
  return r;
}

void logFailure(const char* method, TgOutcome o, int http, const char* detail) {
  Serial.printf("Telegram %s: %s (HTTP %d)%s%s\n", method, tgOutcomeName(o), http,
                detail != nullptr && detail[0] != '\0' ? " - " : "",
                detail != nullptr ? detail : "");
}

// One Bot API call. Fills `resp` (valid for TG_OK / API errors). Handles the
// connection hygiene every failure needs: never reuse a connection after an error.
TgOutcome call(const char* method, const char* body, uint32_t readTimeoutMs) {
  const TgHttpResult r = netPost(s.creds.token, method, body, strlen(body), respBuf,
                                     sizeof respBuf, readTimeoutMs);
  memset(&resp, 0, sizeof resp);
  if (r.httpCode > 0 && !r.overflow) tgParseResponse(respBuf, r.bodyLen, &resp);
  const TgOutcome o = tgClassify(r.httpCode, r.overflow, resp);
  if (o != TG_OK && o != TG_NOT_MODIFIED) {
    if (o == TG_NET_ERROR || o == TG_BAD_RESPONSE || o == TG_HTTP_ERROR ||
        o == TG_SERVER_ERROR) {
      s.net->reset();
    }
    bump(cFailures);
    // Telegram's "description" never contains the token; still bounded to 80 chars.
    logFailure(method, o, r.httpCode, resp.parsed ? resp.description : "");
  }
  if (o == TG_OK || o == TG_NOT_MODIFIED) {
    s.hadSuccess = true;
    s.lastSuccessMs = millis();
  }
  return o;
}

// Applies the retry policy for a failed call: backoff, or a hold (429 / bad token).
void scheduleRetry(TgOutcome o) {
  const uint32_t delayMs = tgRetryDelayMs(o, resp.retryAfter, s.backoff, esp_random());
  s.holdUntilMs = millis() + delayMs;
  s.holding = true;
  if (o == TG_UNAUTHORIZED) {
    Serial.println("Telegram rejected the bot token (401). Re-provision a valid token; "
                   "retrying every 10 minutes. Wi-Fi relay is unaffected.");
  } else if (o == TG_CONFLICT) {
    if (strstr(resp.description, "webhook") != nullptr) {
      // A webhook is set on this bot: getUpdates cannot work until it is removed.
      call("deleteWebhook", "{}", 15000);
      Serial.println("Telegram: a webhook was set on this bot; asked Telegram to remove it.");
    } else {
      Serial.println("Telegram: another program is polling this bot (HTTP 409). "
                     "Stop it (e.g. the user-id helper) -- retrying in 30 s.");
    }
  }
  Serial.printf("Telegram: retry in %lu s\n", static_cast<unsigned long>(delayMs / 1000));
}

// ---- dashboard -------------------------------------------------------------------

void buildModel(const PcSnapshot& snap, DashboardModel* m) {
  memset(m, 0, sizeof *m);
  m->pc = snap.status;
  snprintf(m->esp32Note, sizeof m->esp32Note, "%s", s.esp32Note);
  formatClock(m->updateTime, sizeof m->updateTime);
  snprintf(m->lastCommand, sizeof m->lastCommand, "%s", s.lastCommand);
  m->heartbeatMinutes = static_cast<unsigned>(TG_HEARTBEAT_MS / 60000UL);
}

// Edits the dashboard, or creates one if none exists and creation is wanted.
TgOutcome pushDashboard(const PcSnapshot& snap) {
  DashboardModel model;
  buildModel(snap, &model);
  if (!tgRenderDashboard(model, textBuf, sizeof textBuf)) return TG_BAD_REQUEST;

  const bool creating = (s.dashboardId <= 0);
  const bool built =
      creating ? tgBuildSendDashboard(s.creds.ownerId, textBuf, bodyBuf, sizeof bodyBuf)
               : tgBuildEditDashboard(s.creds.ownerId, s.dashboardId, textBuf, bodyBuf,
                                      sizeof bodyBuf);
  if (!built) return TG_BAD_REQUEST;

  const TgOutcome o = call(creating ? "sendMessage" : "editMessageText", bodyBuf, 15000);
  if (o == TG_OK && creating) {
    if (!resp.hasResultMessageId) return TG_BAD_RESPONSE;
    s.dashboardId = resp.resultMessageId;
    tgStoreSaveDashboardId(s.creds.ownerId, s.dashboardId);
    s.recreateWanted = false;
  }
  return o;
}

// Returns true if the dashboard is now current (or no dashboard is wanted yet).
bool updateDashboard(bool force) {
  const uint32_t now = millis();
  const PcSnapshot snap = pcMonitorSnapshot();

  // A magic packet being sent proves nothing; only a later successful probe may confirm.
  if (s.watch.update(now, snap.status == PC_ONLINE, WAKE_WATCH_TIMEOUT_MS)) {
    if (s.watch.state() == WakeWatch::CONFIRMED) {
      char suffix[32];
      snprintf(suffix, sizeof suffix, " (%lu s after wake)",
               static_cast<unsigned long>(s.watch.resolvedAfterMs() / 1000));
      setLastCommandWithTime("Wake OK: PC online at", suffix);
    } else {
      char line[sizeof s.lastCommand];
      snprintf(line, sizeof line, "Wake sent, but PC did not come online within %lu min",
               static_cast<unsigned long>(WAKE_WATCH_TIMEOUT_MS / 60000UL));
      setLastCommand(line);
    }
  }
  pcMonitorSetFast(s.watch.waiting());

  if (s.dashboardId <= 0 && !s.recreateWanted) return true;  // no /start yet

  const bool statusChanged = snap.statusVersion != s.renderedVersion;
  const bool heartbeatDue =
      !s.hasEdited || static_cast<uint32_t>(now - s.lastEditMs) >= TG_HEARTBEAT_MS;
  if (!(force || s.dirty || statusChanged || heartbeatDue)) return true;
  if (static_cast<int32_t>(now - s.nextDashboardTryMs) < 0) return false;
  if (s.hasEdited && static_cast<uint32_t>(now - s.lastEditMs) < TG_MIN_EDIT_INTERVAL_MS) {
    return false;  // Telegram allows ~1 message/s per chat; try again next iteration
  }

  const TgOutcome o = pushDashboard(snap);
  if (o == TG_OK || o == TG_NOT_MODIFIED) {
    s.lastEditMs = millis();
    s.hasEdited = true;
    s.dirty = false;
    s.renderedVersion = snap.statusVersion;
    s.esp32Note[0] = '\0';  // the note is shown once, on the first update after a (re)start
    s.backoff.reset();
    return true;
  }
  if (o == TG_MESSAGE_GONE) {
    // The dashboard was deleted: forget it and create a fresh one on the next pass.
    Serial.println("Telegram: dashboard message is gone; creating a new one");
    s.dashboardId = 0;
    s.recreateWanted = true;
    s.dirty = true;
    // No flash write here: the new id overwrites the stored one when it is created.
    // Bound recreation to once per 10 minutes, so a misbehaving API can never turn
    // into a message flood (and an NVS write per message).
    const uint32_t now2 = millis();
    if (s.hasRecreated && static_cast<uint32_t>(now2 - s.lastRecreateMs) < 600000UL) {
      s.nextDashboardTryMs = s.lastRecreateMs + 600000UL;
    }
    s.hasRecreated = true;
    s.lastRecreateMs = now2;
    return false;
  }
  // Anything else: remember to retry later; do not hammer.
  const uint32_t delayMs = tgRetryDelayMs(o, resp.retryAfter, s.backoff, esp_random());
  s.nextDashboardTryMs = millis() + delayMs;
  s.dirty = true;
  if (o == TG_UNAUTHORIZED || o == TG_FORBIDDEN || o == TG_RATE_LIMITED) scheduleRetry(o);
  return false;
}

// ---- commands -------------------------------------------------------------------------

void answerCallback(const char* callbackId, const char* text) {
  if (callbackId[0] == '\0') return;
  if (!tgBuildAnswerCallback(callbackId, text, bodyBuf, sizeof bodyBuf)) return;
  call("answerCallbackQuery", bodyBuf, 10000);  // failure is harmless (stale/expired query)
}

void handleStart() {
  const int64_t oldId = s.dashboardId;
  s.dashboardId = 0;  // force creation of a fresh message at the bottom of the chat
  setLastCommandWithTime("Dashboard created", "");
  const PcSnapshot snap = pcMonitorSnapshot();
  const TgOutcome o = pushDashboard(snap);
  if (o == TG_OK) {
    s.lastEditMs = millis();
    s.hasEdited = true;
    s.dirty = false;
    s.renderedVersion = snap.statusVersion;
    s.esp32Note[0] = '\0';
    if (oldId > 0) {  // best effort: remove the previous dashboard so only one exists
      if (tgBuildDeleteMessage(s.creds.ownerId, oldId, bodyBuf, sizeof bodyBuf)) {
        call("deleteMessage", bodyBuf, 10000);
      }
    }
  } else {
    s.dashboardId = oldId;  // keep the old one; heartbeat continues
    s.dirty = true;
    if (tgOutcomeNeedsBackoff(o)) scheduleRetry(o);
  }
}

void handleWake(const TgUpdate& u) {
  const WakeResult wr = wakeServiceRequest(3000);
  const PcSnapshot snap = pcMonitorSnapshot();
  const uint32_t now = millis();
  char answer[64];
  switch (wr.code) {
    case WAKE_SENT: {
      bump(cWakes);
      s.watch.start(now, snap.status == PC_ONLINE);
      if (snap.status == PC_ONLINE) {
        setLastCommandWithTime("Wake packet sent", " (PC already online per last check)");
        snprintf(answer, sizeof answer, "Packet sent (PC already online)");
      } else {
        setLastCommandWithTime("Wake packet sent", " - waiting for PC");
        snprintf(answer, sizeof answer, "Wake packet sent");
      }
      pcMonitorSetFast(s.watch.waiting());
      break;
    }
    case WAKE_COOLDOWN: {
      char line[sizeof s.lastCommand];
      snprintf(line, sizeof line, "Wake already sent %lu s ago (repeat tap ignored)",
               static_cast<unsigned long>(wr.secondsSinceLast));
      setLastCommand(line);
      // The earlier packet (e.g. Moonlight's) is on its way: still watch for the PC.
      if (!s.watch.waiting() && snap.status != PC_ONLINE) {
        s.watch.start(now, false);
        pcMonitorSetFast(true);
      }
      snprintf(answer, sizeof answer, "Already sent %lu s ago",
               static_cast<unsigned long>(wr.secondsSinceLast));
      break;
    }
    case WAKE_NO_WIFI:
      setLastCommandWithTime("Wake FAILED (LAN not ready)", "");
      snprintf(answer, sizeof answer, "Failed: ESP32 LAN not ready");
      break;
    case WAKE_SEND_FAILED:
      setLastCommandWithTime("Wake FAILED (LAN broadcast error)", "");
      snprintf(answer, sizeof answer, "Failed: broadcast error");
      break;
    case WAKE_NOT_CONFIGURED:
      setLastCommandWithTime("Wake FAILED (PC MAC not configured)", "");
      snprintf(answer, sizeof answer, "Failed: MAC not configured");
      break;
    default:
      setLastCommandWithTime("Wake FAILED (relay did not respond)", "");
      snprintf(answer, sizeof answer, "Failed: relay not responding");
      break;
  }
  answerCallback(u.callbackId, answer);
}

void handleRefresh(const TgUpdate& u) {
  const uint32_t now = millis();
  if (s.hasRefreshed &&
      static_cast<uint32_t>(now - s.lastRefreshMs) < TG_REFRESH_COOLDOWN_MS) {
    answerCallback(u.callbackId, "Just refreshed");
    return;
  }
  s.hasRefreshed = true;
  s.lastRefreshMs = now;
  answerCallback(u.callbackId, "Checking PC...");
  pcMonitorCheckNow(8000);
  setLastCommandWithTime("Status refreshed", "");
}

// Processes one authorized-or-not update. Returns normally in every case.
void handleUpdate(const TgUpdate& u) {
  if (!s.dedupe.accept(u.updateId)) return;  // replay: never execute twice
  if (!tgIsAuthorized(u, s.creds.ownerId)) {
    bump(cUnauthorized);
    if (u.kind != TG_UPDATE_OTHER) {
      Serial.printf("Telegram: ignored update from non-authorized sender (user id %lld)\n",
                    static_cast<long long>(u.fromId));
    }
    return;  // silent: strangers learn nothing about the bot
  }
  if (u.kind == TG_UPDATE_MESSAGE) {
    if (tgIsStartCommand(u.message.text)) handleStart();
    return;
  }
  if (u.kind == TG_UPDATE_CALLBACK) {
    if (strcmp(u.data, TG_CB_WAKE) == 0) {
      handleWake(u);
    } else if (strcmp(u.data, TG_CB_REFRESH) == 0) {
      handleRefresh(u);
    } else {
      answerCallback(u.callbackId, "Unknown button");
    }
  }
}

// ---- session ------------------------------------------------------------------------------

// Counts and discards everything Telegram has queued, executing nothing. Used at boot
// and after an outage so a "Wake" tapped while the ESP32 was unreachable can never
// fire hours later.
bool flushBacklog(uint32_t* discardedOut) {
  uint32_t discardedCommands = 0;
  for (int round = 0; round < 20; ++round) {
    if (!tgBuildGetUpdates(s.dedupe.nextOffset(), 0, TG_MAX_UPDATES, bodyBuf, sizeof bodyBuf)) {
      return false;
    }
    const TgHttpResult r = netPost(s.creds.token, "getUpdates", bodyBuf, strlen(bodyBuf),
                                       respBuf, sizeof respBuf, 15000);
    memset(&resp, 0, sizeof resp);
    if (r.httpCode > 0 && !r.overflow) tgParseResponse(respBuf, r.bodyLen, &resp);
    TgOutcome o = tgClassify(r.httpCode, r.overflow, resp);
    if (o != TG_OK) {
      int64_t id = 0;
      if ((o == TG_BAD_RESPONSE) && tgScanMaxUpdateId(respBuf, r.bodyLen, &id)) {
        s.dedupe.markSeen(id);  // oversized/unparseable update: skip past it
        ++discardedCommands;
        continue;
      }
      bump(cFailures);
      logFailure("getUpdates(flush)", o, r.httpCode, resp.parsed ? resp.description : "");
      if (o == TG_NET_ERROR || o == TG_BAD_RESPONSE || o == TG_SERVER_ERROR) s.net->reset();
      *discardedOut = discardedCommands;
      return false;
    }
    s.hadSuccess = true;
    s.lastSuccessMs = millis();
    if (resp.updateCount == 0) {
      *discardedOut = discardedCommands;
      return true;  // an empty reply also confirms the previous batch
    }
    for (size_t i = 0; i < resp.updateCount; ++i) {
      const TgUpdate& u = resp.updates[i];
      if (tgIsAuthorized(u, s.creds.ownerId)) ++discardedCommands;
      s.dedupe.markSeen(u.updateId);
    }
  }
  *discardedOut = discardedCommands;
  return true;  // cap reached; anything left is handled normally
}

// Runs the not-yet-done steps of session setup. Returns true when all are done.
bool startSession() {
  if (!s.stepMeDone) {
    const TgOutcome o = call("getMe", "{}", 15000);
    if (o != TG_OK) {
      scheduleRetry(o);
      return false;
    }
    s.stepMeDone = true;
    s.backoff.reset();
  }
  if (!s.stepFlushDone) {
    uint32_t discarded = 0;
    if (s.flushPending) {
      if (!flushBacklog(&discarded)) {
        s.holdUntilMs = millis() + s.backoff.nextDelayMs(esp_random());
        s.holding = true;
        return false;
      }
      s.everFlushed = true;
      s.flushPending = false;
      if (discarded > 0) {
        bump(cDiscarded, discarded);
        char line[sizeof s.lastCommand];
        snprintf(line, sizeof line, "%lu command(s) tapped while offline were discarded",
                 static_cast<unsigned long>(discarded));
        setLastCommand(line);
        Serial.printf("Telegram: discarded %lu stale queued command(s)\n",
                      static_cast<unsigned long>(discarded));
      }
    }
    s.stepFlushDone = true;
  }
  if (!s.stepDashDone) {
    if (s.dashboardId > 0) {
      s.dirty = true;  // refresh the existing dashboard with the "back online" note
      updateDashboard(true);  // one attempt; a failure is retried by the polling loop
    }
    // Deliberately not a blocking step: commands must work even if editing the
    // dashboard keeps failing for some reason.
    s.stepDashDone = true;
  }
  return true;
}

void onPhaseChange(TgPhase from, TgPhase to) {
  Serial.printf("Telegram: %s -> %s\n", tgPhaseName(from), tgPhaseName(to));
  if (to == TGP_WAIT_WIFI || to == TGP_NO_CREDENTIALS) {
    s.net->reset();  // nothing may be reused after a Wi-Fi loss (new DNS/TCP/TLS later)
  }
  if (to == TGP_START_SESSION) {
    const uint32_t now = millis();
    s.stepMeDone = s.stepFlushDone = s.stepDashDone = false;
    s.holding = false;
    s.net->reset();  // fresh DNS lookup + TCP + TLS handshake for every session
    // Stale queued taps are flushed on the first session after boot and whenever the
    // previous session was interrupted longer than TG_SESSION_GAP_MS.
    s.flushPending = !s.everFlushed ||
                     tgSessionIsStale(s.hadSuccess, now, s.lastSuccessMs, TG_SESSION_GAP_MS);
    // What the reader should be told about this (re)start:
    if (s.firstSessionSinceBoot) {
      // e.g. "restarted: power-on", "restarted: brownout (supply voltage dip)"
      snprintf(s.esp32Note, sizeof s.esp32Note, "restarted: %s", healthResetSummary());
    } else if (s.hadSuccess) {
      const uint32_t outageSec = static_cast<uint32_t>(now - s.lastSuccessMs) / 1000u;
      if (outageSec >= 60) {
        snprintf(s.esp32Note, sizeof s.esp32Note, "back after %lu min outage",
                 static_cast<unsigned long>((outageSec + 59) / 60));
      }
    }
    s.firstSessionSinceBoot = false;
    bump(cSessions);
  }
  if (to == TGP_POLLING) {
    Serial.println("Telegram: session ready (token accepted, polling for commands)");
  }
}

void loadCredentialsIfChanged() {
  if (!credentialsChanged) return;
  credentialsChanged = false;
  freeCredentials();
  s.haveCreds = tgStoreLoad(&s.creds);
  publishedHasCreds = s.haveCreds;
  // a new/cleared identity must not inherit any session or dashboard state
  s.dedupe.reset();
  s.everFlushed = false;
  s.dashboardId = s.haveCreds ? tgStoreLoadDashboardId(s.creds.ownerId) : 0;
  s.recreateWanted = false;
  s.hasEdited = false;
  s.dirty = false;
  s.holding = false;
  s.firstSessionSinceBoot = true;
  s.noCredsHinted = false;
  s.net->reset();
  s.phase = TGP_WAIT_WIFI;  // re-enter the normal path; the transition table does the rest
  if (s.haveCreds) {
    Serial.println("Telegram: credentials loaded (token not shown)");
  }
}

void ensureClock() {
  const uint32_t now = millis();
  if (!s.sntpKicked || static_cast<uint32_t>(now - s.lastSntpKickMs) >= 30000) {
    // (Re)start SNTP; certificate validation needs real time. Local TZ for the dashboard.
    configTzTime(DASHBOARD_TZ, NTP_SERVER_1, NTP_SERVER_2, NTP_SERVER_3);
    s.sntpKicked = true;
    s.lastSntpKickMs = now;
  }
}

// True if a dashboard exists (or must be recreated) and its content is out of date.
bool dashboardPending() {
  if (s.dashboardId <= 0 && !s.recreateWanted) return false;
  return s.dirty || pcMonitorSnapshot().statusVersion != s.renderedVersion;
}

void pollOnce() {
  // dashboard first: cheap and keeps the display fresh between long polls
  updateDashboard(false);

  if (s.holding) {
    const uint32_t left = holdRemainingMs();
    if (left > 0) {
      sleepUnlessChanged(left);
      return;
    }
    s.holding = false;
  }

  // Short polls while a woken PC is being watched or an edit is waiting for its turn
  // (rate limit), so the display never lags behind by a whole long-poll period.
  const unsigned timeoutS = (s.watch.waiting() || dashboardPending()) ? TG_POLL_TIMEOUT_FAST_S
                                                                      : TG_POLL_TIMEOUT_S;
  if (!tgBuildGetUpdates(s.dedupe.nextOffset(), timeoutS, TG_MAX_UPDATES, bodyBuf,
                         sizeof bodyBuf)) {
    return;
  }
  const TgHttpResult r = netPost(s.creds.token, "getUpdates", bodyBuf, strlen(bodyBuf),
                                     respBuf, sizeof respBuf, (timeoutS + 10) * 1000UL);
  memset(&resp, 0, sizeof resp);
  if (r.httpCode > 0 && !r.overflow) tgParseResponse(respBuf, r.bodyLen, &resp);
  const TgOutcome o = tgClassify(r.httpCode, r.overflow, resp);

  if (o == TG_OK) {
    s.hadSuccess = true;
    s.lastSuccessMs = millis();
    s.backoff.reset();
    s.badParseStreak = 0;
    bump(cPollsOk);
    for (size_t i = 0; i < resp.updateCount; ++i) handleUpdate(resp.updates[i]);
    if (resp.updateCount > 0) updateDashboard(false);  // show the command result now
    return;
  }

  bump(cFailures);
  logFailure("getUpdates", o, r.httpCode, resp.parsed ? resp.description : "");
  if (o == TG_NET_ERROR || o == TG_BAD_RESPONSE || o == TG_HTTP_ERROR ||
      o == TG_SERVER_ERROR) {
    s.net->reset();
  }

  // Poison-update protection: an oversized or unparseable reply must not wedge polling.
  if (o == TG_BAD_RESPONSE) {
    ++s.badParseStreak;
    int64_t id = 0;
    if ((r.overflow || s.badParseStreak >= 2) && tgScanMaxUpdateId(respBuf, r.bodyLen, &id)) {
      s.dedupe.markSeen(id);
      s.badParseStreak = 0;
      bump(cDiscarded);
      Serial.println("Telegram: skipped an oversized/unreadable update");
    }
  }
  scheduleRetry(o);
}

void taskMain(void*) {
  s.net = new TgNet();
  feedWatchdog();
  watchdogArmed = true;
  for (;;) {
    feedWatchdog();
    loadCredentialsIfChanged();

    const bool wifiUp = WiFi.status() == WL_CONNECTED;
    const bool timeValid = timeLooksValid(static_cast<int64_t>(time(nullptr)));
    TgLinkInputs in;
    in.hasCredentials = s.haveCreds;
    in.wifiUp = wifiUp;
    in.timeValid = timeValid;
    in.sessionStarted = s.stepMeDone && s.stepFlushDone && s.stepDashDone;
    in.sessionStale = tgSessionIsStale(s.hadSuccess, millis(), s.lastSuccessMs, TG_SESSION_GAP_MS);

    const TgPhase next = tgNextPhase(s.phase, in);
    if (next != s.phase) onPhaseChange(s.phase, next);
    s.phase = next;
    publishedPhase = s.phase;

    switch (s.phase) {
      case TGP_NO_CREDENTIALS:
        if (!s.noCredsHinted) {
          s.noCredsHinted = true;
          Serial.println("Telegram: not provisioned (no bot token / user id stored). "
                         "Run tools\\provision_telegram.ps1. Wake relay is unaffected.");
        }
        waitForEvent(30000);  // provisioning notifies this task
        break;
      case TGP_WAIT_WIFI:
        waitForEvent(5000);   // the Wi-Fi "got IP" event notifies this task
        break;
      case TGP_WAIT_TIME:
        ensureClock();
        waitForEvent(500);    // SNTP usually answers within a second or two
        break;
      case TGP_START_SESSION:
        if (s.holding && holdRemainingMs() > 0) {
          sleepUnlessChanged(holdRemainingMs());
        } else {
          s.holding = false;
          if (!startSession() && !s.holding) sleepUnlessChanged(500);
        }
        break;
      case TGP_POLLING:
        pollOnce();
        break;
    }
    cStackFree = uxTaskGetStackHighWaterMark(nullptr);
    vTaskDelay(1);
  }
}

}  // namespace

void tgServiceStart() {
  // Core 0 (with the Wi-Fi stack), priority 1: TLS crypto never competes with the relay
  // loop on core 1. 20 KB stack: mbedTLS handshakes are stack hungry.
  xTaskCreatePinnedToCore(taskMain, "tgsvc", 20480, nullptr, 1, &taskHandle, 0);
}

void tgServiceNotifyCredentialsChanged() {
  credentialsChanged = true;
  if (taskHandle != nullptr) xTaskNotifyGive(taskHandle);
}

void tgServiceNotifyNetworkEvent() {
  if (taskHandle != nullptr) xTaskNotifyGive(taskHandle);
}

bool tgServiceWatchdogArmed() { return watchdogArmed; }
uint32_t tgServiceLastProgressMs() { return lastProgressMs; }

bool tgServiceLastTraffic(uint32_t* msOut) {
  if (!hadTraffic) return false;
  *msOut = lastTrafficMs;
  return true;
}

TgServiceInfo tgServiceInfo() {
  TgServiceInfo info;
  info.phase = publishedPhase;
  info.hasCredentials = publishedHasCreds;
  info.sessions = cSessions;
  info.pollsOk = cPollsOk;
  info.failures = cFailures;
  info.unauthorized = cUnauthorized;
  info.wakes = cWakes;
  info.discarded = cDiscarded;
  info.stackFreeBytes = cStackFree;
  return info;
}
