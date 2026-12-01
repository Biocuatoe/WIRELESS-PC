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

  puts("Moonlight relay protocol tests passed.");
  return 0;
}
