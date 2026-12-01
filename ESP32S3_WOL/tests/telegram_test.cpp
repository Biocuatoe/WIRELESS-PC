// Host-side tests for the Telegram layer (pure logic only -- no radio, no TLS, no
// Telegram). Build/run:
//   g++ -std=c++11 -Wall -Wextra -o telegram_test.exe tests/telegram_test.cpp
//
// Token-shaped values are assembled at run time so the source tree never contains a
// string that looks like a real bot token.

#include "../tg_dashboard.h"
#include "../tg_protocol.h"
#include "../tg_provision.h"
#include "../wake_decision.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <string>

static int checks = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    ++checks;                                                                \
    if (!(cond)) {                                                           \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                       \
      return 1;                                                              \
    }                                                                        \
  } while (0)

static const int64_t OWNER = 1234567890;
static const int64_t STRANGER = 987654321;

static std::string callbackUpdate(long long updateId, long long fromId, bool fromIsBot,
                                  long long chatId, const char* chatType,
                                  const char* data) {
  char buf[2048];
  snprintf(buf, sizeof buf,
           "{\"update_id\":%lld,\"callback_query\":{\"id\":\"4382901745\","
           "\"from\":{\"id\":%lld,\"is_bot\":%s,\"first_name\":\"Alex\\ud83d\\ude00\","
           "\"username\":\"alex\",\"language_code\":\"en\"},"
           "\"message\":{\"message_id\":77,\"from\":{\"id\":7000000001,\"is_bot\":true,"
           "\"first_name\":\"HomePC\",\"username\":\"HomePCBot\"},"
           "\"chat\":{\"id\":%lld,\"first_name\":\"Alex\",\"type\":\"%s\"},"
           "\"date\":1763150000,\"text\":\"HOME PC CONTROL\\n\\nPC: ONLINE\","
           "\"reply_markup\":{\"inline_keyboard\":[[{\"text\":\"WAKE PC\","
           "\"callback_data\":\"wake\"}],[{\"text\":\"REFRESH STATUS\","
           "\"callback_data\":\"refresh\"}]]}},\"chat_instance\":\"-7340197\","
           "\"data\":\"%s\"}}",
           updateId, fromId, fromIsBot ? "true" : "false", chatId, chatType, data);
  return buf;
}

static std::string messageUpdate(long long updateId, long long fromId, long long chatId,
                                 const char* chatType, const char* text) {
  char buf[1024];
  snprintf(buf, sizeof buf,
           "{\"update_id\":%lld,\"message\":{\"message_id\":5,\"from\":{\"id\":%lld,"
           "\"is_bot\":false,\"first_name\":\"Alex\"},\"chat\":{\"id\":%lld,"
           "\"first_name\":\"Alex\",\"type\":\"%s\"},\"date\":1763150000,"
           "\"text\":\"%s\",\"entities\":[{\"offset\":0,\"length\":6,"
           "\"type\":\"bot_command\"}]}}",
           updateId, fromId, chatId, chatType, text);
  return buf;
}

static std::string envelope(const std::string& updates) {
  return "{\"ok\":true,\"result\":[" + updates + "]}";
}

static bool parse(const std::string& body, TgResponse* r) {
  return tgParseResponse(body.c_str(), body.size(), r);
}

static int testJsonReader() {
  {
    const char text[] = " { \"a\" : 12 , \"b\":[1, 2.5e3, {\"x\":null}], \"s\":\"q\\\"\\\\\\n\\u0041\" } ";
    JsonReader r(text, strlen(text));
    CHECK(r.beginObject());
    char key[8];
    int64_t a = 0;
    char s[16] = {};
    int seen = 0;
    while (r.nextMember(key, sizeof key)) {
      if (!strcmp(key, "a")) { CHECK(r.readInt64(&a)); ++seen; }
      else if (!strcmp(key, "s")) { CHECK(r.readString(s, sizeof s)); ++seen; }
      else CHECK(r.skipValue());
    }
    CHECK(r.ok());
    CHECK(r.atEnd());
    CHECK(seen == 2 && a == 12);
    CHECK(strcmp(s, "q\"\\\nA") == 0);
  }
  {  // truncation never overflows and is reported
    const char text[] = "\"abcdefghij\"";
    JsonReader r(text, strlen(text));
    char out[5];
    memset(out, 'X', sizeof out);
    CHECK(r.readString(out, sizeof out));
    CHECK(strcmp(out, "abcd") == 0);
    CHECK(r.lastStringTruncated());
  }
  {  // an over-long KEY is reported as "" so it cannot alias a prefix
    const char text[] = "{\"update_idXXXXXXXXXXXXXXXXXXXXX\":1}";
    JsonReader r(text, strlen(text));
    char key[10];
    CHECK(r.beginObject());
    CHECK(r.nextMember(key, sizeof key));
    CHECK(key[0] == '\0');
  }
  {  // surrogate pair and non-ASCII escape become a single '?'
    const char text[] = "\"a\\ud83d\\ude00b\\u00e9\"";
    JsonReader r(text, strlen(text));
    char out[16];
    CHECK(r.readString(out, sizeof out));
    CHECK(strcmp(out, "a?b?") == 0);
  }
  const char* bad[] = {
      "{\"a\":1,}", "{\"a\" 1}", "{a:1}", "[1,2,]", "[1 2]", "{\"a\":01}", "{\"a\":1.}",
      "{\"a\":\"unterminated}", "{\"a\":\"bad\\q\"}", "{\"a\":tru}", "{\"a\":[}",
      "{\"a\":\"ctl\x01\"}", "", "{", "{\"a\":-}"};
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
    JsonReader r(bad[i], strlen(bad[i]));
    const bool good = r.skipValue() && r.atEnd();
    CHECK(!good);
  }
  {  // nesting bomb is rejected, not recursed into
    std::string deep(200, '[');
    deep += std::string(200, ']');
    JsonReader r(deep.c_str(), deep.size());
    CHECK(!r.skipValue());
    CHECK(!r.ok());
  }
  {  // integers: 18 digits ok, 19 rejected, fraction rejected, negative ok
    const char* t1 = "123456789012345678";
    JsonReader a(t1, strlen(t1));
    int64_t v = 0;
    CHECK(a.readInt64(&v) && v == 123456789012345678LL);
    const char* t2 = "1234567890123456789";
    JsonReader b(t2, strlen(t2));
    CHECK(!b.readInt64(&v));
    const char* t3 = "12.5";
    JsonReader c(t3, strlen(t3));
    CHECK(!c.readInt64(&v));
    const char* t4 = "-1001234567890";
    JsonReader d(t4, strlen(t4));
    CHECK(d.readInt64(&v) && v == -1001234567890LL);
  }
  return 0;
}

static int testUpdateParsingAndAuth() {
  TgResponse r;
  {  // empty
    CHECK(parse(envelope(""), &r));
    CHECK(r.ok && r.updateCount == 0 && !r.hasMaxUpdateId);
  }
  {  // owner presses WAKE in the private chat: sender is the presser, not the bot
    CHECK(parse(envelope(callbackUpdate(100, OWNER, false, OWNER, "private", "wake")), &r));
    CHECK(r.updateCount == 1 && r.maxUpdateId == 100);
    const TgUpdate& u = r.updates[0];
    CHECK(u.kind == TG_UPDATE_CALLBACK);
    CHECK(u.fromId == OWNER && !u.fromIsBot);
    CHECK(u.message.chatId == OWNER && u.message.messageId == 77);
    CHECK(strcmp(u.data, TG_CB_WAKE) == 0);
    CHECK(strcmp(u.callbackId, "4382901745") == 0);
    CHECK(tgIsAuthorized(u, OWNER));
  }
  {  // stranger presses a button (e.g. dashboard forwarded) -> rejected
    CHECK(parse(envelope(callbackUpdate(101, STRANGER, false, OWNER, "private", "wake")), &r));
    CHECK(!tgIsAuthorized(r.updates[0], OWNER));
  }
  {  // owner id but in a group chat -> rejected
    CHECK(parse(envelope(callbackUpdate(102, OWNER, false, -1001122334455LL, "supergroup", "wake")), &r));
    CHECK(!tgIsAuthorized(r.updates[0], OWNER));
  }
  {  // private chat but chat id is not the owner -> rejected
    CHECK(parse(envelope(callbackUpdate(103, OWNER, false, STRANGER, "private", "wake")), &r));
    CHECK(!tgIsAuthorized(r.updates[0], OWNER));
  }
  {  // a bot with the owner's id cannot exist, but is_bot is still refused
    CHECK(parse(envelope(callbackUpdate(104, OWNER, true, OWNER, "private", "wake")), &r));
    CHECK(!tgIsAuthorized(r.updates[0], OWNER));
  }
  {  // /start from the owner and from a stranger
    CHECK(parse(envelope(messageUpdate(110, OWNER, OWNER, "private", "/start")), &r));
    CHECK(r.updates[0].kind == TG_UPDATE_MESSAGE);
    CHECK(tgIsAuthorized(r.updates[0], OWNER) && tgIsStartCommand(r.updates[0].message.text));
    CHECK(parse(envelope(messageUpdate(111, STRANGER, STRANGER, "private", "/start")), &r));
    CHECK(!tgIsAuthorized(r.updates[0], OWNER));
  }
  {  // "owner not configured" (0) and negative ids never authorize anything
    CHECK(parse(envelope(messageUpdate(112, 0, 0, "private", "/start")), &r));
    CHECK(!tgIsAuthorized(r.updates[0], 0));
    CHECK(!tgIsAuthorized(r.updates[0], -5));
  }
  CHECK(tgIsStartCommand("/start") && tgIsStartCommand("/start abc") &&
        tgIsStartCommand("/start@HomePCBot"));
  CHECK(!tgIsStartCommand("/startx") && !tgIsStartCommand("start") && !tgIsStartCommand("/stop") &&
        !tgIsStartCommand(""));
  {  // unsupported update type still advances the offset; kind is OTHER (ignored)
    CHECK(parse(envelope("{\"update_id\":120,\"edited_message\":{\"message_id\":1,"
                         "\"chat\":{\"id\":1,\"type\":\"private\"},\"text\":\"hi\"}}"), &r));
    CHECK(r.updateCount == 1 && r.updates[0].kind == TG_UPDATE_OTHER && r.maxUpdateId == 120);
    CHECK(!tgIsAuthorized(r.updates[0], OWNER));
  }
  {  // more than TG_MAX_UPDATES: extras stay unconfirmed
    std::string many;
    for (int i = 0; i < 8; ++i) {
      if (i) many += ",";
      many += messageUpdate(200 + i, OWNER, OWNER, "private", "x");
    }
    CHECK(parse(envelope(many), &r));
    CHECK(r.updateCount == TG_MAX_UPDATES && r.moreUpdatesPending);
    CHECK(r.maxUpdateId == 200 + static_cast<int64_t>(TG_MAX_UPDATES) - 1);
  }
  {  // update without update_id is unusable
    CHECK(!parse(envelope("{\"message\":{\"message_id\":1}}"), &r));
  }
  {  // long text / data truncated: can never equal a command
    const std::string longData(100, 'w');
    CHECK(parse(envelope(callbackUpdate(130, OWNER, false, OWNER, "private", longData.c_str())), &r));
    CHECK(strcmp(r.updates[0].data, TG_CB_WAKE) != 0);
    CHECK(strlen(r.updates[0].data) == sizeof(r.updates[0].data) - 1);
  }
  {  // sendMessage / editMessageText results
    CHECK(parse("{\"ok\":true,\"result\":{\"message_id\":4242,\"from\":{\"id\":1,\"is_bot\":true},"
                "\"chat\":{\"id\":5,\"type\":\"private\"},\"date\":1,\"text\":\"x\"}}", &r));
    CHECK(r.ok && r.hasResultMessageId && r.resultMessageId == 4242);
    CHECK(parse("{\"ok\":true,\"result\":true}", &r));
    CHECK(r.resultIsBool && r.resultBool && !r.hasResultMessageId);
    CHECK(parse("{\"ok\":true,\"result\":{\"id\":7,\"is_bot\":true,\"first_name\":\"B\","
                "\"username\":\"b_bot\",\"can_join_groups\":true}}", &r));  // getMe
    CHECK(r.ok && !r.hasResultMessageId);
  }
  {  // trailing garbage and missing "ok" are rejected
    CHECK(!parse("{\"ok\":true,\"result\":[]} extra", &r));
    CHECK(!parse("{\"result\":[]}", &r));
    CHECK(!parse("<html>502 Bad Gateway</html>", &r));
    CHECK(!parse("", &r));
  }
  return 0;
}

static int testScanMaxUpdateId() {
  int64_t id = 0;
  const char broken[] = "{\"ok\":true,\"result\":[{\"update_id\":300,\"message\":{BROKEN},"
                        "{\"update_id\": 305,\"x\":";
  CHECK(tgScanMaxUpdateId(broken, strlen(broken), &id) && id == 305);
  // a user-typed forgery inside a JSON string is escaped (\"update_id\":) and ignored
  const char forged[] = "{\"result\":[{\"update_id\":400,\"message\":{\"text\":"
                        "\"x \\\"update_id\\\":999999 y\"} BROKEN";
  CHECK(tgScanMaxUpdateId(forged, strlen(forged), &id) && id == 400);
  CHECK(!tgScanMaxUpdateId("no ids here", 11, &id));
  CHECK(!tgScanMaxUpdateId(nullptr, 0, &id));
  return 0;
}

static int testClassifyAndRetry() {
  TgResponse r;
  auto classify = [&](int http, const char* body, bool overflow = false) {
    const bool parsed = tgParseResponse(body, strlen(body), &r);
    (void)parsed;
    return tgClassify(http, overflow, r);
  };
  CHECK(classify(200, "{\"ok\":true,\"result\":[]}") == TG_OK);
  // transport errors are the HTTP client's negative codes
  CHECK(classify(-1, "") == TG_NET_ERROR);
  CHECK(classify(-11, "") == TG_NET_ERROR);
  CHECK(classify(0, "") == TG_NET_ERROR);
  // API-level errors are distinct from network errors
  CHECK(classify(400, "{\"ok\":false,\"error_code\":400,\"description\":\"Bad Request: message is not modified: specified new message content and reply markup are exactly the same\"}") == TG_NOT_MODIFIED);
  CHECK(classify(400, "{\"ok\":false,\"error_code\":400,\"description\":\"Bad Request: message to edit not found\"}") == TG_MESSAGE_GONE);
  CHECK(classify(400, "{\"ok\":false,\"error_code\":400,\"description\":\"Bad Request: MESSAGE_ID_INVALID\"}") == TG_MESSAGE_GONE);
  CHECK(classify(400, "{\"ok\":false,\"error_code\":400,\"description\":\"Bad Request: message can't be edited\"}") == TG_MESSAGE_GONE);
  CHECK(classify(400, "{\"ok\":false,\"error_code\":400,\"description\":\"Bad Request: chat not found\"}") == TG_BAD_REQUEST);
  CHECK(classify(401, "{\"ok\":false,\"error_code\":401,\"description\":\"Unauthorized\"}") == TG_UNAUTHORIZED);
  CHECK(classify(403, "{\"ok\":false,\"error_code\":403,\"description\":\"Forbidden: bot was blocked by the user\"}") == TG_FORBIDDEN);
  CHECK(classify(409, "{\"ok\":false,\"error_code\":409,\"description\":\"Conflict: terminated by other getUpdates request\"}") == TG_CONFLICT);
  CHECK(classify(429, "{\"ok\":false,\"error_code\":429,\"description\":\"Too Many Requests: retry after 7\",\"parameters\":{\"retry_after\":7}}") == TG_RATE_LIMITED);
  CHECK(r.retryAfter == 7);
  CHECK(classify(502, "{\"ok\":false,\"error_code\":502,\"description\":\"Bad Gateway\"}") == TG_SERVER_ERROR);
  CHECK(classify(404, "{\"ok\":false,\"error_code\":404,\"description\":\"Not Found\"}") == TG_API_OTHER);
  // HTTP failures with no API envelope (proxy / captive portal / outage page)
  CHECK(classify(502, "<html>Bad Gateway</html>") == TG_SERVER_ERROR);
  CHECK(classify(503, "") == TG_SERVER_ERROR);
  CHECK(classify(429, "Too Many Requests") == TG_RATE_LIMITED);
  CHECK(classify(302, "<html>login</html>") == TG_HTTP_ERROR);
  CHECK(classify(200, "<html>captive portal</html>") == TG_BAD_RESPONSE);
  CHECK(classify(200, "{\"ok\":true,\"result\":[]}", true) == TG_BAD_RESPONSE);  // overflow
  CHECK(classify(200, "{\"ok\":false,\"error_code\":500,\"description\":\"x\"}") == TG_SERVER_ERROR);

  // which outcomes back off vs. are handled in place
  CHECK(tgOutcomeNeedsBackoff(TG_NET_ERROR) && tgOutcomeNeedsBackoff(TG_RATE_LIMITED) &&
        tgOutcomeNeedsBackoff(TG_UNAUTHORIZED) && tgOutcomeNeedsBackoff(TG_CONFLICT));
  CHECK(!tgOutcomeNeedsBackoff(TG_OK) && !tgOutcomeNeedsBackoff(TG_NOT_MODIFIED) &&
        !tgOutcomeNeedsBackoff(TG_MESSAGE_GONE) && !tgOutcomeNeedsBackoff(TG_BAD_REQUEST));

  // retry delays are bounded in every case
  Backoff b(2000, 60000);
  CHECK(tgRetryDelayMs(TG_RATE_LIMITED, 7, b, 0) == 7500);
  CHECK(tgRetryDelayMs(TG_RATE_LIMITED, 0, b, 0) == 1500);       // missing -> 1 s
  CHECK(tgRetryDelayMs(TG_RATE_LIMITED, 99999, b, 0) == 120500); // capped at 120 s
  CHECK(tgRetryDelayMs(TG_UNAUTHORIZED, 0, b, 0) == 600000);
  CHECK(tgRetryDelayMs(TG_FORBIDDEN, 0, b, 0) == 600000);
  CHECK(tgRetryDelayMs(TG_CONFLICT, 0, b, 0) == 30000);
  CHECK(b.failures() == 0);  // none of the above consumed the transient backoff
  CHECK(tgRetryDelayMs(TG_NET_ERROR, 0, b, 0) == 2000);
  CHECK(tgRetryDelayMs(TG_SERVER_ERROR, 0, b, 0) == 4000);
  return 0;
}

static int testBackoff() {
  Backoff b(2000, 60000);
  const uint32_t expected[] = {2000, 4000, 8000, 16000, 32000, 60000, 60000, 60000};
  for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
    CHECK(b.nextDelayMs() == expected[i]);
  }
  b.reset();
  CHECK(b.failures() == 0 && b.nextDelayMs() == 2000);
  // never overflows or exceeds the cap, even after an absurd number of failures
  Backoff c(15000, 60000);
  for (int i = 0; i < 100000; ++i) {
    const uint32_t d = c.nextDelayMs(static_cast<uint32_t>(i) * 2654435761u);
    CHECK(d >= 15000 && d <= 60000);
  }
  // Wi-Fi style schedule: 15, 30, 60, 60
  Backoff w(15000, 60000);
  CHECK(w.nextDelayMs() == 15000 && w.nextDelayMs() == 30000 && w.nextDelayMs() == 60000 &&
        w.nextDelayMs() == 60000);
  // jitter stays within +/-20 % of the unjittered value (clamped to [min,max])
  for (uint32_t rnd = 1; rnd < 2000; ++rnd) {
    Backoff j(2000, 60000);
    j.nextDelayMs();
    j.nextDelayMs();  // next unjittered step is 8000
    const uint32_t d = j.nextDelayMs(rnd);
    CHECK(d >= 6400 && d <= 9600);
  }
  return 0;
}

static int testPcStatusTracker() {
  PcStatusTracker t(3);
  CHECK(t.status() == PC_UNKNOWN);
  CHECK(!t.onProbe(false) && t.status() == PC_UNKNOWN);        // 1 timeout proves nothing
  CHECK(!t.onProbe(false) && t.status() == PC_UNKNOWN);
  CHECK(t.onProbe(false) && t.status() == PC_OFFLINE);         // 3rd consecutive failure
  CHECK(!t.onProbe(false) && t.status() == PC_OFFLINE);
  CHECK(t.onProbe(true) && t.status() == PC_ONLINE);           // first success
  CHECK(!t.onProbe(true));
  CHECK(!t.onProbe(false) && !t.onProbe(false) && t.status() == PC_ONLINE);  // 2 blips
  CHECK(!t.onProbe(true) && t.consecutiveFailures() == 0);                   // blip resets
  CHECK(!t.onProbe(false) && !t.onProbe(false) && t.status() == PC_ONLINE);
  CHECK(t.onProbe(false) && t.status() == PC_OFFLINE);
  // ESP32 itself lost the LAN: say UNKNOWN, never OFFLINE
  CHECK(t.onLanUnavailable() && t.status() == PC_UNKNOWN);
  CHECK(!t.onLanUnavailable());
  CHECK(!t.onProbe(false) && t.status() == PC_UNKNOWN);        // failure count restarted
  PcStatusTracker one(1);
  CHECK(one.onProbe(false) && one.status() == PC_OFFLINE);
  PcStatusTracker zero(0);                                    // clamped to 1
  CHECK(zero.onProbe(false) && zero.status() == PC_OFFLINE);
  CHECK(strcmp(pcStatusName(PC_ONLINE), "ONLINE") == 0 &&
        strcmp(pcStatusName(PC_OFFLINE), "OFFLINE") == 0 &&
        strcmp(pcStatusName(PC_UNKNOWN), "UNKNOWN") == 0);
  return 0;
}

static int testWakeWatch() {
  const uint32_t timeout = 300000;
  {  // accepted wake is NOT "online": stays WAITING until a probe succeeds
    WakeWatch w;
    CHECK(w.state() == WakeWatch::IDLE);
    w.start(1000, false);
    CHECK(w.waiting());
    CHECK(!w.update(2000, false, timeout) && w.waiting());
    CHECK(w.update(46000, true, timeout) && w.state() == WakeWatch::CONFIRMED);
    CHECK(w.resolvedAfterMs() == 45000);
    CHECK(!w.update(50000, true, timeout));  // final
  }
  {  // never comes up
    WakeWatch w;
    w.start(0, false);
    CHECK(!w.update(299999, false, timeout));
    CHECK(w.update(300000, false, timeout) && w.state() == WakeWatch::TIMED_OUT);
  }
  {  // already online when the packet was sent: nothing to confirm
    WakeWatch w;
    w.start(5, true);
    CHECK(w.state() == WakeWatch::ALREADY_ONLINE && !w.waiting());
    CHECK(!w.update(10, true, timeout));
  }
  {  // millis() rollover
    WakeWatch w;
    w.start(0xFFFFFF00u, false);
    CHECK(!w.update(0x00000100u, false, timeout));
    CHECK(w.update(0x00000100u, true, timeout) && w.resolvedAfterMs() == 0x200u);
  }
  return 0;
}

static int testDedupe() {
  UpdateDeduper d;
  CHECK(d.nextOffset() == 0);
  CHECK(d.accept(100) && d.nextOffset() == 101);
  CHECK(!d.accept(100));            // replay of the same tap
  CHECK(!d.accept(99));             // older
  CHECK(d.accept(101) && d.nextOffset() == 102);
  CHECK(d.accept(105));             // gaps are fine
  CHECK(!d.accept(103));
  d.reset();
  CHECK(d.accept(1));
  UpdateDeduper f;                  // flush path: mark seen without executing
  f.markSeen(500);
  CHECK(f.nextOffset() == 501 && !f.accept(500) && !f.accept(499) && f.accept(501));
  f.markSeen(10);                   // never moves backwards
  CHECK(f.nextOffset() == 502);

  // Same getUpdates body delivered twice (reconnect/retransmit): the command runs once.
  const std::string body =
      envelope(callbackUpdate(700, OWNER, false, OWNER, "private", "wake"));
  UpdateDeduper e;
  int wakes = 0;
  for (int delivery = 0; delivery < 3; ++delivery) {
    TgResponse r;
    CHECK(parse(body, &r));
    for (size_t i = 0; i < r.updateCount; ++i) {
      if (!e.accept(r.updates[i].updateId)) continue;
      if (tgIsAuthorized(r.updates[i], OWNER) && strcmp(r.updates[i].data, TG_CB_WAKE) == 0) ++wakes;
    }
  }
  CHECK(wakes == 1);
  return 0;
}

static TgLinkInputs in(bool creds, bool wifi, bool time, bool started, bool stale) {
  TgLinkInputs i;
  i.hasCredentials = creds;
  i.wifiUp = wifi;
  i.timeValid = time;
  i.sessionStarted = started;
  i.sessionStale = stale;
  return i;
}

static int testLinkPhases() {
  // A) power restored: no Wi-Fi yet -> wait; Wi-Fi up but no clock -> wait; then session.
  TgPhase p = TGP_WAIT_WIFI;
  p = tgNextPhase(p, in(true, false, false, false, false)); CHECK(p == TGP_WAIT_WIFI);
  p = tgNextPhase(p, in(true, true, false, false, false));  CHECK(p == TGP_WAIT_TIME);
  p = tgNextPhase(p, in(true, true, true, false, false));   CHECK(p == TGP_START_SESSION);
  p = tgNextPhase(p, in(true, true, true, false, false));   CHECK(p == TGP_START_SESSION);  // retries until set up
  p = tgNextPhase(p, in(true, true, true, true, false));    CHECK(p == TGP_POLLING);
  p = tgNextPhase(p, in(true, true, true, true, false));    CHECK(p == TGP_POLLING);
  // B/C) Wi-Fi drops (router reboot): from POLLING straight back to WAIT_WIFI ...
  p = tgNextPhase(p, in(true, false, true, true, false));   CHECK(p == TGP_WAIT_WIFI);
  p = tgNextPhase(p, in(true, false, true, false, false));  CHECK(p == TGP_WAIT_WIFI);
  // ... and when it returns the session is rebuilt from scratch (new DNS/TCP/TLS)
  p = tgNextPhase(p, in(true, true, true, false, false));   CHECK(p == TGP_START_SESSION);
  p = tgNextPhase(p, in(true, true, true, true, false));    CHECK(p == TGP_POLLING);
  // D/E) long Telegram/WAN outage while Wi-Fi stays up: stale session -> restart it
  p = tgNextPhase(p, in(true, true, true, true, true));     CHECK(p == TGP_START_SESSION);
  p = tgNextPhase(p, in(true, true, true, true, false));    CHECK(p == TGP_POLLING);
  // F) clock lost/invalid in any phase -> wait for SNTP before any TLS
  p = tgNextPhase(p, in(true, true, false, true, false));   CHECK(p == TGP_WAIT_TIME);
  p = tgNextPhase(p, in(true, true, true, false, false));   CHECK(p == TGP_START_SESSION);
  // no credentials (or they were just cleared): idle from any phase
  CHECK(tgNextPhase(TGP_POLLING, in(false, true, true, true, false)) == TGP_NO_CREDENTIALS);
  CHECK(tgNextPhase(TGP_WAIT_WIFI, in(false, false, false, false, false)) == TGP_NO_CREDENTIALS);
  // credentials provisioned at runtime: leave NO_CREDENTIALS
  CHECK(tgNextPhase(TGP_NO_CREDENTIALS, in(true, true, true, false, false)) == TGP_START_SESSION);
  CHECK(tgNextPhase(TGP_NO_CREDENTIALS, in(true, false, false, false, false)) == TGP_WAIT_WIFI);
  // exhaustive: every (phase, inputs) combination yields a valid phase and the
  // hard invariants hold
  for (int ph = 0; ph <= TGP_POLLING; ++ph) {
    for (int m = 0; m < 32; ++m) {
      const TgLinkInputs x = in(m & 1, m & 2, m & 4, m & 8, m & 16);
      const TgPhase n = tgNextPhase(static_cast<TgPhase>(ph), x);
      CHECK(n >= TGP_NO_CREDENTIALS && n <= TGP_POLLING);
      if (!x.hasCredentials) CHECK(n == TGP_NO_CREDENTIALS);
      if (x.hasCredentials && !x.wifiUp) CHECK(n == TGP_WAIT_WIFI);
      if (x.hasCredentials && x.wifiUp && !x.timeValid) CHECK(n == TGP_WAIT_TIME);
      if (n == TGP_POLLING) CHECK(x.hasCredentials && x.wifiUp && x.timeValid);
    }
  }
  // staleness rule
  CHECK(!tgSessionIsStale(false, 999999, 0, 120000));         // never succeeded: not "stale"
  CHECK(!tgSessionIsStale(true, 119999, 0, 120000));
  CHECK(tgSessionIsStale(true, 120000, 0, 120000));
  CHECK(tgSessionIsStale(true, 0x00000100u, 0xFFFFFF00u, 100));  // rollover
  CHECK(!tgSessionIsStale(true, 0x00000010u, 0xFFFFFF00u, 1000));
  CHECK(!timeLooksValid(0) && !timeLooksValid(1000000) && timeLooksValid(1763150000));
  return 0;
}

static int testDashboard() {
  DashboardModel m;
  memset(&m, 0, sizeof m);
  m.pc = PC_ONLINE;
  strcpy(m.updateTime, "21:35:20");
  strcpy(m.lastCommand, "Wake packet sent 21:34:02 - waiting for PC");
  m.heartbeatMinutes = 5;
  char text[640];
  CHECK(tgRenderDashboard(m, text, sizeof text));
  CHECK(strstr(text, "HOME PC CONTROL") && strstr(text, "PC: ") && strstr(text, "ONLINE"));
  CHECK(strstr(text, "ESP32: ONLINE") && strstr(text, "Last update: 21:35:20"));
  CHECK(strstr(text, "Last command: Wake packet sent 21:34:02 - waiting for PC"));
  CHECK(strstr(text, "every 5 min") && strstr(text, "older than 10 min") && strstr(text, "STALE"));
  m.pc = PC_OFFLINE;
  CHECK(tgRenderDashboard(m, text, sizeof text) && strstr(text, "OFFLINE") && !strstr(text, "PC: \xF0\x9F\x9F\xA2"));
  m.pc = PC_UNKNOWN;
  m.lastCommand[0] = '\0';
  strcpy(m.esp32Note, "restarted");
  CHECK(tgRenderDashboard(m, text, sizeof text) && strstr(text, "UNKNOWN") &&
        strstr(text, "none yet") && strstr(text, "ESP32: ONLINE (restarted)"));
  char tiny[20];
  CHECK(!tgRenderDashboard(m, tiny, sizeof tiny));  // no silent truncation

  // Bodies are valid JSON and round-trip the dashboard text exactly.
  m.pc = PC_ONLINE;
  strcpy(m.lastCommand, "Wake OK: \"PC\" online\\after 45 s");
  CHECK(tgRenderDashboard(m, text, sizeof text));
  char body[1400];
  CHECK(tgBuildSendDashboard(OWNER, text, body, sizeof body));
  {
    JsonReader r(body, strlen(body));
    CHECK(r.beginObject());
    char key[20];
    char back[640];
    int64_t chat = 0;
    bool sawKeyboard = false;
    while (r.nextMember(key, sizeof key)) {
      if (!strcmp(key, "chat_id")) CHECK(r.readInt64(&chat));
      else if (!strcmp(key, "text")) CHECK(r.readString(back, sizeof back));
      else if (!strcmp(key, "reply_markup")) { CHECK(r.skipValue()); sawKeyboard = true; }
      else CHECK(r.skipValue());
    }
    CHECK(r.ok() && r.atEnd() && chat == OWNER && sawKeyboard);
    // non-ASCII (\u..) sequences in the body are only in the keyboard; text is raw UTF-8
    CHECK(strcmp(back, text) == 0);
  }
  CHECK(strstr(body, "\"callback_data\":\"wake\"") && strstr(body, "\"callback_data\":\"refresh\""));
  CHECK(strstr(body, "WAKE PC") && strstr(body, "REFRESH STATUS"));
  CHECK(!tgBuildSendDashboard(OWNER, text, body, 50));  // too small -> refuse
  CHECK(tgBuildEditDashboard(OWNER, 77, text, body, sizeof body) &&
        strstr(body, "\"message_id\":77"));
  CHECK(tgBuildDeleteMessage(OWNER, 77, body, sizeof body) &&
        strcmp(body, "{\"chat_id\":1234567890,\"message_id\":77}") == 0);
  CHECK(tgBuildAnswerCallback("abc\"def", "Wake sent", body, sizeof body) &&
        strstr(body, "abc\\\"def"));
  CHECK(tgBuildGetUpdates(0, 25, 5, body, sizeof body) &&
        strstr(body, "\"offset\":0,\"timeout\":25,\"limit\":5") &&
        strstr(body, "\"allowed_updates\":[\"message\",\"callback_query\"]"));
  CHECK(tgBuildGetUpdates(-1, 0, 100, body, sizeof body) && strstr(body, "\"offset\":-1"));

  char num[24];
  CHECK(tgFormatInt64(0, num, sizeof num) && strcmp(num, "0") == 0);
  CHECK(tgFormatInt64(-1001234567890LL, num, sizeof num) && strcmp(num, "-1001234567890") == 0);
  CHECK(tgFormatInt64(INT64_MIN, num, sizeof num) && strcmp(num, "-9223372036854775808") == 0);
  CHECK(!tgFormatInt64(123456, num, 3));

  char esc[32];
  CHECK(tgJsonEscape("a\"b\\c\nd\te\x01", esc, sizeof esc) &&
        strcmp(esc, "a\\\"b\\\\c\\nd\\te\\u0001") == 0);
  CHECK(tgJsonEscape("\xF0\x9F\x9F\xA2 ok", esc, sizeof esc) && strcmp(esc, "\xF0\x9F\x9F\xA2 ok") == 0);
  CHECK(!tgJsonEscape("0123456789012345678901234567890123456789", esc, sizeof esc));
  return 0;
}

static std::string fakeToken() {
  return std::string("123456789") + ":" + std::string(35, 'T');  // 46 chars, shape only
}

static int testProvisionParser() {
  const std::string tok = fakeToken();
  CHECK(tgTokenLooksValid(tok.c_str()));
  CHECK(tgTokenLooksValid((std::string("12345") + ":" + std::string(30, 'a')).c_str()));
  CHECK(!tgTokenLooksValid((std::string("1234") + ":" + std::string(35, 'a')).c_str()));    // short id part
  CHECK(!tgTokenLooksValid((std::string("1234567890123") + ":" + std::string(35, 'a')).c_str()));
  CHECK(!tgTokenLooksValid((std::string("123456789") + ":" + std::string(29, 'a')).c_str())); // short secret
  CHECK(!tgTokenLooksValid((std::string("123456789") + ":" + std::string(65, 'a')).c_str())); // long secret
  CHECK(!tgTokenLooksValid((std::string("123456789") + ";" + std::string(35, 'a')).c_str())); // no colon
  CHECK(!tgTokenLooksValid((std::string("123456789") + ":" + std::string(34, 'a') + "!").c_str()));
  CHECK(!tgTokenLooksValid((std::string("12345678a") + ":" + std::string(35, 'a')).c_str()));
  CHECK(!tgTokenLooksValid("") && !tgTokenLooksValid(nullptr));

  int64_t id = 0;
  CHECK(tgParseUserId("1234567890", &id) && id == 1234567890);
  CHECK(!tgParseUserId("0", &id) && !tgParseUserId("-5", &id) && !tgParseUserId("12a", &id) &&
        !tgParseUserId("", &id) && !tgParseUserId("1234567890123456", &id) &&
        !tgParseUserId("@someone", &id) && !tgParseUserId(" 12", &id));

  TgSerialCommand c = tgParseSerialLine(("TGSET " + tok + " 1234567890").c_str());
  CHECK(c.type == TGCMD_SET && c.userId == 1234567890 && tok == c.token);
  CHECK(tgParseSerialLine("TGPING").type == TGCMD_PING);
  CHECK(tgParseSerialLine("TGSTATUS").type == TGCMD_STATUS);
  CHECK(tgParseSerialLine("TGCLEAR").type == TGCMD_CLEAR);
  CHECK(tgParseSerialLine("hello").type == TGCMD_NONE);
  CHECK(tgParseSerialLine("").type == TGCMD_NONE);
  CHECK(tgParseSerialLine("tgping").type == TGCMD_NONE);
  CHECK(tgParseSerialLine("TGPING ").type == TGCMD_NONE);
  CHECK(tgParseSerialLine(("TGSET " + tok).c_str()).type == TGCMD_SET_INVALID);             // no id
  CHECK(tgParseSerialLine(("TGSET " + tok + " 0").c_str()).type == TGCMD_SET_INVALID);
  CHECK(tgParseSerialLine(("TGSET " + tok + " 12 34").c_str()).type == TGCMD_SET_INVALID);
  CHECK(tgParseSerialLine("TGSET notatoken 1234567890").type == TGCMD_SET_INVALID);
  CHECK(tgParseSerialLine(("TGSET  " + tok + " 1234567890").c_str()).type == TGCMD_SET_INVALID);
  CHECK(tgParseSerialLine("TGSET ").type == TGCMD_SET_INVALID);
  // an invalid SET carries no token/id (nothing half-parsed can leak into storage)
  c = tgParseSerialLine(("TGSET " + tok + " 0").c_str());
  CHECK(c.token[0] == '\0' && c.userId == 0);
  return 0;
}

static int testWakeIntegration() {
  // The Telegram wake must produce EXACTLY the packet the verified relay produces for
  // the configured PC (MAC from config.example.h's documented value).
  uint8_t mac[WOL_MAC_LENGTH];
  CHECK(parseEthernetMac("00:E0:97:21:49:A4", mac));
  uint8_t packet[WOL_PACKET_LENGTH];
  buildMagicPacket(mac, packet);
  CHECK(sizeof(packet) == 102);
  for (size_t i = 0; i < 6; ++i) CHECK(packet[i] == 0xff);
  for (size_t rep = 0; rep < 16; ++rep) CHECK(memcmp(packet + 6 + rep * 6, mac, 6) == 0);
  uint8_t seen[WOL_MAC_LENGTH];
  CHECK(classifyWolDatagram(packet, sizeof packet, mac, seen) == WOL_ACCEPT);  // relay would accept it
  const uint8_t expectedMac[6] = {0x00, 0xE0, 0x97, 0x21, 0x49, 0xA4};
  CHECK(memcmp(seen, expectedMac, 6) == 0);
  const uint8_t ip[4] = {192, 168, 1, 8}, mask[4] = {255, 255, 255, 0};
  uint8_t bc[4];
  buildSubnetBroadcastAddress(ip, mask, bc);
  CHECK(bc[0] == 192 && bc[1] == 168 && bc[2] == 1 && bc[3] == 255);

  // gate: same cooldown rule as the relay
  const uint32_t cd = 5000;
  CHECK(wakeGate(false, true, true, false, 0, 0, cd) == WAKE_GATE_NOT_CONFIGURED);
  CHECK(wakeGate(true, false, true, false, 0, 0, cd) == WAKE_GATE_NO_WIFI);
  CHECK(wakeGate(true, true, false, false, 0, 0, cd) == WAKE_GATE_NO_WIFI);
  CHECK(wakeGate(true, true, true, false, 0, 0, cd) == WAKE_GATE_GO);
  CHECK(wakeGate(true, true, true, true, 1000, 3000, cd) == WAKE_GATE_COOLDOWN);   // double tap
  CHECK(wakeGate(true, true, true, true, 1000, 6000, cd) == WAKE_GATE_GO);
  CHECK(wakeGate(true, true, true, true, 0xFFFFFF00u, 0x100u, cd) == WAKE_GATE_COOLDOWN);  // rollover
  return 0;
}

int main() {
  struct { const char* name; int (*fn)(); } tests[] = {
      {"json reader", testJsonReader},
      {"update parsing + authorization", testUpdateParsingAndAuth},
      {"poison-update id scan", testScanMaxUpdateId},
      {"classification + retry policy", testClassifyAndRetry},
      {"backoff", testBackoff},
      {"pc status tracker", testPcStatusTracker},
      {"wake watch", testWakeWatch},
      {"duplicate update handling", testDedupe},
      {"link phase transitions", testLinkPhases},
      {"dashboard + request bodies", testDashboard},
      {"provisioning parser", testProvisionParser},
      {"magic packet / wake gate integration", testWakeIntegration},
  };
  int failed = 0;
  for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); ++i) {
    const int rc = tests[i].fn();
    printf("%-40s %s\n", tests[i].name, rc == 0 ? "PASS" : "FAIL");
    if (rc != 0) ++failed;
  }
  printf("%d assertions evaluated, %d test group(s) failed\n", checks, failed);
  return failed == 0 ? 0 : 1;
}
