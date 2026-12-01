#ifndef ESP32S3_WOL_TG_STORE_H
#define ESP32S3_WOL_TG_STORE_H

// Persistent credential/state storage in ESP32 NVS (namespace "tgwake").
//
//   token    Telegram bot token        (SECRET -- never logged, never printed)
//   owner    authorized numeric Telegram user id (allowlist of one)
//   dash_id  message id of the dashboard message (rewritten only when it changes)
//   dash_for owner id the dashboard id belongs to (a new owner invalidates it)
//
// Residual risk: NVS is ordinary flash. Anyone with physical access to the board can
// read it with esptool; flash encryption / NVS encryption are deliberately NOT enabled
// by this firmware. Mitigation: revoke the token via @BotFather if the board is lost.
//
// Only this namespace is ever written or cleared; Wi-Fi/system NVS data is untouched.

#include <stdint.h>

#include "tg_provision.h"

struct TgCredentials {
  char token[TG_TOKEN_MAX];
  int64_t ownerId;
};

// True and fills `out` if both token and owner are present and well-formed.
bool tgStoreLoad(TgCredentials* out);
bool tgStoreSave(const char* token, int64_t ownerId);
void tgStoreClear();  // forgets token, owner and dashboard id

int64_t tgStoreLoadDashboardId(int64_t ownerId);  // 0 if none / belongs to someone else
void tgStoreSaveDashboardId(int64_t ownerId, int64_t messageId);

#endif
