#ifndef ESP32S3_WOL_PROTOCOL_H
#define ESP32S3_WOL_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static const size_t WOL_MAC_LENGTH = 6;
static const size_t WOL_PACKET_LENGTH = 102;

inline int wolHexValue(char value) {
  if (value >= '0' && value <= '9') return value - '0';
  if (value >= 'a' && value <= 'f') return value - 'a' + 10;
  if (value >= 'A' && value <= 'F') return value - 'A' + 10;
  return -1;
}

inline bool parseEthernetMac(const char* text, uint8_t mac[WOL_MAC_LENGTH]) {
  if (text == nullptr || mac == nullptr || strlen(text) != 17) {
    return false;
  }
  for (size_t i = 0; i < WOL_MAC_LENGTH; ++i) {
    const size_t offset = i * 3;
    const int high = wolHexValue(text[offset]);
    const int low = wolHexValue(text[offset + 1]);
    if (high < 0 || low < 0 ||
        (i < WOL_MAC_LENGTH - 1 && text[offset + 2] != ':')) {
      return false;
    }
    mac[i] = static_cast<uint8_t>((high << 4) | low);
  }

  bool allZero = true;
  bool allBroadcast = true;
  for (size_t i = 0; i < WOL_MAC_LENGTH; ++i) {
    allZero = allZero && mac[i] == 0;
    allBroadcast = allBroadcast && mac[i] == 0xff;
  }
  return (mac[0] & 0x01) == 0 && !allZero && !allBroadcast;
}

inline void buildMagicPacket(const uint8_t mac[WOL_MAC_LENGTH],
                             uint8_t packet[WOL_PACKET_LENGTH]) {
  memset(packet, 0xff, 6);
  for (size_t repeat = 0; repeat < 16; ++repeat) {
    memcpy(packet + 6 + repeat * WOL_MAC_LENGTH, mac, WOL_MAC_LENGTH);
  }
}

inline void buildSubnetBroadcastAddress(const uint8_t localIp[4],
                                        const uint8_t subnetMask[4],
                                        uint8_t broadcast[4]) {
  for (size_t i = 0; i < 4; ++i) {
    broadcast[i] = (localIp[i] & subnetMask[i]) |
                   static_cast<uint8_t>(~subnetMask[i]);
  }
}

inline void buildMoonlightWakePorts(uint16_t sunshineHttpPort,
                                    uint16_t ports[7]) {
  static const uint16_t dynamicOffsets[5] = {9, 10, 11, 13, 21};
  ports[0] = 9;
  ports[1] = 47009;
  for (size_t i = 0; i < 5; ++i) {
    ports[i + 2] = sunshineHttpPort + dynamicOffsets[i];
  }
}

inline bool matchesMagicPacket(const uint8_t* packet,
                              size_t length,
                              const uint8_t mac[WOL_MAC_LENGTH]) {
  if (packet == nullptr || mac == nullptr || length != WOL_PACKET_LENGTH) {
    return false;
  }
  for (size_t i = 0; i < 6; ++i) {
    if (packet[i] != 0xff) return false;
  }
  for (size_t repeat = 0; repeat < 16; ++repeat) {
    if (memcmp(packet + 6 + repeat * WOL_MAC_LENGTH, mac, WOL_MAC_LENGTH) != 0) {
      return false;
    }
  }
  return true;
}

// Diagnostic helper: if the datagram is a well-formed magic packet for any MAC,
// copy that MAC out so a rejection can be logged with the MAC the sender used.
inline bool extractMagicPacketMac(const uint8_t* packet,
                                  size_t length,
                                  uint8_t macOut[WOL_MAC_LENGTH]) {
  if (packet == nullptr || macOut == nullptr || length != WOL_PACKET_LENGTH) {
    return false;
  }
  if (!matchesMagicPacket(packet, length, packet + 6)) {
    return false;
  }
  memcpy(macOut, packet + 6, WOL_MAC_LENGTH);
  return true;
}

// Why a datagram was or was not accepted. Used for distinguishable diagnostics;
// acceptance rules are identical to matchesMagicPacket().
enum WolVerdict {
  WOL_ACCEPT = 0,          // valid 102-byte magic packet for the configured MAC
  WOL_REJECT_TOO_SHORT,    // fewer than 102 bytes (truncated / not WoL)
  WOL_REJECT_TOO_LONG,     // more than 102 bytes (trailing data)
  WOL_REJECT_BAD_HEADER,   // first six bytes are not all 0xFF
  WOL_REJECT_BAD_REPEAT,   // the 16 MAC repetitions are not all identical
  WOL_REJECT_WRONG_MAC     // well-formed magic packet for a different MAC
};

// Classify a received datagram. `length` is the true datagram length; callers must
// receive into a buffer larger than WOL_PACKET_LENGTH so oversize is detectable.
// If the packet is a well-formed magic packet (any MAC) and seenMacOut is non-null,
// the MAC it carries is copied out (for WOL_ACCEPT and WOL_REJECT_WRONG_MAC).
inline WolVerdict classifyWolDatagram(const uint8_t* packet,
                                      size_t length,
                                      const uint8_t targetMac[WOL_MAC_LENGTH],
                                      uint8_t* seenMacOut) {
  if (packet == nullptr || targetMac == nullptr) return WOL_REJECT_TOO_SHORT;
  if (length < WOL_PACKET_LENGTH) return WOL_REJECT_TOO_SHORT;
  if (length > WOL_PACKET_LENGTH) return WOL_REJECT_TOO_LONG;
  for (size_t i = 0; i < 6; ++i) {
    if (packet[i] != 0xff) return WOL_REJECT_BAD_HEADER;
  }
  for (size_t repeat = 1; repeat < 16; ++repeat) {
    if (memcmp(packet + 6, packet + 6 + repeat * WOL_MAC_LENGTH, WOL_MAC_LENGTH) != 0) {
      return WOL_REJECT_BAD_REPEAT;
    }
  }
  if (seenMacOut != nullptr) memcpy(seenMacOut, packet + 6, WOL_MAC_LENGTH);
  return memcmp(packet + 6, targetMac, WOL_MAC_LENGTH) == 0 ? WOL_ACCEPT
                                                            : WOL_REJECT_WRONG_MAC;
}

inline const char* wolVerdictName(WolVerdict verdict) {
  switch (verdict) {
    case WOL_ACCEPT: return "valid";
    case WOL_REJECT_TOO_SHORT: return "invalid length (too short)";
    case WOL_REJECT_TOO_LONG: return "invalid length (too long)";
    case WOL_REJECT_BAD_HEADER: return "bad synchronization header";
    case WOL_REJECT_BAD_REPEAT: return "inconsistent MAC repetitions";
    case WOL_REJECT_WRONG_MAC: return "wrong destination MAC";
  }
  return "unknown";
}

// True if a relay is permitted now. Unsigned subtraction keeps this correct across
// the 32-bit millis() rollover (~49.7 days).
inline bool wolRelayAllowed(bool hasRelayed, uint32_t lastRelayMs,
                            uint32_t nowMs, uint32_t cooldownMs) {
  return !hasRelayed || (uint32_t)(nowMs - lastRelayMs) >= cooldownMs;
}

#endif
