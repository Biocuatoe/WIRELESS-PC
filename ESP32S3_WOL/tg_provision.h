#ifndef ESP32S3_WOL_TG_PROVISION_H
#define ESP32S3_WOL_TG_PROVISION_H

// Serial provisioning protocol (host-tested parser; the device side only stores).
//
// The PC-side helper tools/provision_telegram.ps1 reads the bot token with a hidden
// prompt and sends ONE line over the USB serial port:
//
//     TGSET <bot token> <numeric telegram user id>
//
// Other lines: TGPING (liveness), TGSTATUS (configured? never reveals the token),
// TGCLEAR (erase the stored credentials -- the only way to "forget" them).
//
// The firmware never echoes, prints or logs a received TGSET line or the token.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static const size_t TG_TOKEN_MAX = 80;       // incl. NUL; real tokens are ~46 chars
static const size_t TG_SERIAL_LINE_MAX = 160;

enum TgSerialCommandType {
  TGCMD_NONE = 0,   // not a provisioning command (ignored)
  TGCMD_PING,
  TGCMD_STATUS,
  TGCMD_CLEAR,
  TGCMD_SET,
  TGCMD_SET_INVALID  // looked like TGSET but token or id is malformed
};

struct TgSerialCommand {
  TgSerialCommandType type;
  char token[TG_TOKEN_MAX];
  int64_t userId;
};

// Bot tokens look like "123456789:AAH...": 5-12 digits, ':', 30-64 of [A-Za-z0-9_-].
inline bool tgTokenLooksValid(const char* token) {
  if (token == nullptr) return false;
  const size_t len = strlen(token);
  if (len < 36 || len >= TG_TOKEN_MAX) return false;
  size_t i = 0;
  while (token[i] >= '0' && token[i] <= '9') ++i;
  if (i < 5 || i > 12 || token[i] != ':') return false;
  const size_t secretLen = len - i - 1;
  if (secretLen < 30 || secretLen > 64) return false;
  for (size_t j = i + 1; j < len; ++j) {
    const char c = token[j];
    const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                    (c >= 'A' && c <= 'Z') || c == '_' || c == '-';
    if (!ok) return false;
  }
  return true;
}

// Telegram user ids are positive integers (currently < 2^52). Digits only.
inline bool tgParseUserId(const char* text, int64_t* out) {
  if (text == nullptr || text[0] == '\0') return false;
  const size_t len = strlen(text);
  if (len > 15) return false;
  int64_t value = 0;
  for (size_t i = 0; i < len; ++i) {
    if (text[i] < '0' || text[i] > '9') return false;
    value = value * 10 + (text[i] - '0');
  }
  if (value <= 0) return false;
  if (out != nullptr) *out = value;
  return true;
}

// `line` has no CR/LF. Exactly single spaces between fields.
inline TgSerialCommand tgParseSerialLine(const char* line) {
  TgSerialCommand cmd;
  memset(&cmd, 0, sizeof cmd);
  cmd.type = TGCMD_NONE;
  if (line == nullptr) return cmd;
  if (strcmp(line, "TGPING") == 0) { cmd.type = TGCMD_PING; return cmd; }
  if (strcmp(line, "TGSTATUS") == 0) { cmd.type = TGCMD_STATUS; return cmd; }
  if (strcmp(line, "TGCLEAR") == 0) { cmd.type = TGCMD_CLEAR; return cmd; }
  if (strncmp(line, "TGSET ", 6) != 0) return cmd;

  cmd.type = TGCMD_SET_INVALID;
  const char* tokenStart = line + 6;
  const char* space = strchr(tokenStart, ' ');
  if (space == nullptr) return cmd;
  const size_t tokenLen = static_cast<size_t>(space - tokenStart);
  if (tokenLen == 0 || tokenLen >= TG_TOKEN_MAX) return cmd;
  char token[TG_TOKEN_MAX];
  memcpy(token, tokenStart, tokenLen);
  token[tokenLen] = '\0';
  int64_t id = 0;
  const bool valid = tgTokenLooksValid(token) && tgParseUserId(space + 1, &id);
  if (valid) {
    cmd.type = TGCMD_SET;
    memcpy(cmd.token, token, tokenLen + 1);
    cmd.userId = id;
  }
  memset(token, 0, sizeof token);
  return cmd;
}

#endif
