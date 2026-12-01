#ifndef ESP32S3_WOL_PC_MONITOR_H
#define ESP32S3_WOL_PC_MONITOR_H

// LAN-side monitor task: PC availability (Sunshine TCP probe) and, on request, a
// gateway ping used to detect an "associated but dead" Wi-Fi link.
//
// Its own FreeRTOS task, independent of Telegram, so a Telegram/Internet outage never
// stops LAN monitoring and a slow probe never delays the Wake-on-LAN relay. It sleeps
// on a task notification between probes (no polling loop) and is supervised by the
// hardware task watchdog.
//
// What is measured: whether Sunshine's HTTPS port (default 47984) accepts a TCP
// connection from the ESP32. That is NOT the same as "the PC is powered on" -- see
// RECOVERY_AND_RELIABILITY.md for the limitations.

#include <stdint.h>

#include "reliability.h"

struct PcSnapshot {
  PcStatus status;
  uint8_t consecutiveFailures;
  uint32_t lastProbeMs;     // millis() of the last completed probe (0 = none yet)
  uint32_t statusVersion;   // bumped on every externally visible status change
};

enum GatewayPingResult { GW_PING_PENDING = 0, GW_PING_ANSWERED, GW_PING_SILENT, GW_PING_INCONCLUSIVE };

void pcMonitorStart();
PcSnapshot pcMonitorSnapshot();

// Ask for an immediate check (up to 3 quick probes) and wait for it to finish.
// Returns false if it did not finish within timeoutMs. Never blocks the relay.
bool pcMonitorCheckNow(uint32_t timeoutMs);

// Probe every few seconds instead of every 20 s (used while a woken PC boots).
void pcMonitorSetFast(bool fast);

// Wake the monitor (e.g. Wi-Fi came back) so it re-evaluates immediately.
void pcMonitorNotify();

// Asynchronous gateway ping (3 echo requests). Returns a request id; poll the result.
uint32_t pcMonitorRequestGatewayPing(uint32_t gatewayIpNetworkOrder);
GatewayPingResult pcMonitorGatewayResult(uint32_t requestId);

uint32_t pcMonitorStackFreeBytes();

#endif
