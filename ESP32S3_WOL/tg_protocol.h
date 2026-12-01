#ifndef ESP32S3_WOL_TG_PROTOCOL_H
#define ESP32S3_WOL_TG_PROTOCOL_H

// Telegram Bot API: response parsing, authorization and error classification.
// Pure C++11 (no Arduino) so it is covered by tests/telegram_test.cpp on the host.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "reliability.h"
#include "tg_json.h"

// getUpdates is always called with limit == TG_MAX_UPDATES, so a response can never
// legitimately hold more; extras are left unconfirmed rather than dropped.
static const size_t TG_MAX_UPDATES = 5;

enum TgUpdateKind { TG_UPDATE_OTHER = 0, TG_UPDATE_MESSAGE, TG_UPDATE_CALLBACK };

struct TgMessage {
  int64_t messageId;
  int64_t chatId;
  char chatType[12];
  int64_t fromId;
  bool fromIsBot;
  char text[24];  // longer than every command we compare against, so a truncated
                  // value can never equal one of them
};

struct TgUpdate {
  int64_t updateId;
  TgUpdateKind kind;
  int64_t fromId;     // message sender, or the person who pressed the button
  bool fromIsBot;
  TgMessage message;  // the message, or the dashboard message a button is attached to
  char callbackId[40];
  char data[24];      // callback_data
};

struct TgResponse {
  bool parsed;        // body is a well-formed Bot API envelope
  bool ok;            // "ok": true
  int errorCode;      // "error_code" (0 if absent)
  char description[80];
  int retryAfter;     // parameters.retry_after, seconds (0 if absent)
  bool resultIsBool;
  bool resultBool;
  bool hasResultMessageId;
  int64_t resultMessageId;  // sendMessage/editMessageText result.message_id
  TgUpdate updates[TG_MAX_UPDATES];
  size_t updateCount;
  bool moreUpdatesPending;  // response held more than TG_MAX_UPDATES
  bool hasMaxUpdateId;
  int64_t maxUpdateId;      // highest update_id among updates[0..updateCount)
};

// ---- object parsers -------------------------------------------------------

inline bool tgParseUser(JsonReader& r, int64_t* id, bool* isBot) {
  if (!r.beginObject()) return false;
  char key[16];
  while (r.nextMember(key, sizeof key)) {
    if (strcmp(key, "id") == 0) {
      if (!r.readInt64(id)) return false;
    } else if (strcmp(key, "is_bot") == 0) {
      if (!r.readBool(isBot)) return false;
    } else if (!r.skipValue()) {
      return false;
    }
  }
  return r.ok();
}

inline bool tgParseChat(JsonReader& r, TgMessage* m) {
  if (!r.beginObject()) return false;
  char key[16];
  while (r.nextMember(key, sizeof key)) {
    if (strcmp(key, "id") == 0) {
      if (!r.readInt64(&m->chatId)) return false;
    } else if (strcmp(key, "type") == 0) {
      if (!r.readString(m->chatType, sizeof m->chatType)) return false;
    } else if (!r.skipValue()) {
      return false;
    }
  }
  return r.ok();
}

inline bool tgParseMessage(JsonReader& r, TgMessage* m) {
  if (!r.beginObject()) return false;
  char key[16];
  while (r.nextMember(key, sizeof key)) {
    if (strcmp(key, "message_id") == 0) {
      if (!r.readInt64(&m->messageId)) return false;
    } else if (strcmp(key, "from") == 0) {
      if (!tgParseUser(r, &m->fromId, &m->fromIsBot)) return false;
    } else if (strcmp(key, "chat") == 0) {
      if (!tgParseChat(r, m)) return false;
    } else if (strcmp(key, "text") == 0) {
      if (!r.readString(m->text, sizeof m->text)) return false;
    } else if (!r.skipValue()) {
      return false;
    }
  }
  return r.ok();
}

inline bool tgParseCallbackQuery(JsonReader& r, TgUpdate* u) {
  if (!r.beginObject()) return false;
  char key[16];
  while (r.nextMember(key, sizeof key)) {
    if (strcmp(key, "id") == 0) {
      if (!r.readString(u->callbackId, sizeof u->callbackId)) return false;
    } else if (strcmp(key, "from") == 0) {
      if (!tgParseUser(r, &u->fromId, &u->fromIsBot)) return false;
    } else if (strcmp(key, "message") == 0) {
      if (!tgParseMessage(r, &u->message)) return false;
    } else if (strcmp(key, "data") == 0) {
      if (!r.readString(u->data, sizeof u->data)) return false;
    } else if (!r.skipValue()) {
      return false;
    }
  }
  return r.ok();
}

// Parses one element of the "result" array. Requires update_id.
inline bool tgParseUpdate(JsonReader& r, TgUpdate* u) {
  memset(u, 0, sizeof *u);
  u->updateId = -1;
  if (!r.beginObject()) return false;
  char key[20];
  while (r.nextMember(key, sizeof key)) {
    if (strcmp(key, "update_id") == 0) {
      if (!r.readInt64(&u->updateId)) return false;
    } else if (strcmp(key, "message") == 0) {
      u->kind = TG_UPDATE_MESSAGE;
      if (!tgParseMessage(r, &u->message)) return false;
      u->fromId = u->message.fromId;
      u->fromIsBot = u->message.fromIsBot;
    } else if (strcmp(key, "callback_query") == 0) {
      u->kind = TG_UPDATE_CALLBACK;
      if (!tgParseCallbackQuery(r, u)) return false;
    } else if (!r.skipValue()) {
      return false;  // edited_message, channel_post, ... : ignored, but id still counts
    }
  }
  return r.ok() && u->updateId >= 0;
}

inline bool tgParseResult(JsonReader& r, TgResponse* resp) {
  const char c = r.peek();
  if (c == '[') {
    if (!r.beginArray()) return false;
    while (r.nextElement()) {
      if (resp->updateCount < TG_MAX_UPDATES) {
        TgUpdate* u = &resp->updates[resp->updateCount];
        if (!tgParseUpdate(r, u)) return false;
        if (!resp->hasMaxUpdateId || u->updateId > resp->maxUpdateId) {
          resp->maxUpdateId = u->updateId;
          resp->hasMaxUpdateId = true;
        }
        ++resp->updateCount;
      } else {
        resp->moreUpdatesPending = true;
        if (!r.skipValue()) return false;
      }
    }
    return r.ok();
  }
  if (c == '{') {
    TgMessage m;
    memset(&m, 0, sizeof m);
    if (!tgParseMessage(r, &m)) return false;
    if (m.messageId > 0) {
      resp->hasResultMessageId = true;
      resp->resultMessageId = m.messageId;
    }
    return true;
  }
  if (c == 't' || c == 'f') {
    resp->resultIsBool = true;
    return r.readBool(&resp->resultBool);
  }
  return r.skipValue();
}

// Parses a complete Bot API reply. Returns false (and resp->parsed == false) if the
// body is not a well-formed envelope with an "ok" member.
inline bool tgParseResponse(const char* body, size_t length, TgResponse* resp) {
  memset(resp, 0, sizeof *resp);
  JsonReader r(body, length);
  if (!r.beginObject()) return false;
  char key[20];
  bool sawOk = false;
  while (r.nextMember(key, sizeof key)) {
    if (strcmp(key, "ok") == 0) {
      if (!r.readBool(&resp->ok)) return false;
      sawOk = true;
    } else if (strcmp(key, "error_code") == 0) {
      int64_t v = 0;
      if (!r.readInt64(&v)) return false;
      resp->errorCode = static_cast<int>(v);
    } else if (strcmp(key, "description") == 0) {
      if (!r.readString(resp->description, sizeof resp->description)) return false;
    } else if (strcmp(key, "parameters") == 0) {
      if (!r.beginObject()) return false;
      char pk[20];
      while (r.nextMember(pk, sizeof pk)) {
        if (strcmp(pk, "retry_after") == 0) {
          int64_t v = 0;
          if (!r.readInt64(&v)) return false;
          resp->retryAfter = v < 0 ? 0 : (v > 86400 ? 86400 : static_cast<int>(v));
        } else if (!r.skipValue()) {
          return false;
        }
      }
      if (!r.ok()) return false;
    } else if (strcmp(key, "result") == 0) {
      if (!tgParseResult(r, resp)) return false;
    } else if (!r.skipValue()) {
      return false;
    }
  }
  if (!r.ok() || !sawOk || !r.atEnd()) {
    resp->parsed = false;
    return false;
  }
  resp->parsed = true;
  return true;
}

// Poison-update protection: if a getUpdates body cannot be parsed at all, the
// offset still has to move past it or polling would retry the same bytes forever.
// Finds the highest `"update_id":N` in the raw text. (Inside JSON strings a quote is
// always escaped, so user-supplied text cannot forge this pattern.)
inline bool tgScanMaxUpdateId(const char* body, size_t length, int64_t* maxId) {
  static const char pattern[] = "\"update_id\":";
  const size_t plen = sizeof(pattern) - 1;
  bool found = false;
  int64_t best = 0;
  for (size_t i = 0; body != nullptr && i + plen < length; ++i) {
    if (body[i] != '"' || memcmp(body + i, pattern, plen) != 0) continue;
    size_t j = i + plen;
    while (j < length && body[j] == ' ') ++j;
    int64_t v = 0;
    size_t digits = 0;
    while (j < length && body[j] >= '0' && body[j] <= '9' && digits < 18) {
      v = v * 10 + (body[j] - '0');
      ++j;
      ++digits;
    }
    if (digits > 0 && (!found || v > best)) {
      best = v;
      found = true;
    }
  }
  if (found && maxId != nullptr) *maxId = best;
  return found;
}

// ---- authorization --------------------------------------------------------

// The ONLY gate for acting on a Telegram update. Allowlist = one numeric user id
// (never a username). The update must come from a human, from that user, in their
// private chat with the bot (chat id == user id) -- group chats, channels and
// forwarded/other users are all rejected.
inline bool tgIsAuthorized(const TgUpdate& u, int64_t ownerId) {
  if (ownerId <= 0) return false;
  if (u.kind != TG_UPDATE_MESSAGE && u.kind != TG_UPDATE_CALLBACK) return false;
  if (u.fromIsBot) return false;
  if (u.fromId != ownerId) return false;
  if (u.message.chatId != ownerId) return false;
  if (strcmp(u.message.chatType, "private") != 0) return false;
  return true;
}

// "/start", "/start payload", "/start@BotName".
inline bool tgIsStartCommand(const char* text) {
  if (strncmp(text, "/start", 6) != 0) return false;
  return text[6] == '\0' || text[6] == ' ' || text[6] == '@';
}

static const char TG_CB_WAKE[] = "wake";
static const char TG_CB_REFRESH[] = "refresh";

// ---- outcome classification ----------------------------------------------

enum TgOutcome {
  TG_OK = 0,
  TG_NET_ERROR,        // DNS / TCP / TLS / timeout / connection lost
  TG_HTTP_ERROR,       // HTTP status without a usable API envelope (e.g. proxy page)
  TG_BAD_RESPONSE,     // HTTP 200 but body is not a valid Bot API envelope
  TG_NOT_MODIFIED,     // edit with identical content: harmless
  TG_MESSAGE_GONE,     // message to edit/delete no longer exists
  TG_RATE_LIMITED,     // 429
  TG_UNAUTHORIZED,     // 401: token revoked/invalid
  TG_FORBIDDEN,        // 403: bot blocked / chat not allowed
  TG_CONFLICT,         // 409: another getUpdates consumer or a webhook is set
  TG_BAD_REQUEST,      // other 400
  TG_SERVER_ERROR,     // 5xx
  TG_API_OTHER
};

inline bool tgContains(const char* haystack, const char* needle) {
  return strstr(haystack, needle) != nullptr;
}

// httpCode <= 0 is a transport error (the HTTP client's negative error codes).
inline TgOutcome tgClassify(int httpCode, bool bodyOverflow, const TgResponse& r) {
  if (httpCode <= 0) return TG_NET_ERROR;
  if (bodyOverflow) return TG_BAD_RESPONSE;
  if (!r.parsed) {
    if (httpCode == 429) return TG_RATE_LIMITED;
    if (httpCode >= 500) return TG_SERVER_ERROR;
    return httpCode == 200 ? TG_BAD_RESPONSE : TG_HTTP_ERROR;
  }
  if (r.ok && httpCode == 200) return TG_OK;
  const int code = r.errorCode != 0 ? r.errorCode : httpCode;
  if (code == 400) {
    if (tgContains(r.description, "message is not modified")) return TG_NOT_MODIFIED;
    if (tgContains(r.description, "message to edit not found") ||
        tgContains(r.description, "message to delete not found") ||
        tgContains(r.description, "message can't be edited") ||
        tgContains(r.description, "MESSAGE_ID_INVALID")) {
      return TG_MESSAGE_GONE;
    }
    return TG_BAD_REQUEST;
  }
  if (code == 401) return TG_UNAUTHORIZED;
  if (code == 403) return TG_FORBIDDEN;
  if (code == 409) return TG_CONFLICT;
  if (code == 429) return TG_RATE_LIMITED;
  if (code >= 500) return TG_SERVER_ERROR;
  return TG_API_OTHER;
}

inline const char* tgOutcomeName(TgOutcome o) {
  switch (o) {
    case TG_OK: return "ok";
    case TG_NET_ERROR: return "network error";
    case TG_HTTP_ERROR: return "HTTP error";
    case TG_BAD_RESPONSE: return "malformed response";
    case TG_NOT_MODIFIED: return "not modified";
    case TG_MESSAGE_GONE: return "message gone";
    case TG_RATE_LIMITED: return "rate limited";
    case TG_UNAUTHORIZED: return "token rejected (401)";
    case TG_FORBIDDEN: return "forbidden (403)";
    case TG_CONFLICT: return "conflict (409)";
    case TG_BAD_REQUEST: return "bad request";
    case TG_SERVER_ERROR: return "Telegram server error";
    case TG_API_OTHER: return "API error";
  }
  return "?";
}

// True if the outcome is a failure the caller should back off from (as opposed to
// success, or a harmless/expected API reply it handles directly).
inline bool tgOutcomeNeedsBackoff(TgOutcome o) {
  switch (o) {
    case TG_NET_ERROR: case TG_HTTP_ERROR: case TG_BAD_RESPONSE: case TG_RATE_LIMITED:
    case TG_UNAUTHORIZED: case TG_FORBIDDEN: case TG_CONFLICT: case TG_SERVER_ERROR:
      return true;
    default:
      return false;
  }
}

// How long to wait before the next Telegram call after a failure. Bounded everywhere.
//  - transient (network/HTTP/5xx/malformed): exponential backoff, cap 60 s
//  - 429: honour Telegram's retry_after (1..120 s) plus a margin
//  - 401/403: the credentials/chat are wrong; retrying fast cannot help -> 10 minutes
//  - 409: someone else is polling or a webhook exists -> 30 s
inline uint32_t tgRetryDelayMs(TgOutcome o, int retryAfterSeconds, Backoff& backoff,
                               uint32_t random) {
  switch (o) {
    case TG_RATE_LIMITED: {
      int s = retryAfterSeconds;
      if (s < 1) s = 1;
      if (s > 120) s = 120;
      return static_cast<uint32_t>(s) * 1000u + 500u;
    }
    case TG_UNAUTHORIZED:
    case TG_FORBIDDEN:
      return 10u * 60u * 1000u;
    case TG_CONFLICT:
      return 30u * 1000u;
    default:
      return backoff.nextDelayMs(random);
  }
}

#endif
