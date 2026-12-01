#ifndef ESP32S3_WOL_TG_DASHBOARD_H
#define ESP32S3_WOL_TG_DASHBOARD_H

// Dashboard text and Bot API request bodies. Pure C++11 (host-tested).
// Every builder returns false instead of truncating: a half-built JSON body must
// never be sent.

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "reliability.h"

// Status dots (UTF-8). Each literal is followed by a space or end of string, so the
// \x escapes cannot swallow a following hex digit.
static const char TG_DOT_GREEN[] = "\xF0\x9F\x9F\xA2";   // U+1F7E2
static const char TG_DOT_RED[] = "\xF0\x9F\x94\xB4";     // U+1F534
static const char TG_DOT_YELLOW[] = "\xF0\x9F\x9F\xA1";  // U+1F7E1
static const char TG_DOT_WHITE[] = "\xE2\x9A\xAA";       // U+26AA

// Inline keyboard: exactly the two required buttons. Labels use \u escapes so this
// source file stays pure ASCII.
static const char TG_KEYBOARD_JSON[] =
    "{\"inline_keyboard\":[[{\"text\":\"\\u26a1 WAKE PC\",\"callback_data\":\"wake\"}],"
    "[{\"text\":\"\\ud83d\\udd04 REFRESH STATUS\",\"callback_data\":\"refresh\"}]]}";

struct DashboardModel {
  PcStatus pc;
  char esp32Note[64];      // "" or e.g. "restarted", "back after 12 min outage"
  char updateTime[16];     // local HH:MM:SS of this update ("--:--:--" if clock invalid)
  char lastCommand[112];   // "" -> "none yet"
  unsigned heartbeatMinutes;  // how often the ESP32 refreshes this message
};

// ---- small helpers --------------------------------------------------------

// Decimal text for an int64 (avoids %lld, whose support depends on newlib config).
inline bool tgFormatInt64(int64_t value, char* out, size_t size) {
  char tmp[24];
  size_t n = 0;
  const bool negative = value < 0;
  uint64_t v = negative ? static_cast<uint64_t>(-(value + 1)) + 1u
                        : static_cast<uint64_t>(value);
  do {
    tmp[n++] = static_cast<char>('0' + v % 10);
    v /= 10;
  } while (v != 0 && n < sizeof tmp - 1);
  if (negative) tmp[n++] = '-';
  if (n + 1 > size) return false;
  for (size_t i = 0; i < n; ++i) out[i] = tmp[n - 1 - i];
  out[n] = '\0';
  return true;
}

// Escapes `in` for use inside a JSON string. Bytes >= 0x80 (UTF-8) pass through.
inline bool tgJsonEscape(const char* in, char* out, size_t size) {
  size_t n = 0;
  for (; *in != '\0'; ++in) {
    const unsigned char c = static_cast<unsigned char>(*in);
    const char* repl = nullptr;
    char hex[7];
    switch (c) {
      case '"': repl = "\\\""; break;
      case '\\': repl = "\\\\"; break;
      case '\n': repl = "\\n"; break;
      case '\r': repl = "\\r"; break;
      case '\t': repl = "\\t"; break;
      default:
        if (c < 0x20) {
          snprintf(hex, sizeof hex, "\\u%04x", c);
          repl = hex;
        }
    }
    if (repl != nullptr) {
      const size_t len = strlen(repl);
      if (n + len + 1 > size) return false;
      memcpy(out + n, repl, len);
      n += len;
    } else {
      if (n + 2 > size) return false;
      out[n++] = static_cast<char>(c);
    }
  }
  if (n + 1 > size) return false;
  out[n] = '\0';
  return true;
}

// ---- dashboard text -------------------------------------------------------

inline const char* tgPcDot(PcStatus s) {
  switch (s) {
    case PC_ONLINE: return TG_DOT_GREEN;
    case PC_OFFLINE: return TG_DOT_RED;
    case PC_UNKNOWN: break;
  }
  return TG_DOT_WHITE;
}

inline const char* tgPcDetail(PcStatus s) {
  switch (s) {
    case PC_ONLINE: return "Sunshine reachable";
    case PC_OFFLINE: return "Sunshine not reachable";
    case PC_UNKNOWN: break;
  }
  return "cannot be determined";
}

// The visible ESP32 state is always ONLINE (the message can only be edited by a
// working ESP32). STALE/OFFLINE is what the reader concludes from the timestamp:
// the footer spells out the rule so it is not a guess.
inline bool tgRenderDashboard(const DashboardModel& m, char* out, size_t size) {
  const char* esp32Dot = TG_DOT_GREEN;
  char esp32Line[96];
  if (m.esp32Note[0] != '\0') {
    snprintf(esp32Line, sizeof esp32Line, "ESP32: ONLINE (%s)", m.esp32Note);
  } else {
    snprintf(esp32Line, sizeof esp32Line, "ESP32: ONLINE");
  }
  const unsigned hb = m.heartbeatMinutes == 0 ? 1 : m.heartbeatMinutes;
  const int n = snprintf(
      out, size,
      "HOME PC CONTROL\n\n"
      "PC: %s %s (%s)\n"
      "%s %s\n\n"
      "Last update: %s\n"
      "Last command: %s\n\n"
      "The ESP32 refreshes this every %u min. If 'Last update' is older than %u min, "
      "treat the ESP32 as STALE or offline.",
      tgPcDot(m.pc), pcStatusName(m.pc), tgPcDetail(m.pc), esp32Dot, esp32Line,
      m.updateTime, m.lastCommand[0] != '\0' ? m.lastCommand : "none yet", hb, hb * 2);
  return n > 0 && static_cast<size_t>(n) < size;
}

// ---- request bodies -------------------------------------------------------

inline bool tgBuildGetUpdates(int64_t offset, unsigned timeoutSeconds, unsigned limit,
                              char* out, size_t size) {
  char off[24];
  if (!tgFormatInt64(offset, off, sizeof off)) return false;
  const int n = snprintf(out, size,
                         "{\"offset\":%s,\"timeout\":%u,\"limit\":%u,"
                         "\"allowed_updates\":[\"message\",\"callback_query\"]}",
                         off, timeoutSeconds, limit);
  return n > 0 && static_cast<size_t>(n) < size;
}

inline bool tgBuildSendDashboard(int64_t chatId, const char* text, char* out, size_t size) {
  char chat[24];
  char escaped[640];
  if (!tgFormatInt64(chatId, chat, sizeof chat)) return false;
  if (!tgJsonEscape(text, escaped, sizeof escaped)) return false;
  const int n = snprintf(out, size, "{\"chat_id\":%s,\"text\":\"%s\",\"reply_markup\":%s}",
                         chat, escaped, TG_KEYBOARD_JSON);
  return n > 0 && static_cast<size_t>(n) < size;
}

inline bool tgBuildEditDashboard(int64_t chatId, int64_t messageId, const char* text,
                                 char* out, size_t size) {
  char chat[24];
  char msg[24];
  char escaped[640];
  if (!tgFormatInt64(chatId, chat, sizeof chat)) return false;
  if (!tgFormatInt64(messageId, msg, sizeof msg)) return false;
  if (!tgJsonEscape(text, escaped, sizeof escaped)) return false;
  const int n = snprintf(
      out, size, "{\"chat_id\":%s,\"message_id\":%s,\"text\":\"%s\",\"reply_markup\":%s}",
      chat, msg, escaped, TG_KEYBOARD_JSON);
  return n > 0 && static_cast<size_t>(n) < size;
}

inline bool tgBuildDeleteMessage(int64_t chatId, int64_t messageId, char* out, size_t size) {
  char chat[24];
  char msg[24];
  if (!tgFormatInt64(chatId, chat, sizeof chat)) return false;
  if (!tgFormatInt64(messageId, msg, sizeof msg)) return false;
  const int n = snprintf(out, size, "{\"chat_id\":%s,\"message_id\":%s}", chat, msg);
  return n > 0 && static_cast<size_t>(n) < size;
}

inline bool tgBuildAnswerCallback(const char* callbackId, const char* text, char* out,
                                  size_t size) {
  char id[96];
  char escaped[160];
  if (!tgJsonEscape(callbackId, id, sizeof id)) return false;
  if (!tgJsonEscape(text, escaped, sizeof escaped)) return false;
  const int n = snprintf(out, size, "{\"callback_query_id\":\"%s\",\"text\":\"%s\"}", id,
                         escaped);
  return n > 0 && static_cast<size_t>(n) < size;
}

#endif
