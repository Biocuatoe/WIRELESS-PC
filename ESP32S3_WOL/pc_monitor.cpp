#include "pc_monitor.h"

#include "app_config.h"

#include <WiFi.h>
#include <errno.h>
#include <esp_task_wdt.h>
#include <fcntl.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <lwip/inet.h>
#include <lwip/sockets.h>
#include <ping/ping_sock.h>

#ifndef PC_STATUS_PORT
#define PC_STATUS_PORT (SUNSHINE_HTTP_PORT - 5)  // Sunshine HTTPS = base port - 5
#endif
static_assert(PC_STATUS_PORT > 0 && PC_STATUS_PORT <= 65535, "PC_STATUS_PORT out of range");

namespace {

enum ProbeResult { PROBE_REACHABLE, PROBE_UNREACHABLE, PROBE_INCONCLUSIVE };

// The task watchdog timeout is 15 s (set in setup(); 5 s core default before that).
// Every blocking step below is shorter than 5 s and the task feeds between steps.
constexpr uint32_t MAX_IDLE_WAIT_MS = 2000;

portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
TaskHandle_t taskHandle = nullptr;
PcStatusTracker tracker(PC_FAIL_THRESHOLD);
PcSnapshot snapshot = {PC_UNKNOWN, 0, 0, 0};
uint32_t checkRequestSeq = 0;
uint32_t checkDoneSeq = 0;
volatile bool fastMode = false;

uint32_t gwRequestSeq = 0;
uint32_t gwRequestIp = 0;
uint32_t gwDoneSeq = 0;
GatewayPingResult gwResult = GW_PING_PENDING;

SemaphoreHandle_t pingDone = nullptr;
volatile uint32_t pingReplies = 0;

void feedWatchdog() { esp_task_wdt_reset(); }

// One TCP connect attempt with a hard timeout. The connection is closed immediately:
// no TLS handshake, no payload, so Sunshine sees nothing but an accepted socket.
ProbeResult probeOnce(uint32_t ip, uint16_t port, uint32_t timeoutMs) {
  const int fd = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (fd < 0) {
    // Out of sockets etc.: says nothing about the PC, so it must not count as a failure.
    return PROBE_INCONCLUSIVE;
  }
  const int flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
    close(fd);
    return PROBE_INCONCLUSIVE;
  }

  sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  addr.sin_addr.s_addr = ip;  // already network byte order

  ProbeResult result = PROBE_UNREACHABLE;
  const int rc = lwip_connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
  if (rc == 0) {
    result = PROBE_REACHABLE;
  } else if (errno == EINPROGRESS) {
    fd_set writeSet;
    FD_ZERO(&writeSet);
    FD_SET(fd, &writeSet);
    timeval tv;
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = (timeoutMs % 1000) * 1000;
    const int ready = lwip_select(fd + 1, nullptr, &writeSet, nullptr, &tv);
    if (ready > 0) {
      int soError = 0;
      socklen_t len = sizeof(soError);
      if (lwip_getsockopt(fd, SOL_SOCKET, SO_ERROR, &soError, &len) == 0 && soError == 0) {
        result = PROBE_REACHABLE;
      }
      // soError != 0 (e.g. ECONNREFUSED, EHOSTUNREACH): the host answered "no" or is gone
    }
  }
  close(fd);
  return result;
}

void publish(bool changed) {
  portENTER_CRITICAL(&lock);
  snapshot.status = tracker.status();
  snapshot.consecutiveFailures = tracker.consecutiveFailures();
  snapshot.lastProbeMs = millis() | 1u;  // never 0
  if (changed) ++snapshot.statusVersion;
  portEXIT_CRITICAL(&lock);
}

// Runs `attempts` probes (stopping at the first success) and feeds the tracker.
void runCheck(uint32_t ip, unsigned attempts) {
  bool changed = false;
  for (unsigned i = 0; i < attempts; ++i) {
    feedWatchdog();
    if (WiFi.status() != WL_CONNECTED) {
      changed |= tracker.onLanUnavailable();
      break;
    }
    const ProbeResult r = probeOnce(ip, PC_STATUS_PORT, PC_PROBE_TIMEOUT_MS);
    if (r == PROBE_INCONCLUSIVE) {
      changed |= tracker.onLanUnavailable();
      break;
    }
    changed |= tracker.onProbe(r == PROBE_REACHABLE);
    if (r == PROBE_REACHABLE) break;
    if (i + 1 < attempts) vTaskDelay(pdMS_TO_TICKS(500));
  }
  publish(changed);
}

// ---- gateway ping (esp_ping from ESP-IDF's lwIP component) -------------------------

void onPingSuccess(esp_ping_handle_t, void*) { pingReplies = pingReplies + 1; }
void onPingTimeout(esp_ping_handle_t, void*) {}
void onPingEnd(esp_ping_handle_t, void*) {
  if (pingDone != nullptr) xSemaphoreGive(pingDone);
}

GatewayPingResult pingGateway(uint32_t ipNetworkOrder) {
  if (ipNetworkOrder == 0 || WiFi.status() != WL_CONNECTED) return GW_PING_INCONCLUSIVE;
  if (pingDone == nullptr) pingDone = xSemaphoreCreateBinary();
  if (pingDone == nullptr) return GW_PING_INCONCLUSIVE;
  xSemaphoreTake(pingDone, 0);  // clear a stale give

  esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
  cfg.target_addr.type = IPADDR_TYPE_V4;
  cfg.target_addr.u_addr.ip4.addr = ipNetworkOrder;
  cfg.count = 3;
  cfg.interval_ms = 500;
  cfg.timeout_ms = 1000;

  esp_ping_callbacks_t cbs = {};
  cbs.on_ping_success = onPingSuccess;
  cbs.on_ping_timeout = onPingTimeout;
  cbs.on_ping_end = onPingEnd;

  esp_ping_handle_t session = nullptr;
  pingReplies = 0;
  if (esp_ping_new_session(&cfg, &cbs, &session) != ESP_OK) return GW_PING_INCONCLUSIVE;
  esp_ping_start(session);
  bool finished = false;
  for (int i = 0; i < 6 && !finished; ++i) {  // <= 6 s, feeding the watchdog each second
    feedWatchdog();
    finished = xSemaphoreTake(pingDone, pdMS_TO_TICKS(1000)) == pdTRUE;
  }
  esp_ping_stop(session);
  esp_ping_delete_session(session);
  if (!finished) return GW_PING_INCONCLUSIVE;
  return pingReplies > 0 ? GW_PING_ANSWERED : GW_PING_SILENT;
}

void monitorTask(void*) {
  esp_task_wdt_add(nullptr);  // a hang here is a genuine fault: the TWDT will catch it
  IPAddress parsed;
  if (!parsed.fromString(PC_STATUS_IP)) {
    Serial.println("PC monitor: PC_STATUS_IP is invalid; status stays UNKNOWN");
  }
  const uint32_t ip = static_cast<uint32_t>(parsed);  // IPAddress stores network order
  Serial.printf("PC monitor: probing %s:%u every %lu s (OFFLINE after %u failures)\n",
                PC_STATUS_IP, static_cast<unsigned>(PC_STATUS_PORT),
                static_cast<unsigned long>(PC_PROBE_INTERVAL_MS / 1000),
                static_cast<unsigned>(PC_FAIL_THRESHOLD));

  uint32_t lastScheduled = millis() - PC_PROBE_INTERVAL_MS;  // probe soon after boot
  for (;;) {
    feedWatchdog();

    portENTER_CRITICAL(&lock);
    const bool forced = (checkRequestSeq != checkDoneSeq);
    const uint32_t forcedSeq = checkRequestSeq;
    const bool gwWanted = (gwRequestSeq != gwDoneSeq);
    const uint32_t gwSeq = gwRequestSeq;
    const uint32_t gwIp = gwRequestIp;
    portEXIT_CRITICAL(&lock);

    if (gwWanted) {
      const GatewayPingResult r = pingGateway(gwIp);
      portENTER_CRITICAL(&lock);
      gwResult = r;
      gwDoneSeq = gwSeq;
      portEXIT_CRITICAL(&lock);
      continue;
    }

    const uint32_t interval = fastMode ? PC_PROBE_FAST_INTERVAL_MS : PC_PROBE_INTERVAL_MS;
    const uint32_t now = millis();
    const uint32_t sinceLast = static_cast<uint32_t>(now - lastScheduled);
    if (ip != 0 && forced) {
      runCheck(ip, 3);
      lastScheduled = millis();
      portENTER_CRITICAL(&lock);
      checkDoneSeq = forcedSeq;
      portEXIT_CRITICAL(&lock);
      continue;
    }
    if (ip == 0 && forced) {  // nothing to probe; do not leave a requester waiting
      portENTER_CRITICAL(&lock);
      checkDoneSeq = forcedSeq;
      portEXIT_CRITICAL(&lock);
    }
    if (ip != 0 && sinceLast >= interval) {
      runCheck(ip, 1);
      lastScheduled = millis();
      continue;
    }
    // Sleep until the next probe is due or someone notifies us. No polling loop.
    uint32_t waitMs = (ip != 0 && sinceLast < interval) ? interval - sinceLast : MAX_IDLE_WAIT_MS;
    if (waitMs > MAX_IDLE_WAIT_MS) waitMs = MAX_IDLE_WAIT_MS;
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(waitMs));
  }
}

}  // namespace

void pcMonitorStart() {
  if (taskHandle != nullptr) return;
  // Priority 1 (same as loopTask); small stack: no TLS here. Peak use is reported in
  // the status line (stack high-water mark).
  xTaskCreate(monitorTask, "pcmon", 4096, nullptr, 1, &taskHandle);
}

PcSnapshot pcMonitorSnapshot() {
  portENTER_CRITICAL(&lock);
  const PcSnapshot copy = snapshot;
  portEXIT_CRITICAL(&lock);
  return copy;
}

void pcMonitorNotify() {
  if (taskHandle != nullptr) xTaskNotifyGive(taskHandle);
}

bool pcMonitorCheckNow(uint32_t timeoutMs) {
  portENTER_CRITICAL(&lock);
  const uint32_t id = ++checkRequestSeq;
  portEXIT_CRITICAL(&lock);
  pcMonitorNotify();
  const uint32_t start = millis();
  for (;;) {
    portENTER_CRITICAL(&lock);
    const bool done = (checkDoneSeq - id) < 0x80000000u;  // seq >= id, wrap-safe
    portEXIT_CRITICAL(&lock);
    if (done) return true;
    if (static_cast<uint32_t>(millis() - start) >= timeoutMs) return false;
    vTaskDelay(pdMS_TO_TICKS(25));
  }
}

void pcMonitorSetFast(bool fast) {
  if (fastMode == fast) return;
  fastMode = fast;
  pcMonitorNotify();
}

uint32_t pcMonitorRequestGatewayPing(uint32_t gatewayIpNetworkOrder) {
  portENTER_CRITICAL(&lock);
  gwRequestIp = gatewayIpNetworkOrder;
  const uint32_t id = ++gwRequestSeq;
  gwResult = GW_PING_PENDING;
  portEXIT_CRITICAL(&lock);
  pcMonitorNotify();
  return id;
}

GatewayPingResult pcMonitorGatewayResult(uint32_t requestId) {
  portENTER_CRITICAL(&lock);
  const GatewayPingResult r = (gwDoneSeq == requestId) ? gwResult : GW_PING_PENDING;
  portEXIT_CRITICAL(&lock);
  return r;
}

uint32_t pcMonitorStackFreeBytes() {
  return taskHandle != nullptr ? uxTaskGetStackHighWaterMark(taskHandle) : 0;
}
