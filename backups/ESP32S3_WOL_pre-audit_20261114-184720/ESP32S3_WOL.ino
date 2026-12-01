#include <WiFi.h>
#include <lwip/sockets.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>

#if __has_include("config.h")
#include "config.h"
#else
#include "config.example.h"
#endif

#include "wol_protocol.h"

namespace {

constexpr uint32_t WIFI_RETRY_INTERVAL_MS = 15000;
constexpr uint32_t RELAY_COOLDOWN_MS = 5000;
constexpr uint16_t SUNSHINE_HTTP_BASE_PORT = SUNSHINE_HTTP_PORT;
constexpr size_t LISTENER_COUNT = 7;

static_assert(SUNSHINE_HTTP_BASE_PORT > 0 &&
                  SUNSHINE_HTTP_BASE_PORT <= 65514,
              "SUNSHINE_HTTP_PORT must leave room for Moonlight's UDP port offsets");

int listenerSockets[LISTENER_COUNT] = {-1, -1, -1, -1, -1, -1, -1};
uint16_t moonlightWolPorts[LISTENER_COUNT];
int broadcastSocket = -1;
uint8_t pcEthernetMac[WOL_MAC_LENGTH];
bool pcMacConfigured = false;
uint32_t lastWiFiAttempt = 0;
uint32_t lastRelayTime = 0;
bool hasRelayedPacket = false;
bool udpRelayReady = false;
uint32_t lastUdpInitAttempt = 0;

// Diagnostics: counters plus a rate-limited log of every received datagram, so a
// remote test can distinguish "nothing arrived" from "arrived but rejected".
constexpr uint32_t STATUS_INTERVAL_MS = 60000;
constexpr uint32_t DIAG_WINDOW_MS = 10000;
constexpr uint32_t DIAG_MAX_LINES_PER_WINDOW = 40;
uint32_t lastStatusTime = 0;
uint32_t diagWindowStart = 0;
uint32_t diagLinesInWindow = 0;
uint32_t diagLinesDropped = 0;
uint32_t rxCount = 0;
uint32_t acceptedCount = 0;
uint32_t rejectedCount = 0;
uint32_t relayCount = 0;

bool allowDiagnosticLine() {
  const uint32_t now = millis();
  if (now - diagWindowStart >= DIAG_WINDOW_MS) {
    if (diagLinesDropped > 0) {
      Serial.printf("(%lu diagnostic lines suppressed by rate limit)\n",
                    static_cast<unsigned long>(diagLinesDropped));
    }
    diagWindowStart = now;
    diagLinesInWindow = 0;
    diagLinesDropped = 0;
  }
  if (diagLinesInWindow >= DIAG_MAX_LINES_PER_WINDOW) {
    ++diagLinesDropped;
    return false;
  }
  ++diagLinesInWindow;
  return true;
}

void printStatus() {
  const bool connected = WiFi.status() == WL_CONNECTED;
  Serial.printf("Status: uptime=%lus wifi=%s rssi=%d ip=%s rx=%lu accepted=%lu "
                "rejected=%lu relayed=%lu heap=%lu\n",
                static_cast<unsigned long>(millis() / 1000),
                connected ? "connected" : "DISCONNECTED",
                connected ? WiFi.RSSI() : 0,
                connected ? WiFi.localIP().toString().c_str() : "-",
                static_cast<unsigned long>(rxCount),
                static_cast<unsigned long>(acceptedCount),
                static_cast<unsigned long>(rejectedCount),
                static_cast<unsigned long>(relayCount),
                static_cast<unsigned long>(ESP.getFreeHeap()));
}

void startWiFi() {
  WiFi.mode(WIFI_STA);
  // Keep the radio awake so inbound unicast/ARP from the router is answered promptly.
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  lastWiFiAttempt = millis();
  Serial.println("Connecting to configured Wi-Fi");
}

bool openListener(size_t index) {
  const int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd < 0) {
    Serial.printf("UDP socket creation failed on port %u, errno=%d\n",
                  moonlightWolPorts[index], errno);
    return false;
  }

  int enabled = 1;
  if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled)) != 0) {
    Serial.printf("UDP reuse option failed on port %u, errno=%d\n",
                  moonlightWolPorts[index], errno);
    close(fd);
    return false;
  }

  sockaddr_in address = {};
  address.sin_family = AF_INET;
  address.sin_port = htons(moonlightWolPorts[index]);
  address.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
    Serial.printf("UDP bind failed on port %u, errno=%d\n",
                  moonlightWolPorts[index], errno);
    close(fd);
    return false;
  }

  const int flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
    Serial.printf("UDP nonblocking setup failed on port %u, errno=%d\n",
                  moonlightWolPorts[index], errno);
    close(fd);
    return false;
  }

  listenerSockets[index] = fd;
  Serial.printf("Listening for Moonlight WoL on UDP %u\n", moonlightWolPorts[index]);
  return true;
}

bool startUdpRelay() {
  buildMoonlightWakePorts(SUNSHINE_HTTP_BASE_PORT, moonlightWolPorts);
  bool allListenersStarted = true;
  for (size_t i = 0; i < LISTENER_COUNT; ++i) {
    bool duplicatePort = false;
    for (size_t previous = 0; previous < i; ++previous) {
      if (moonlightWolPorts[previous] == moonlightWolPorts[i]) {
        duplicatePort = true;
        break;
      }
    }
    if (duplicatePort) {
      continue;
    }
    if (listenerSockets[i] < 0 && !openListener(i)) {
      allListenersStarted = false;
    }
  }

  if (broadcastSocket < 0) {
    broadcastSocket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (broadcastSocket < 0) {
      Serial.printf("UDP broadcast socket creation failed, errno=%d\n", errno);
      return false;
    }
    int enabled = 1;
    if (setsockopt(broadcastSocket, SOL_SOCKET, SO_BROADCAST,
                   &enabled, sizeof(enabled)) != 0) {
      Serial.printf("Enabling SO_BROADCAST failed, errno=%d\n", errno);
      close(broadcastSocket);
      broadcastSocket = -1;
      return false;
    }
  }
  return allListenersStarted;
}

bool sendLanMagicPacket(uint16_t destinationPort, IPAddress* broadcastOut) {
  const IPAddress localIp = WiFi.localIP();
  const IPAddress subnetMask = WiFi.subnetMask();
  uint8_t localBytes[4];
  uint8_t maskBytes[4];
  uint8_t broadcastBytes[4];
  for (size_t i = 0; i < 4; ++i) {
    localBytes[i] = localIp[i];
    maskBytes[i] = subnetMask[i];
  }
  buildSubnetBroadcastAddress(localBytes, maskBytes, broadcastBytes);
  *broadcastOut = IPAddress(broadcastBytes);

  uint8_t packet[WOL_PACKET_LENGTH];
  buildMagicPacket(pcEthernetMac, packet);

  sockaddr_in destination = {};
  destination.sin_family = AF_INET;
  destination.sin_port = htons(destinationPort);
  const uint32_t broadcastValue =
      (static_cast<uint32_t>(broadcastBytes[0]) << 24) |
      (static_cast<uint32_t>(broadcastBytes[1]) << 16) |
      (static_cast<uint32_t>(broadcastBytes[2]) << 8) |
      static_cast<uint32_t>(broadcastBytes[3]);
  destination.sin_addr.s_addr = htonl(broadcastValue);

  const ssize_t sent = sendto(broadcastSocket, packet, sizeof(packet), 0,
                              reinterpret_cast<sockaddr*>(&destination),
                              sizeof(destination));
  if (sent != static_cast<ssize_t>(sizeof(packet))) {
    Serial.printf("LAN broadcast failed, errno=%d\n", errno);
    return false;
  }
  return true;
}

void processListener(size_t index) {
  if (listenerSockets[index] < 0) {
    return;
  }

  uint8_t packet[WOL_PACKET_LENGTH + 1];
  sockaddr_in source = {};
  socklen_t sourceLength = sizeof(source);
  const ssize_t received = recvfrom(listenerSockets[index], packet, sizeof(packet), 0,
                                    reinterpret_cast<sockaddr*>(&source), &sourceLength);
  if (received < 0) {
    if (errno != EAGAIN && errno != EWOULDBLOCK) {
      Serial.printf("UDP receive failed on port %u, errno=%d\n",
                    moonlightWolPorts[index], errno);
    }
    return;
  }

  ++rxCount;
  const size_t length = static_cast<size_t>(received);
  const uint16_t listenPort = moonlightWolPorts[index];
  char sourceText[16];
  strncpy(sourceText, inet_ntoa(source.sin_addr), sizeof(sourceText) - 1);
  sourceText[sizeof(sourceText) - 1] = '\0';
  const uint16_t sourcePort = ntohs(source.sin_port);

  uint8_t packetMac[WOL_MAC_LENGTH];
  const bool wellFormed = extractMagicPacketMac(packet, length, packetMac);
  if (!pcMacConfigured || !wellFormed ||
      memcmp(packetMac, pcEthernetMac, WOL_MAC_LENGTH) != 0) {
    ++rejectedCount;
    if (allowDiagnosticLine()) {
      if (wellFormed) {
        Serial.printf("REJECTED magic packet from %s:%u (UDP %u): target MAC "
                      "%02X:%02X:%02X:%02X:%02X:%02X is not the configured PC MAC\n",
                      sourceText, sourcePort, listenPort,
                      packetMac[0], packetMac[1], packetMac[2],
                      packetMac[3], packetMac[4], packetMac[5]);
      } else {
        Serial.printf("Ignored non-WoL datagram from %s:%u (UDP %u), %u bytes\n",
                      sourceText, sourcePort, listenPort,
                      static_cast<unsigned>(length));
      }
    }
    return;
  }

  ++acceptedCount;
  if (WiFi.status() != WL_CONNECTED || broadcastSocket < 0) {
    Serial.println("Valid Moonlight packet ignored: Wi-Fi is not connected");
    return;
  }

  const uint32_t now = millis();
  if (hasRelayedPacket && now - lastRelayTime < RELAY_COOLDOWN_MS) {
    if (allowDiagnosticLine()) {
      Serial.printf("Valid WoL from %s:%u (UDP %u) received; relay already sent "
                    "within cooldown\n", sourceText, sourcePort, listenPort);
    }
    return;
  }

  IPAddress lanBroadcast;
  if (sendLanMagicPacket(9, &lanBroadcast)) {
    hasRelayedPacket = true;
    lastRelayTime = now;
    ++relayCount;
    Serial.printf("Relayed Moonlight WoL from %s:%u (UDP %u) to LAN broadcast %s:9\n",
                  sourceText, sourcePort, listenPort,
                  lanBroadcast.toString().c_str());
  }
}

void maintainWiFi() {
  if (WiFi.status() == WL_CONNECTED) {
    return;
  }

  const uint32_t now = millis();
  if (now - lastWiFiAttempt >= WIFI_RETRY_INTERVAL_MS) {
    Serial.println("Wi-Fi disconnected; retrying");
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    lastWiFiAttempt = now;
  }
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.printf("Wake relay starting on %s\n", ESP.getChipModel());

  pcMacConfigured = parseEthernetMac(PC_ETHERNET_MAC, pcEthernetMac);
  if (!pcMacConfigured) {
    Serial.println("ERROR: Set PC_ETHERNET_MAC to the PC's wired Ethernet MAC.");
  }

  startWiFi();
}

void loop() {
  static bool wasConnected = false;
  maintainWiFi();
  if (WiFi.status() == WL_CONNECTED) {
    if (!wasConnected) {
      Serial.printf("Wi-Fi connected; ESP32 STA MAC: %s; LAN IP: %s\n",
                    WiFi.macAddress().c_str(), WiFi.localIP().toString().c_str());
      wasConnected = true;
    }
    const uint32_t now = millis();
    if (!udpRelayReady && now - lastUdpInitAttempt >= 5000) {
      lastUdpInitAttempt = now;
      udpRelayReady = startUdpRelay();
      if (!udpRelayReady) {
        Serial.println("UDP relay startup incomplete; retrying while Wi-Fi remains connected");
      }
    }
  } else {
    if (wasConnected) {
      Serial.println("Wi-Fi connection lost");
      wasConnected = false;
    }
  }

  if (udpRelayReady) {
    for (size_t i = 0; i < LISTENER_COUNT; ++i) {
      processListener(i);
    }
  }

  if (millis() - lastStatusTime >= STATUS_INTERVAL_MS) {
    lastStatusTime = millis();
    printStatus();
  }
  delay(1);
}
