#ifndef ESP32S3_WOL_TG_NET_H
#define ESP32S3_WOL_TG_NET_H

// HTTPS transport to the Telegram Bot API. One TLS connection is kept alive between
// calls; reset() drops it so the next call performs a brand-new DNS lookup, TCP
// connect and TLS handshake (used after ANY error and after every Wi-Fi loss).
//
// Security properties (see RECOVERY_AND_RELIABILITY.md):
//  * The server certificate chain AND host name are always validated against the CA
//    bundle embedded in the Arduino-ESP32 core (setInsecure() is never used).
//  * The bot token is part of the request path. This module never logs the path or
//    the token, and the build forces CORE_DEBUG_LEVEL=0 (core debug logs could print
//    request URLs).

#include <NetworkClientSecure.h>
#include <stddef.h>
#include <stdint.h>

struct TgHttpResult {
  int httpCode;     // > 0: HTTP status; <= 0: transport error (HTTPClient error code)
  bool overflow;    // response did not fit the buffer
  size_t bodyLen;
};

class TgNet {
 public:
  TgNet();

  // POST https://<TG_API_HOST>/bot<token>/<method> with a JSON body. The response body
  // is written NUL-terminated into respBuf. readTimeoutMs bounds every socket read, so
  // a long poll of N seconds needs readTimeoutMs > N*1000.
  TgHttpResult post(const char* token, const char* method, const char* jsonBody,
                    size_t bodyLen, char* respBuf, size_t respSize,
                    uint32_t readTimeoutMs);

  void reset();  // close the connection (next post() reconnects from scratch)

 private:
  void attachCaBundle();
  NetworkClientSecure client_;
};

#endif
