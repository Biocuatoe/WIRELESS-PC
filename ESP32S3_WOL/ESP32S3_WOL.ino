#include <WiFi.h>
#include <lwip/sockets.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>

// Same config.h / config.example.h fallback as before, now shared with the Telegram
// modules (app_config.h also pulls in the optional tunables in tg_settings.h).
#include "app_config.h"

#include <esp_heap_caps.h>
#include <esp_netif.h>
#include <esp_task_wdt.h>

#include "health.h"
#include "health_logic.h"
#include "pc_monitor.h"
#include "reliability.h"
#include "serial_provision.h"
#include "tg_service.h"
#include "wake_service.h"
#include "wol_protocol.h"

namespace {

// ---- Long-term operation (see ENGINEERING_DESIGN.md) -------------------------------
// The relay loop sleeps in select() on its UDP sockets for at most this long, instead
// of spinning every millisecond. Bounds the latency of a Telegram wake request.
constexpr uint32_t LOOP_IDLE_MS = 100;
// Wi-Fi outage escalation: restart the Wi-Fi stack every 10 min; reboot once at 60 min.
constexpr uint32_t WIFI_STACK_RESTART_EVERY_MS = 10UL * 60UL * 1000UL;
constexpr uint32_t WIFI_REBOOT_AFTER_MS = 60UL * 60UL * 1000UL;
constexpr uint32_t SUPERVISOR_INTERVAL_MS = 1000;
constexpr uint32_t TX_POWER_EVAL_INTERVAL_MS = 60000;
constexpr uint32_t GATEWAY_LEARN_DELAY_MS = 30000;
constexpr TxPowerPolicy TX_POLICY{-45, -60, 10UL * 60UL * 1000UL};

uint32_t wifiStackRestartsThisOutage = 0;
uint32_t wifiStackRestartsTotal = 0;
uint32_t linkForcedReconnects = 0;
uint32_t connectedSinceMs = 0;
uint32_t lastSupervisorMs = 0;
uint32_t lastTxEvalMs = 0;
bool txReduced = false;
wifi_power_t defaultTxPower = WIFI_POWER_19_5dBm;  // replaced by the driver's value
LinkHealth linkHealth{LINK_SUSPECT_AFTER_MS, 120000UL, 2};
HeapGuard heapGuard{HEAP_GUARD_MIN_BLOCK, 15UL * 60UL * 1000UL};
uint32_t gatewayPingId = 0;
bool gatewayPingOutstanding = false;
bool gatewayPingIsLearning = false;
uint8_t gatewayLearnAttempts = 0;
uint32_t loopStackFree = 0;

constexpr uint32_t WIFI_RETRY_INTERVAL_MS = 15000;
constexpr uint32_t WIFI_RETRY_MAX_MS = 60000;
// Bounded backoff for Wi-Fi reconnect attempts: 15 s, 30 s, 60 s, 60 s ... (reset on
// every successful connection). wifiRetryDelayMs is the wait before the NEXT attempt.
Backoff wifiBackoff{WIFI_RETRY_INTERVAL_MS, WIFI_RETRY_MAX_MS};
uint32_t wifiRetryDelayMs = WIFI_RETRY_INTERVAL_MS;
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
uint32_t badLengthCount = 0;
uint32_t malformedCount = 0;
uint32_t wrongMacCount = 0;
uint32_t relayFailCount = 0;

// Wi-Fi supervision. The event callback runs in the Wi-Fi/event task, so it only
// records values; all logging happens from loop().
volatile uint32_t wifiDisconnectEvents = 0;
volatile uint8_t lastDisconnectReason = 0;
uint32_t reportedDisconnectEvents = 0;
uint32_t wifiDownSince = 0;
bool forceUdpInit = false;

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

size_t openListenerCount() {
  size_t open = 0;
  for (size_t i = 0; i < LISTENER_COUNT; ++i) {
    if (listenerSockets[i] >= 0) ++open;
  }
  return open;
}

void printStatus() {
  const bool connected = WiFi.status() == WL_CONNECTED;
  Serial.printf("Status: uptime=%lus wifi=%s rssi=%d ip=%s listeners=%u/%u "
                "rx=%lu accepted=%lu rejected=%lu (badlen=%lu malformed=%lu "
                "wrongmac=%lu) relayed=%lu relayfail=%lu wifidrops=%lu "
                "lastreason=%u heap=%lu\n",
                static_cast<unsigned long>(millis() / 1000),
                connected ? "connected" : "DISCONNECTED",
                connected ? WiFi.RSSI() : 0,
                connected ? WiFi.localIP().toString().c_str() : "-",
                static_cast<unsigned>(openListenerCount()),
                static_cast<unsigned>(LISTENER_COUNT),
                static_cast<unsigned long>(rxCount),
                static_cast<unsigned long>(acceptedCount),
                static_cast<unsigned long>(rejectedCount),
                static_cast<unsigned long>(badLengthCount),
                static_cast<unsigned long>(malformedCount),
                static_cast<unsigned long>(wrongMacCount),
                static_cast<unsigned long>(relayCount),
                static_cast<unsigned long>(relayFailCount),
                static_cast<unsigned long>(wifiDisconnectEvents),
                static_cast<unsigned>(lastDisconnectReason),
                static_cast<unsigned long>(ESP.getFreeHeap()));

  // Second line: Telegram/PC-monitor layer (never prints the token or any URL).
  const TgServiceInfo tg = tgServiceInfo();
  const PcSnapshot pc = pcMonitorSnapshot();
  Serial.printf("Telegram: phase=%s creds=%s sessions=%lu polls=%lu failures=%lu "
                "denied=%lu wakes=%lu discarded=%lu taskstackfree=%lu | PC=%s "
                "probefails=%u\n",
                tgPhaseName(tg.phase), tg.hasCredentials ? "yes" : "no",
                static_cast<unsigned long>(tg.sessions),
                static_cast<unsigned long>(tg.pollsOk),
                static_cast<unsigned long>(tg.failures),
                static_cast<unsigned long>(tg.unauthorized),
                static_cast<unsigned long>(tg.wakes),
                static_cast<unsigned long>(tg.discarded),
                static_cast<unsigned long>(tg.stackFreeBytes), pcStatusName(pc.status),
                static_cast<unsigned>(pc.consecutiveFailures));

  // Third line: long-term health. Heap "largest" falling while "free" stays flat would
  // mean fragmentation; stack values are the minimum free bytes ever (high-water mark).
  Serial.printf("Health: reset=\"%s\" boots=%lu heap=%lu min=%lu largest=%lu "
                "stackfree(loop/tg/pcmon)=%lu/%lu/%lu cpu=%luMHz ps=%s tx=%s "
                "wifistackrestarts=%lu linkreconnects=%lu gwping=%s die=%.1fC\n",
                healthResetSummary(), static_cast<unsigned long>(healthBootsSincePowerOn()),
                static_cast<unsigned long>(ESP.getFreeHeap()),
                static_cast<unsigned long>(ESP.getMinFreeHeap()),
                static_cast<unsigned long>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                static_cast<unsigned long>(loopStackFree),
                static_cast<unsigned long>(tg.stackFreeBytes),
                static_cast<unsigned long>(pcMonitorStackFreeBytes()),
                static_cast<unsigned long>(getCpuFrequencyMhz()),
                WIFI_MODEM_SLEEP ? "modem-sleep" : "off", txReduced ? "reduced" : "full",
                static_cast<unsigned long>(wifiStackRestartsTotal),
                static_cast<unsigned long>(linkForcedReconnects),
                linkHealth.gatewayPingable() ? "ok" : "unknown",
                // On-die sensor (driver range 10-50 C): a relative indicator for the
                // thermal comparison runs, not a board/ambient temperature.
                static_cast<double>(temperatureRead()));
}

void onWiFiEvent(arduino_event_id_t event, arduino_event_info_t info) {
  if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
    lastDisconnectReason = info.wifi_sta_disconnected.reason;
    wifiDisconnectEvents = wifiDisconnectEvents + 1;
  }
  if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED || event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
    // Event-driven: the other tasks sleep until told, instead of polling Wi-Fi status.
    tgServiceNotifyNetworkEvent();
    pcMonitorNotify();
  }
}

// Wi-Fi power save and transmit power, re-applied after every Wi-Fi (re)start.
void applyRadioSettings() {
  // Modem sleep: the radio sleeps between beacons and the AP buffers frames for it.
  // Everything this firmware now depends on is either initiated by the ESP32 (Telegram,
  // PC probe, magic packet) or a reply to it, which this mode handles normally. The
  // 2026-11-11 setSleep(false) was needed only for unsolicited Moonlight UDP forwarded
  // from the Internet -- see tg_settings.h (WIFI_MODEM_SLEEP).
  WiFi.setSleep(WIFI_MODEM_SLEEP ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE);
  const wifi_power_t current = WiFi.getTxPower();  // driver default (full power)
  if (static_cast<int>(current) > static_cast<int>(WIFI_POWER_8_5dBm)) defaultTxPower = current;
  txReduced = false;
}

void restoreFullTxPower() {
  if (!txReduced) return;
  WiFi.setTxPower(defaultTxPower);
  txReduced = false;
}

// Points the netif's FALLBACK DNS slot (never overwritten by DHCP) at a public
// resolver. lwIP only uses it if the router's DNS does not answer.
void applyDnsFallback() {
  if (DNS_FALLBACK_SERVER[0] == '\0') return;
  IPAddress addr;
  if (!addr.fromString(DNS_FALLBACK_SERVER)) return;
  esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  if (netif == nullptr) return;
  esp_netif_dns_info_t dns = {};
  dns.ip.type = ESP_IPADDR_TYPE_V4;
  dns.ip.u_addr.ip4.addr = static_cast<uint32_t>(addr);
  esp_netif_set_dns_info(netif, ESP_NETIF_DNS_FALLBACK, &dns);
}

void startWiFi() {
  WiFi.onEvent(onWiFiEvent);
  // Must precede mode(): keep the Wi-Fi configuration in RAM only. begin() runs again on
  // every reconnect attempt; with NVS storage each attempt could write flash, and the
  // configuration is compiled into the firmware anyway.
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  applyRadioSettings();
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  lastWiFiAttempt = millis();
  wifiBackoff.reset();
  wifiRetryDelayMs = wifiBackoff.nextDelayMs();  // first retry after 15 s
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

// Closes every socket so startUdpRelay() rebuilds them from scratch. Called on each
// Wi-Fi (re)connect so listener state never depends on what survived the outage.
void stopUdpRelay() {
  for (size_t i = 0; i < LISTENER_COUNT; ++i) {
    if (listenerSockets[i] >= 0) {
      close(listenerSockets[i]);
      listenerSockets[i] = -1;
    }
  }
  if (broadcastSocket >= 0) {
    close(broadcastSocket);
    broadcastSocket = -1;
  }
  udpRelayReady = false;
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
  Serial.printf("UDP relay: %u/%u listener sockets open, broadcast socket ok\n",
                static_cast<unsigned>(openListenerCount()),
                static_cast<unsigned>(LISTENER_COUNT));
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

  uint8_t packetMac[WOL_MAC_LENGTH] = {};
  const WolVerdict verdict = pcMacConfigured
      ? classifyWolDatagram(packet, length, pcEthernetMac, packetMac)
      : WOL_REJECT_WRONG_MAC;
  if (verdict != WOL_ACCEPT) {
    ++rejectedCount;
    if (verdict == WOL_REJECT_TOO_SHORT || verdict == WOL_REJECT_TOO_LONG) {
      ++badLengthCount;
    } else if (verdict == WOL_REJECT_WRONG_MAC && pcMacConfigured) {
      ++wrongMacCount;
    } else if (verdict != WOL_REJECT_WRONG_MAC) {
      ++malformedCount;
    }
    if (allowDiagnosticLine()) {
      if (verdict == WOL_REJECT_WRONG_MAC) {
        Serial.printf("REJECTED from %s:%u (UDP %u): %s, target %02X:%02X:%02X:%02X:%02X:%02X\n",
                      sourceText, sourcePort, listenPort, wolVerdictName(verdict),
                      packetMac[0], packetMac[1], packetMac[2],
                      packetMac[3], packetMac[4], packetMac[5]);
      } else {
        Serial.printf("REJECTED from %s:%u (UDP %u): %s, %u bytes\n",
                      sourceText, sourcePort, listenPort, wolVerdictName(verdict),
                      static_cast<unsigned>(length));
      }
    }
    return;
  }

  ++acceptedCount;
  if (WiFi.status() != WL_CONNECTED || broadcastSocket < 0) {
    ++relayFailCount;
    if (allowDiagnosticLine()) {
      Serial.printf("Valid WoL from %s:%u (UDP %u) NOT relayed: %s\n",
                    sourceText, sourcePort, listenPort,
                    WiFi.status() != WL_CONNECTED ? "Wi-Fi is not connected"
                                                  : "broadcast socket is closed");
    }
    return;
  }

  const uint32_t now = millis();
  if (!wolRelayAllowed(hasRelayedPacket, lastRelayTime, now, RELAY_COOLDOWN_MS)) {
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
  } else {
    // sendto() failed (details already logged). Drop the broadcast socket so the
    // supervisor in loop() recreates it instead of retrying a possibly dead one.
    ++relayFailCount;
    Serial.printf("Valid WoL from %s:%u (UDP %u) NOT relayed: LAN broadcast failed; "
                  "reinitializing broadcast socket\n",
                  sourceText, sourcePort, listenPort);
    if (broadcastSocket >= 0) {
      close(broadcastSocket);
      broadcastSocket = -1;
    }
    udpRelayReady = false;
  }
}

void maintainWiFi() {
  if (WiFi.status() == WL_CONNECTED) {
    return;
  }

  const uint32_t now = millis();
  if (now - lastWiFiAttempt >= wifiRetryDelayMs) {
    restoreFullTxPower();  // (re)associate at full power
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    lastWiFiAttempt = now;
    wifiRetryDelayMs = wifiBackoff.nextDelayMs();
    Serial.printf("Wi-Fi disconnected; retrying (if this fails, the next retry is in %lu s)\n",
                  static_cast<unsigned long>(wifiRetryDelayMs / 1000));
  }
}

// Telegram-initiated wake. The packet is built and sent by the SAME code the Moonlight
// path uses (buildMagicPacket() via sendLanMagicPacket()); only the surrounding
// decision (cooldown shared with the relay) is new. Runs in loopTask, which owns
// broadcastSocket, when the Telegram task posts a request through wake_service.
WakeResult serviceTelegramWake() {
  WakeResult result = {WAKE_NO_REPLY, 0};
  const uint32_t now = millis();
  const WakeGate gate = wakeGate(pcMacConfigured, WiFi.status() == WL_CONNECTED,
                                 broadcastSocket >= 0, hasRelayedPacket, lastRelayTime, now,
                                 RELAY_COOLDOWN_MS);
  if (gate == WAKE_GATE_NOT_CONFIGURED) {
    result.code = WAKE_NOT_CONFIGURED;
    Serial.println("Telegram wake NOT sent: PC_ETHERNET_MAC is not configured");
    return result;
  }
  if (gate == WAKE_GATE_NO_WIFI) {
    ++relayFailCount;
    result.code = WAKE_NO_WIFI;
    Serial.println("Telegram wake NOT sent: Wi-Fi is not connected or broadcast socket closed");
    return result;
  }
  if (gate == WAKE_GATE_COOLDOWN) {
    result.code = WAKE_COOLDOWN;
    result.secondsSinceLast = static_cast<uint32_t>(now - lastRelayTime) / 1000u;
    Serial.println("Telegram wake ignored: a wake was already sent within the cooldown");
    return result;
  }

  IPAddress lanBroadcast;
  if (sendLanMagicPacket(9, &lanBroadcast)) {
    hasRelayedPacket = true;
    lastRelayTime = now;
    ++relayCount;
    result.code = WAKE_SENT;
    Serial.printf("Relayed Telegram wake to LAN broadcast %s:9\n",
                  lanBroadcast.toString().c_str());
  } else {
    // Same recovery as the Moonlight path: drop the socket, loop() recreates it.
    ++relayFailCount;
    result.code = WAKE_SEND_FAILED;
    Serial.println("Telegram wake NOT sent: LAN broadcast failed; reinitializing "
                   "broadcast socket");
    if (broadcastSocket >= 0) {
      close(broadcastSocket);
      broadcastSocket = -1;
    }
    udpRelayReady = false;
  }
  return result;
}

// Restarts only the Wi-Fi driver (not the chip). Clears a wedged driver state at a
// fraction of the cost and risk of a reboot; harmless if the router is simply off.
void restartWifiStack() {
  Serial.println("Wi-Fi outage: restarting the Wi-Fi stack (not the ESP32)");
  WiFi.mode(WIFI_OFF);
  vTaskDelay(pdMS_TO_TICKS(300));
  WiFi.mode(WIFI_STA);
  applyRadioSettings();
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  lastWiFiAttempt = millis();
  wifiBackoff.reset();
  wifiRetryDelayMs = wifiBackoff.nextDelayMs();
}

// Blocks until a relay socket has data or LOOP_IDLE_MS elapses. Replaces the original
// "poll every socket, delay(1)" spin (~1000 wake-ups per second) with an idle CPU.
void waitForRelayTraffic() {
  fd_set readSet;
  FD_ZERO(&readSet);
  int maxFd = -1;
  for (size_t i = 0; i < LISTENER_COUNT; ++i) {
    if (listenerSockets[i] >= 0) {
      FD_SET(listenerSockets[i], &readSet);
      if (listenerSockets[i] > maxFd) maxFd = listenerSockets[i];
    }
  }
  if (maxFd < 0) {
    vTaskDelay(pdMS_TO_TICKS(LOOP_IDLE_MS));
    return;
  }
  timeval tv;
  tv.tv_sec = 0;
  tv.tv_usec = LOOP_IDLE_MS * 1000;
  // The result is not needed: processListener() reads every socket non-blocking.
  select(maxFd + 1, &readSet, nullptr, nullptr, &tv);
}

// "Associated but dead" link detection and the gateway-ping bookkeeping.
void superviseLink(uint32_t now) {
  // Evidence of a working link: the last HTTP exchange, or the connect time.
  uint32_t ref = connectedSinceMs;
  uint32_t traffic = 0;
  if (tgServiceLastTraffic(&traffic) && static_cast<int32_t>(traffic - connectedSinceMs) > 0) {
    ref = traffic;
  }
  const uint32_t sinceTraffic = elapsedSinceMs(now, ref);

  if (gatewayPingOutstanding) {
    const GatewayPingResult r = pcMonitorGatewayResult(gatewayPingId);
    if (r == GW_PING_PENDING) return;
    gatewayPingOutstanding = false;
    if (gatewayPingIsLearning) {
      linkHealth.notePingable(r == GW_PING_ANSWERED);
      return;
    }
    if (r == GW_PING_INCONCLUSIVE) return;
    if (linkHealth.onGatewayResult(r == GW_PING_ANSWERED, now) == LINK_ACT_FORCE_RECONNECT) {
      ++linkForcedReconnects;
      Serial.println("Link check: Wi-Fi reports connected but the gateway stopped answering; "
                     "forcing a Wi-Fi reconnect");
      WiFi.reconnect();
    }
    return;
  }

  // Learn once per connection, while healthy, whether the router answers pings at all.
  if (!linkHealth.gatewayPingable() && gatewayLearnAttempts < 3 &&
      elapsedSinceMs(now, connectedSinceMs) >= GATEWAY_LEARN_DELAY_MS * (gatewayLearnAttempts + 1)) {
    ++gatewayLearnAttempts;
    gatewayPingIsLearning = true;
    gatewayPingOutstanding = true;
    gatewayPingId = pcMonitorRequestGatewayPing(static_cast<uint32_t>(WiFi.gatewayIP()));
    return;
  }

  if (linkHealth.decide(true, now, sinceTraffic) == LINK_ACT_CHECK_GATEWAY) {
    gatewayPingIsLearning = false;
    gatewayPingOutstanding = true;
    gatewayPingId = pcMonitorRequestGatewayPing(static_cast<uint32_t>(WiFi.gatewayIP()));
  }
}

// Once per second: watchdogs and adaptive radio settings. Cheap; never blocks.
void superviseHealth(bool connected) {
  const uint32_t now = millis();
  if (now - lastSupervisorMs < SUPERVISOR_INTERVAL_MS) return;
  lastSupervisorMs = now;
  loopStackFree = uxTaskGetStackHighWaterMark(nullptr);

  // Telegram task: genuine hang only (its every operation is bounded and feeds).
  if (softWatchdogExpired(tgServiceWatchdogArmed(), now, tgServiceLastProgressMs(),
                          TG_SOFT_WDT_MS)) {
    healthRestart(APP_RESTART_TG_HANG);
  }
  // Sustained lack of a contiguous block big enough for TLS.
  if (heapGuard.update(now, heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT))) {
    healthRestart(APP_RESTART_LOW_HEAP);
  }
  if (!connected) return;

  if (WIFI_TX_POWER_ADAPTIVE && now - lastTxEvalMs >= TX_POWER_EVAL_INTERVAL_MS) {
    lastTxEvalMs = now;
    const int rssi = WiFi.RSSI();
    const bool want = txPowerShouldBeReduced(txReduced, rssi, elapsedSinceMs(now, connectedSinceMs),
                                             TX_POLICY);
    if (want != txReduced) {
      WiFi.setTxPower(want ? WIFI_POWER_8_5dBm : defaultTxPower);
      txReduced = want;
      Serial.printf("Wi-Fi TX power %s (RSSI %d dBm)\n", want ? "reduced to 8.5 dBm" : "restored",
                    rssi);
    }
  }
  superviseLink(now);
}

}  // namespace

void setup() {
  healthInit();  // reset cause (RTC RAM, no flash writes)
  // Static clock: the precompiled core has no dynamic frequency scaling. 80 MHz is the
  // lowest clock Wi-Fi supports; on the ESP32-S3 the 80 MHz peripheral clock (UART baud)
  // is unchanged by this.
  setCpuFrequencyMhz(CPU_FREQ_MHZ);
  Serial.setRxBufferSize(512);  // room for a provisioning line while loop() sleeps
  Serial.begin(115200);
  delay(200);
  Serial.printf("Wake relay starting on %s rev %u, CPU %lu MHz, reset: %s (boot %lu since "
                "power-on)\n",
                ESP.getChipModel(), static_cast<unsigned>(ESP.getChipRevision()),
                static_cast<unsigned long>(getCpuFrequencyMhz()), healthResetSummary(),
                static_cast<unsigned long>(healthBootsSincePowerOn()));
  if (healthResetWasAbnormal()) {
    Serial.println("Previous reset was abnormal (see reason above). After a panic a core dump "
                   "is kept in the 'coredump' flash partition.");
  }

  pcMacConfigured = parseEthernetMac(PC_ETHERNET_MAC, pcEthernetMac);
  if (!pcMacConfigured) {
    Serial.println("ERROR: Set PC_ETHERNET_MAC to the PC's wired Ethernet MAC.");
  }

  wakeServiceInit();
  startWiFi();

  // Independent tasks: neither can block the Wake-on-LAN relay in loop().
  pcMonitorStart();  // LAN availability probe of Sunshine
  tgServiceStart();  // Telegram dashboard (idles until credentials are provisioned)

  // Hardware task watchdog. The core default is 5 s and also checks the core-0 idle
  // task. A TLS handshake (software ECDHE, no ECC accelerator on the S3) on core 0 is
  // pure computation that does not yield; at 80 MHz it must not come close to the
  // timeout, so give it 15 s -- still far below any real hang worth catching.
  esp_task_wdt_config_t wdt = {};
  wdt.timeout_ms = 15000;
  wdt.idle_core_mask = 1u << 0;  // same idle-task check as the core's sdkconfig
  wdt.trigger_panic = true;      // panic -> reset reason "task watchdog" + core dump
  esp_task_wdt_reconfigure(&wdt);
  // loopTask is fed by the Arduino core after every loop() pass. Every pass is bounded
  // (select <= 100 ms; a Wi-Fi stack restart < 1 s).
  enableLoopWDT();
}

void loop() {
  static bool wasConnected = false;
  maintainWiFi();
  serialProvisionPoll();  // TGSET/TGSTATUS/TGCLEAR from tools\provision_telegram.ps1

  // A Wake request from the Telegram task: executed here, on the relay's own socket.
  if (wakeServicePending()) {
    wakeServiceComplete(serviceTelegramWake());
  }

  if (wifiDisconnectEvents != reportedDisconnectEvents) {
    const uint32_t events = wifiDisconnectEvents;
    if (allowDiagnosticLine()) {
      Serial.printf("Wi-Fi disconnect event(s): total=%lu, last reason code=%u\n",
                    static_cast<unsigned long>(events),
                    static_cast<unsigned>(lastDisconnectReason));
    }
    reportedDisconnectEvents = events;
  }

  if (WiFi.status() == WL_CONNECTED) {
    if (!wasConnected) {
      Serial.printf("Wi-Fi %s; ESP32 STA MAC: %s; LAN IP: %s\n",
                    reportedDisconnectEvents > 0 || wifiDownSince > 0 ? "RECONNECTED"
                                                                      : "connected",
                    WiFi.macAddress().c_str(), WiFi.localIP().toString().c_str());
      wasConnected = true;
      wifiBackoff.reset();  // next outage starts again at the shortest retry interval
      wifiRetryDelayMs = wifiBackoff.nextDelayMs();
      connectedSinceMs = millis();
      wifiStackRestartsThisOutage = 0;
      healthSetWifiRebootTried(false);  // this outage is over
      linkHealth.onConnected();
      gatewayLearnAttempts = 0;
      gatewayPingOutstanding = false;
      applyDnsFallback();
      // Rebuild every socket on each (re)connect so listeners never depend on state
      // that survived the outage (the IP may also have changed).
      stopUdpRelay();
      forceUdpInit = true;
    }
    const uint32_t now = millis();
    if (!udpRelayReady && (forceUdpInit || now - lastUdpInitAttempt >= 5000)) {
      forceUdpInit = false;
      lastUdpInitAttempt = now;
      udpRelayReady = startUdpRelay();
      if (!udpRelayReady) {
        Serial.println("UDP listener initialization INCOMPLETE; retrying in 5 s "
                       "(open sockets keep working)");
      }
    }
  } else {
    if (wasConnected) {
      Serial.println("Wi-Fi connection lost");
      wasConnected = false;
      wifiDownSince = millis() | 1;  // never 0, so "was down" stays detectable
      wifiStackRestartsThisOutage = 0;
      restoreFullTxPower();
    }
    // Outage escalation (wifiDownSince is 0 until the first loss, i.e. measured from
    // boot). A switched-off router is normal: restart the Wi-Fi stack periodically, and
    // reboot at most once per outage -- never a reboot loop.
    switch (wifiOutageAction(millis() - wifiDownSince, wifiStackRestartsThisOutage,
                             healthWifiRebootTried(), WIFI_STACK_RESTART_EVERY_MS,
                             WIFI_REBOOT_AFTER_MS)) {
      case WIFI_ACT_REBOOT:
        healthSetWifiRebootTried(true);
        healthRestart(APP_RESTART_WIFI_OUTAGE);
        break;
      case WIFI_ACT_RESTART_STACK:
        ++wifiStackRestartsThisOutage;
        ++wifiStackRestartsTotal;
        restartWifiStack();
        break;
      case WIFI_ACT_NONE:
        break;
    }
  }

  superviseHealth(WiFi.status() == WL_CONNECTED);

  // Poll every open socket even if initialization is only partly complete, so one
  // port that fails to bind cannot silence the others.
  for (size_t i = 0; i < LISTENER_COUNT; ++i) {
    processListener(i);
  }

  if (millis() - lastStatusTime >= STATUS_INTERVAL_MS) {
    lastStatusTime = millis();
    printStatus();
  }
  waitForRelayTraffic();  // sleeps (select) instead of the former delay(1) spin
}
