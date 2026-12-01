#include "tg_net.h"

#include "app_config.h"

// The bot token is part of every request path ("/bot<token>/<method>"), and the
// Arduino-ESP32 core's Debug/Verbose logging (levels 4 and 5) can print request URLs.
// Refuse to build a firmware that holds real credentials with such logging enabled.
// Arduino IDE: Tools > Core Debug Level > None (the default).
#if defined(CORE_DEBUG_LEVEL) && CORE_DEBUG_LEVEL >= 4
#error "CORE_DEBUG_LEVEL >= 4 can print the Telegram bot token in logs. Set Core Debug Level to None/Error/Warn/Info."
#endif

#include <HTTPClient.h>
#include <Stream.h>
#include <stdio.h>
#include <string.h>

// The Arduino-ESP32 core links Espressif's default CA bundle (CONFIG_MBEDTLS_
// CERTIFICATE_BUNDLE_DEFAULT_FULL) into libmbedtls. These symbols delimit it.
extern const uint8_t x509_crt_bundle_start[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t x509_crt_bundle_end[] asm("_binary_x509_crt_bundle_end");

namespace {

constexpr uint32_t CONNECT_TIMEOUT_MS = 8000;
constexpr unsigned long TLS_HANDSHAKE_TIMEOUT_S = 10;  // core default is 120 s

// A Stream that stores at most `capacity-1` bytes. Refusing the excess (write returns
// 0) makes HTTPClient::writeToStream() fail instead of buffering unbounded data, and
// the overflow flag lets the caller tell "too big" from a network error.
class CappedBuffer : public Stream {
 public:
  CappedBuffer(char* buf, size_t capacity) : buf_(buf), cap_(capacity), len_(0), overflow_(false) {}

  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t* data, size_t size) override {
    if (len_ + size + 1 > cap_) {
      overflow_ = true;
      return 0;
    }
    memcpy(buf_ + len_, data, size);
    len_ += size;
    buf_[len_] = '\0';
    return size;
  }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }

  size_t length() const { return len_; }
  bool overflow() const { return overflow_; }

 private:
  char* buf_;
  size_t cap_;
  size_t len_;
  bool overflow_;
};

}  // namespace

TgNet::TgNet() {
  attachCaBundle();
  client_.setHandshakeTimeout(TLS_HANDSHAKE_TIMEOUT_S);  // survives stop() (core keeps it)
}

// IMPORTANT (found on hardware 2026-11-15): NetworkClientSecure::stop() ->
// stop_ssl_socket() memset()s the TLS context and keeps only the timeouts, which ERASES
// the CA-bundle attach hook. Attaching once in the constructor therefore left every
// connection after the first stop() with no trusted CA, and every handshake failed
// (closed, i.e. securely, but permanently). Re-attach before every request.
// esp_crt_bundle_set() uses the embedded bundle in place (no heap allocation, verified
// with nm), so this costs nothing and cannot leak.
void TgNet::attachCaBundle() {
  client_.setCACertBundle(x509_crt_bundle_start,
                          static_cast<size_t>(x509_crt_bundle_end - x509_crt_bundle_start));
}

void TgNet::reset() { client_.stop(); }

TgHttpResult TgNet::post(const char* token, const char* method, const char* jsonBody,
                         size_t bodyLen, char* respBuf, size_t respSize,
                         uint32_t readTimeoutMs) {
  TgHttpResult result = {HTTPC_ERROR_CONNECTION_REFUSED, false, 0};
  if (respSize > 0) respBuf[0] = '\0';

  char path[160];
  const int n = snprintf(path, sizeof path, "/bot%s/%s", token, method);
  if (n <= 0 || static_cast<size_t>(n) >= sizeof path) return result;

  attachCaBundle();  // see attachCaBundle(): must be present for every new connection

  HTTPClient http;
  http.setReuse(true);  // keep-alive; reset() on any failure
  http.setConnectTimeout(CONNECT_TIMEOUT_MS);
  http.setTimeout(readTimeoutMs > 65000 ? 65000 : static_cast<uint16_t>(readTimeoutMs));
  http.setUserAgent("esp32-wake-relay");  // generic: no device/owner details
  if (!http.begin(client_, TG_API_HOST, 443, path, true)) {
    memset(path, 0, sizeof path);
    client_.stop();
    return result;
  }
  memset(path, 0, sizeof path);  // begin() copied it; do not leave the token on the stack
  http.addHeader("Content-Type", "application/json");

  const int code = http.POST(reinterpret_cast<uint8_t*>(const_cast<char*>(jsonBody)), bodyLen);
  result.httpCode = code;
  if (code > 0) {
    CappedBuffer sink(respBuf, respSize);
    const int written = http.writeToStream(&sink);
    result.bodyLen = sink.length();
    result.overflow = sink.overflow();
    if (written < 0 && !sink.overflow()) {
      // body could not be read completely: report it as a transport failure
      result.httpCode = written;
    }
  }
  http.end();
  if (result.httpCode <= 0) {
    // Self-explaining failures: mbedTLS's own error text (e.g. "X509 - Certificate
    // verification failed"). Contains no URL and no token.
    char detail[96];
    detail[0] = '\0';
    const int tlsErr = client_.lastError(detail, sizeof detail);
    if (tlsErr != 0) {
      Serial.printf("Telegram TLS/connect detail: -0x%04X %s\n",
                    static_cast<unsigned>(-tlsErr), detail);
    }
  }
  if (result.httpCode <= 0 || result.overflow) {
    client_.stop();  // never reuse a connection that failed or is mid-body
  }
  return result;
}
