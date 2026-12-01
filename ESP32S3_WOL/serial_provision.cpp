#include "serial_provision.h"

#include <Arduino.h>
#include <string.h>

#include "tg_provision.h"
#include "tg_service.h"
#include "tg_store.h"

namespace {

char line[TG_SERIAL_LINE_MAX];
size_t lineLen = 0;
bool lineOverflow = false;

void wipe(void* p, size_t n) {
  volatile uint8_t* v = static_cast<volatile uint8_t*>(p);
  while (n-- > 0) *v++ = 0;
}

void handleLine() {
  TgSerialCommand cmd = tgParseSerialLine(line);
  wipe(line, sizeof line);  // the raw line may contain the token

  switch (cmd.type) {
    case TGCMD_PING:
      Serial.println("TGPONG");
      break;
    case TGCMD_STATUS: {
      TgCredentials creds;
      const bool configured = tgStoreLoad(&creds);
      const TgServiceInfo info = tgServiceInfo();
      Serial.printf("TGSTATUS configured=%s user=%lld phase=%s\n", configured ? "yes" : "no",
                    static_cast<long long>(configured ? creds.ownerId : 0),
                    tgPhaseName(info.phase));
      wipe(&creds, sizeof creds);
      break;
    }
    case TGCMD_CLEAR:
      tgStoreClear();
      tgServiceNotifyCredentialsChanged();
      Serial.println("TGCLEAR OK");
      break;
    case TGCMD_SET:
      if (tgStoreSave(cmd.token, cmd.userId)) {
        tgServiceNotifyCredentialsChanged();
        Serial.println("TGSET OK");
      } else {
        Serial.println("TGSET ERR store");
      }
      break;
    case TGCMD_SET_INVALID:
      Serial.println("TGSET ERR format");
      break;
    case TGCMD_NONE:
      break;
  }
  wipe(&cmd, sizeof cmd);
}

}  // namespace

void serialProvisionPoll() {
  // Bounded work per call so the Wake-on-LAN loop is never held up by serial input.
  for (int budget = 0; budget < 256 && Serial.available() > 0; ++budget) {
    const int c = Serial.read();
    if (c < 0) break;
    if (c == '\r') continue;
    if (c == '\n') {
      if (!lineOverflow && lineLen > 0) {
        line[lineLen] = '\0';
        handleLine();
      } else if (lineOverflow) {
        Serial.println("TGSET ERR format");  // over-long line: discarded unread
      }
      wipe(line, sizeof line);
      lineLen = 0;
      lineOverflow = false;
      continue;
    }
    if (lineLen + 1 < sizeof line) {
      line[lineLen++] = static_cast<char>(c);
    } else {
      lineOverflow = true;
    }
  }
}
