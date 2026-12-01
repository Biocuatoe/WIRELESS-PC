#include "../wol_protocol.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main() {
  const uint8_t mac[WOL_MAC_LENGTH] = {0x02, 0x1a, 0x2b, 0x3c, 0x4d, 0x5e};
  uint8_t parsedMac[WOL_MAC_LENGTH];
  assert(parseEthernetMac("02:1A:2B:3C:4D:5E", parsedMac));
  assert(memcmp(parsedMac, mac, sizeof(mac)) == 0);
  assert(!parseEthernetMac("01:1A:2B:3C:4D:5E", parsedMac));
  assert(!parseEthernetMac("00:00:00:00:00:00", parsedMac));
  assert(!parseEthernetMac("FF:FF:FF:FF:FF:FF", parsedMac));
  assert(!parseEthernetMac("02:1A:2B:3C:4D", parsedMac));

  uint8_t packet[WOL_PACKET_LENGTH];
  buildMagicPacket(mac, packet);
  assert(sizeof(packet) == 102);
  assert(matchesMagicPacket(packet, sizeof(packet), mac));
  for (size_t i = 0; i < 6; ++i) assert(packet[i] == 0xff);
  for (size_t repeat = 0; repeat < 16; ++repeat) {
    assert(memcmp(packet + 6 + repeat * WOL_MAC_LENGTH, mac, WOL_MAC_LENGTH) == 0);
  }
  assert(packet[WOL_PACKET_LENGTH - 1] == mac[WOL_MAC_LENGTH - 1]);

  uint8_t wrongMac[WOL_MAC_LENGTH] = {0x02, 0x1a, 0x2b, 0x3c, 0x4d, 0x5f};
  assert(!matchesMagicPacket(packet, sizeof(packet), wrongMac));

  uint8_t extracted[WOL_MAC_LENGTH];
  assert(extractMagicPacketMac(packet, sizeof(packet), extracted));
  assert(memcmp(extracted, mac, sizeof(mac)) == 0);
  uint8_t otherPacket[WOL_PACKET_LENGTH];
  buildMagicPacket(wrongMac, otherPacket);
  assert(extractMagicPacketMac(otherPacket, sizeof(otherPacket), extracted));
  assert(memcmp(extracted, wrongMac, sizeof(wrongMac)) == 0);
  otherPacket[50] ^= 0x01;  // one corrupted MAC repetition
  assert(!extractMagicPacketMac(otherPacket, sizeof(otherPacket), extracted));
  assert(!extractMagicPacketMac(packet, sizeof(packet) - 1, extracted));
  assert(!matchesMagicPacket(packet, sizeof(packet) - 1, mac));
  packet[0] = 0;
  assert(!matchesMagicPacket(packet, sizeof(packet), mac));

  const uint8_t localIp24[4] = {192, 168, 10, 23};
  const uint8_t mask24[4] = {255, 255, 255, 0};
  uint8_t broadcast[4];
  buildSubnetBroadcastAddress(localIp24, mask24, broadcast);
  const uint8_t expected24[4] = {192, 168, 10, 255};
  assert(memcmp(broadcast, expected24, sizeof(expected24)) == 0);

  const uint8_t mask20[4] = {255, 255, 240, 0};
  buildSubnetBroadcastAddress(localIp24, mask20, broadcast);
  const uint8_t expected20[4] = {192, 168, 15, 255};
  assert(memcmp(broadcast, expected20, sizeof(expected20)) == 0);

  uint16_t ports[7];
  buildMoonlightWakePorts(47989, ports);
  const uint16_t expectedPorts[7] = {9, 47009, 47998, 47999, 48000, 48002, 48010};
  assert(memcmp(ports, expectedPorts, sizeof(expectedPorts)) == 0);
  buildMoonlightWakePorts(48000, ports);
  assert(ports[2] == 48009 && ports[6] == 48021);

  // ---- classifyWolDatagram(): every rejection reason is distinguishable ----
  {
    uint8_t good[WOL_PACKET_LENGTH];
    buildMagicPacket(mac, good);
    uint8_t seen[WOL_MAC_LENGTH] = {};

    // Valid 102-byte packet for the configured MAC.
    assert(classifyWolDatagram(good, sizeof(good), mac, seen) == WOL_ACCEPT);
    assert(memcmp(seen, mac, sizeof(mac)) == 0);

    // Incorrect length: truncated (every shorter length) and extra trailing bytes.
    for (size_t len = 0; len < WOL_PACKET_LENGTH; ++len) {
      assert(classifyWolDatagram(good, len, mac, nullptr) == WOL_REJECT_TOO_SHORT);
    }
    uint8_t oversize[WOL_PACKET_LENGTH + 1];
    memcpy(oversize, good, sizeof(good));
    oversize[WOL_PACKET_LENGTH] = 0x00;  // one trailing byte
    assert(classifyWolDatagram(oversize, sizeof(oversize), mac, nullptr) == WOL_REJECT_TOO_LONG);

    // Wrong target MAC: well-formed, reports the MAC it carried.
    uint8_t other[WOL_PACKET_LENGTH];
    buildMagicPacket(wrongMac, other);
    memset(seen, 0, sizeof(seen));
    assert(classifyWolDatagram(other, sizeof(other), mac, seen) == WOL_REJECT_WRONG_MAC);
    assert(memcmp(seen, wrongMac, sizeof(wrongMac)) == 0);

    // Invalid synchronization header: each of the six bytes individually.
    for (size_t i = 0; i < 6; ++i) {
      uint8_t bad[WOL_PACKET_LENGTH];
      memcpy(bad, good, sizeof(good));
      bad[i] = 0xfe;
      assert(classifyWolDatagram(bad, sizeof(bad), mac, nullptr) == WOL_REJECT_BAD_HEADER);
    }

    // Inconsistent repetitions: corrupt any one of the 16 repetitions, any byte.
    for (size_t pos = 6; pos < WOL_PACKET_LENGTH; ++pos) {
      uint8_t bad[WOL_PACKET_LENGTH];
      memcpy(bad, good, sizeof(good));
      bad[pos] ^= 0x01;
      const WolVerdict v = classifyWolDatagram(bad, sizeof(bad), mac, nullptr);
      // Corrupting the first repetition makes it differ from the other 15.
      assert(v == WOL_REJECT_BAD_REPEAT);
    }

    // Unexpected payloads: all zeros, all 0xFF, text, Sunshine-style control bytes.
    uint8_t zeros[WOL_PACKET_LENGTH] = {};
    assert(classifyWolDatagram(zeros, sizeof(zeros), mac, nullptr) == WOL_REJECT_BAD_HEADER);
    uint8_t ones[WOL_PACKET_LENGTH];
    memset(ones, 0xff, sizeof(ones));
    assert(classifyWolDatagram(ones, sizeof(ones), mac, nullptr) == WOL_REJECT_WRONG_MAC);
    const uint8_t text[] = "GET / HTTP/1.1\r\n\r\n";
    assert(classifyWolDatagram(text, sizeof(text), mac, nullptr) == WOL_REJECT_TOO_SHORT);

    // Null guards.
    assert(classifyWolDatagram(nullptr, WOL_PACKET_LENGTH, mac, nullptr) == WOL_REJECT_TOO_SHORT);
    assert(classifyWolDatagram(good, sizeof(good), nullptr, nullptr) == WOL_REJECT_TOO_SHORT);

    // classify() and matchesMagicPacket() must agree on acceptance for all of the above.
    assert((classifyWolDatagram(good, sizeof(good), mac, nullptr) == WOL_ACCEPT) ==
           matchesMagicPacket(good, sizeof(good), mac));
    assert((classifyWolDatagram(other, sizeof(other), mac, nullptr) == WOL_ACCEPT) ==
           matchesMagicPacket(other, sizeof(other), mac));

    // Names are non-empty and distinct for every verdict.
    for (int a = 0; a <= WOL_REJECT_WRONG_MAC; ++a) {
      assert(wolVerdictName(static_cast<WolVerdict>(a))[0] != '\0');
      for (int b = a + 1; b <= WOL_REJECT_WRONG_MAC; ++b) {
        assert(strcmp(wolVerdictName(static_cast<WolVerdict>(a)),
                      wolVerdictName(static_cast<WolVerdict>(b))) != 0);
      }
    }
  }

  // ---- Rate limiting / rapid packets (5 s cooldown, as used by the sketch) ----
  {
    const uint32_t cooldown = 5000;
    assert(wolRelayAllowed(false, 0, 0, cooldown));            // first packet always relays
    assert(!wolRelayAllowed(true, 1000, 1000, cooldown));      // same instant
    assert(!wolRelayAllowed(true, 1000, 5999, cooldown));      // just inside window
    assert(wolRelayAllowed(true, 1000, 6000, cooldown));       // window elapsed
    // Moonlight sends 7 packets in a burst: exactly one relay should result.
    uint32_t last = 0;
    bool relayed = false;
    int relays = 0;
    for (int i = 0; i < 7; ++i) {
      const uint32_t now = 10000 + static_cast<uint32_t>(i) * 3;
      if (wolRelayAllowed(relayed, last, now, cooldown)) {
        relayed = true;
        last = now;
        ++relays;
      }
    }
    assert(relays == 1);
    // millis() rollover: last relay just before wrap, "now" just after.
    assert(!wolRelayAllowed(true, 0xFFFFFF00u, 0x00000100u, cooldown));
    assert(wolRelayAllowed(true, 0xFFFFF000u, 0x00001000u, cooldown));
  }

  puts("Moonlight relay protocol tests passed.");
  return 0;
}
