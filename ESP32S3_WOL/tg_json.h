#ifndef ESP32S3_WOL_TG_JSON_H
#define ESP32S3_WOL_TG_JSON_H

// Minimal, bounded, allocation-free JSON reader for Telegram Bot API responses.
// Pure C++11, no Arduino dependency, so it is unit-tested on the host (tests/).
//
// Why hand-written: the only dependency-free alternative is ArduinoJson, and the
// project rule is "no unnecessary dependencies". The reader is a pull parser: the
// caller walks the document and either reads a value it wants or skips it.
//
//   JsonReader r(body, len);
//   r.beginObject();
//   char key[16];
//   while (r.nextMember(key, sizeof key)) {
//     if (!strcmp(key, "id")) r.readInt64(&id); else r.skipValue();
//   }
//   if (!r.ok()) ...;      // ok() is sticky: any malformed input clears it for good
//
// Hard limits: nesting depth (skipValue) 12; integers up to 18 digits; strings are
// copied into caller buffers and truncated (never overflowed); non-ASCII \u escapes
// become '?' (only ASCII fields are ever compared).

#include <stddef.h>
#include <stdint.h>
#include <string.h>

class JsonReader {
 public:
  JsonReader(const char* text, size_t length)
      : p_(text), end_(text != nullptr ? text + length : text),
        ok_(text != nullptr), first_(false), truncated_(false) {}

  bool ok() const { return ok_; }
  // True if the most recent readString() had to cut its output short.
  bool lastStringTruncated() const { return truncated_; }

  bool atEnd() { skipWs(); return p_ >= end_; }
  char peek() { skipWs(); return p_ < end_ ? *p_ : '\0'; }

  bool beginObject() {
    if (!expect('{')) return false;
    first_ = true;
    return true;
  }

  bool beginArray() {
    if (!expect('[')) return false;
    first_ = true;
    return true;
  }

  // After beginObject(): true if another member follows (key copied, ':' consumed,
  // value NOT consumed). False at '}' (consumed) or on error -- check ok().
  // A key longer than the buffer is reported as "" so it can never alias a prefix.
  bool nextMember(char* key, size_t keySize) {
    if (!ok_) return false;
    skipWs();
    if (p_ >= end_) return fail();
    if (*p_ == '}') {
      ++p_;
      first_ = false;
      return false;
    }
    if (!first_) {
      if (*p_ != ',') return fail();
      ++p_;
    }
    first_ = false;
    if (!readString(key, keySize)) return false;
    if (truncated_ && key != nullptr && keySize > 0) key[0] = '\0';
    skipWs();
    if (p_ >= end_ || *p_ != ':') return fail();
    ++p_;
    return true;
  }

  // After beginArray(): true if another element follows (element NOT consumed).
  // False at ']' (consumed) or on error -- check ok().
  bool nextElement() {
    if (!ok_) return false;
    skipWs();
    if (p_ >= end_) return fail();
    if (*p_ == ']') {
      ++p_;
      first_ = false;
      return false;
    }
    if (!first_) {
      if (*p_ != ',') return fail();
      ++p_;
      skipWs();
      if (p_ >= end_ || *p_ == ']') return fail();  // trailing comma
    }
    first_ = false;
    return true;
  }

  bool readString(char* out, size_t size) {
    if (!ok_) return false;
    skipWs();
    if (p_ >= end_ || *p_ != '"') return fail();
    ++p_;
    size_t n = 0;
    truncated_ = false;
    for (;;) {
      if (p_ >= end_) return fail();
      const unsigned char c = static_cast<unsigned char>(*p_++);
      if (c == '"') break;
      if (c < 0x20) return fail();  // raw control characters are not valid JSON
      if (c != '\\') {
        emit(out, size, &n, static_cast<char>(c));
        continue;
      }
      if (p_ >= end_) return fail();
      const char e = *p_++;
      switch (e) {
        case '"': case '\\': case '/': emit(out, size, &n, e); break;
        case 'b': emit(out, size, &n, '\b'); break;
        case 'f': emit(out, size, &n, '\f'); break;
        case 'n': emit(out, size, &n, '\n'); break;
        case 'r': emit(out, size, &n, '\r'); break;
        case 't': emit(out, size, &n, '\t'); break;
        case 'u': {
          unsigned cp = 0;
          if (!hex4(&cp)) return fail();
          if (cp >= 0xD800 && cp <= 0xDBFF) {  // surrogate pair -> one '?'
            if (end_ - p_ >= 6 && p_[0] == '\\' && p_[1] == 'u') {
              p_ += 2;
              unsigned low = 0;
              if (!hex4(&low)) return fail();
            }
            emit(out, size, &n, '?');
          } else if (cp > 0 && cp < 0x80) {
            emit(out, size, &n, static_cast<char>(cp));
          } else {
            emit(out, size, &n, '?');
          }
          break;
        }
        default: return fail();
      }
    }
    if (out != nullptr && size > 0) out[n] = '\0';  // n <= size - 1 by emit()
    return true;
  }

  // Integers only (Telegram ids). Fractions/exponents are rejected.
  bool readInt64(int64_t* out) {
    if (!ok_) return false;
    skipWs();
    bool negative = false;
    if (p_ < end_ && *p_ == '-') {
      negative = true;
      ++p_;
    }
    if (p_ >= end_ || *p_ < '0' || *p_ > '9') return fail();
    if (*p_ == '0' && p_ + 1 < end_ && p_[1] >= '0' && p_[1] <= '9') return fail();
    uint64_t value = 0;
    size_t digits = 0;
    while (p_ < end_ && *p_ >= '0' && *p_ <= '9') {
      if (++digits > 18) return fail();
      value = value * 10 + static_cast<uint64_t>(*p_ - '0');
      ++p_;
    }
    if (p_ < end_ && (*p_ == '.' || *p_ == 'e' || *p_ == 'E')) return fail();
    if (out != nullptr) {
      *out = negative ? -static_cast<int64_t>(value) : static_cast<int64_t>(value);
    }
    return true;
  }

  bool readBool(bool* out) {
    if (!ok_) return false;
    skipWs();
    if (literal("true")) {
      if (out != nullptr) *out = true;
      return true;
    }
    if (literal("false")) {
      if (out != nullptr) *out = false;
      return true;
    }
    return fail();
  }

  // Skips one complete value of any type (validating its syntax).
  bool skipValue(int depth = 0) {
    if (!ok_) return false;
    if (depth > kMaxDepth) return fail();
    skipWs();
    if (p_ >= end_) return fail();
    const char c = *p_;
    if (c == '"') return skipString();
    if (c == '{') return skipContainer('}', true, depth);
    if (c == '[') return skipContainer(']', false, depth);
    if (c == 't') return literal("true") || fail();
    if (c == 'f') return literal("false") || fail();
    if (c == 'n') return literal("null") || fail();
    return skipNumber();
  }

 private:
  static const int kMaxDepth = 12;

  const char* p_;
  const char* end_;
  bool ok_;
  bool first_;
  bool truncated_;

  bool fail() {
    ok_ = false;
    return false;
  }

  void skipWs() {
    while (p_ < end_ && (*p_ == ' ' || *p_ == '\t' || *p_ == '\n' || *p_ == '\r')) ++p_;
  }

  bool expect(char c) {
    if (!ok_) return false;
    skipWs();
    if (p_ >= end_ || *p_ != c) return fail();
    ++p_;
    return true;
  }

  void emit(char* out, size_t size, size_t* n, char c) {
    if (out != nullptr && size > 0 && *n + 1 < size) {
      out[(*n)++] = c;
    } else {
      truncated_ = true;
    }
  }

  bool hex4(unsigned* value) {
    if (end_ - p_ < 4) return false;
    unsigned v = 0;
    for (int i = 0; i < 4; ++i) {
      const char c = *p_++;
      unsigned d;
      if (c >= '0' && c <= '9') d = static_cast<unsigned>(c - '0');
      else if (c >= 'a' && c <= 'f') d = static_cast<unsigned>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') d = static_cast<unsigned>(c - 'A' + 10);
      else return false;
      v = (v << 4) | d;
    }
    *value = v;
    return true;
  }

  // Consumes `word` only if it matches exactly; does not change ok_.
  bool literal(const char* word) {
    const size_t n = strlen(word);
    if (static_cast<size_t>(end_ - p_) < n || memcmp(p_, word, n) != 0) return false;
    p_ += n;
    return true;
  }

  bool skipString() {
    if (p_ >= end_ || *p_ != '"') return fail();
    ++p_;
    for (;;) {
      if (p_ >= end_) return fail();
      const unsigned char c = static_cast<unsigned char>(*p_++);
      if (c == '"') return true;
      if (c < 0x20) return fail();
      if (c == '\\') {
        if (p_ >= end_) return fail();
        const char e = *p_++;
        if (e == 'u') {
          unsigned ignored = 0;
          if (!hex4(&ignored)) return fail();
        } else if (e != '"' && e != '\\' && e != '/' && e != 'b' && e != 'f' && e != 'n' &&
                   e != 'r' && e != 't') {
          return fail();  // same strictness as readString()
        }
      }
    }
  }

  bool skipNumber() {
    if (p_ < end_ && *p_ == '-') ++p_;
    if (p_ >= end_ || *p_ < '0' || *p_ > '9') return fail();
    if (*p_ == '0') {
      ++p_;
    } else {
      while (p_ < end_ && *p_ >= '0' && *p_ <= '9') ++p_;
    }
    if (p_ < end_ && *p_ == '.') {
      ++p_;
      if (p_ >= end_ || *p_ < '0' || *p_ > '9') return fail();
      while (p_ < end_ && *p_ >= '0' && *p_ <= '9') ++p_;
    }
    if (p_ < end_ && (*p_ == 'e' || *p_ == 'E')) {
      ++p_;
      if (p_ < end_ && (*p_ == '+' || *p_ == '-')) ++p_;
      if (p_ >= end_ || *p_ < '0' || *p_ > '9') return fail();
      while (p_ < end_ && *p_ >= '0' && *p_ <= '9') ++p_;
    }
    return true;
  }

  bool skipContainer(char closer, bool isObject, int depth) {
    ++p_;  // opener
    bool first = true;
    for (;;) {
      skipWs();
      if (p_ >= end_) return fail();
      if (*p_ == closer) {
        ++p_;
        return true;
      }
      if (!first) {
        if (*p_ != ',') return fail();
        ++p_;
        skipWs();
        if (p_ >= end_ || *p_ == closer) return fail();  // trailing comma
      }
      first = false;
      if (isObject) {
        if (!skipString()) return false;
        skipWs();
        if (p_ >= end_ || *p_ != ':') return fail();
        ++p_;
      }
      if (!skipValue(depth + 1)) return false;
    }
  }
};

#endif
