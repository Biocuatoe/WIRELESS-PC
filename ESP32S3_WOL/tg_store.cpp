#include "tg_store.h"

#include <Preferences.h>
#include <string.h>

namespace {
const char* const NS = "tgwake";

// Wipes a stack buffer in a way the optimizer may not remove.
void wipe(void* p, size_t n) {
  volatile uint8_t* v = static_cast<volatile uint8_t*>(p);
  while (n-- > 0) *v++ = 0;
}
}  // namespace

bool tgStoreLoad(TgCredentials* out) {
  memset(out, 0, sizeof *out);
  Preferences prefs;
  if (!prefs.begin(NS, true)) return false;  // read-only; also fine if namespace is new
  const size_t len = prefs.getString("token", out->token, sizeof out->token);
  out->ownerId = prefs.getLong64("owner", 0);
  prefs.end();
  if (len == 0 || !tgTokenLooksValid(out->token) || out->ownerId <= 0) {
    wipe(out, sizeof *out);
    return false;
  }
  return true;
}

bool tgStoreSave(const char* token, int64_t ownerId) {
  if (!tgTokenLooksValid(token) || ownerId <= 0) return false;
  Preferences prefs;
  if (!prefs.begin(NS, false)) return false;
  const bool ok = prefs.putString("token", token) > 0 && prefs.putLong64("owner", ownerId) > 0;
  prefs.remove("dash_id");  // a new token/owner must not edit an old dashboard
  prefs.remove("dash_for");
  prefs.end();
  return ok;
}

void tgStoreClear() {
  Preferences prefs;
  if (!prefs.begin(NS, false)) return;
  prefs.clear();  // clears only the "tgwake" namespace
  prefs.end();
}

int64_t tgStoreLoadDashboardId(int64_t ownerId) {
  Preferences prefs;
  if (!prefs.begin(NS, true)) return 0;
  const int64_t forOwner = prefs.getLong64("dash_for", 0);
  const int64_t id = prefs.getLong64("dash_id", 0);
  prefs.end();
  return (forOwner == ownerId && id > 0) ? id : 0;
}

void tgStoreSaveDashboardId(int64_t ownerId, int64_t messageId) {
  Preferences prefs;
  if (!prefs.begin(NS, false)) return;
  if (messageId > 0) {
    prefs.putLong64("dash_for", ownerId);
    prefs.putLong64("dash_id", messageId);
  } else {
    prefs.remove("dash_id");
    prefs.remove("dash_for");
  }
  prefs.end();
}
