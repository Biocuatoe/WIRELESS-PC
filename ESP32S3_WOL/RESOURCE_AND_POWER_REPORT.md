# Resource and power report

Everything in the **Measured** column comes from build tools on the PC. Everything about current, power and temperature is **expected from design, NOT measured**: no instrument was connected and the board was not flashed.

## 1. Build footprint (measured, PlatformIO, Arduino core 3.3.8)

| Build | Flash (of 1,310,720 B app slot) | Static RAM (data+bss) |
|---|---|---|
| Original relay sketch (2026-11-11 source) | 857,524 B (65.4 %) | 44,044 B |
| Telegram version (before this work) | 1,103,252 B (84.2 %) | 57,876 B |
| **This version** | **1,114,956 B (85.1 %)** | **58,028 B** (`.dram0.data` 22,297 + `.dram0.bss` 35,728) |

The extra 11.7 KB of flash and 152 B of RAM are the health module, gateway ping, and supervision. The image still leaves 195 KB free in the slot. Static RAM figures exclude the heap, task stacks (allocated at run time: loop 8 KB, Telegram 20 KB, monitor 4 KB) and TLS buffers. Run-time values are logged once a minute (§3).

## 2. Flash write strategy

| Write | When | Frequency |
|---|---|---|
| Telegram token + user id (NVS `tgwake`) | provisioning (`TGSET`) / `TGCLEAR` | when you run the tool |
| Dashboard message id (2 keys) | `/start`, or recreating a deleted dashboard (now at most once per 10 min) | human-paced |
| Wi-Fi configuration | **never** (new: `WiFi.persistent(false)`; previously the core's default NVS storage, with `begin()` called on every reconnect attempt) | 0 |
| Wi-Fi PHY calibration data | written by ESP-IDF when its stored calibration is missing or invalid (normally first boot) | rare; not under app control |
| Core dump (`coredump` partition) | only at the moment of a crash | per crash |
| Counters, timestamps, update offset, restart reasons | RAM / RTC RAM only | 0 |

NVS spreads writes across its 20 KB partition (wear levelling by design). At human-paced write rates, flash wear is not a lifetime factor. The flash chip model and its endurance rating are unknown (identifying it would need `esptool flash-id` on COM3), but no plausible NOR endurance figure matters at these rates.

## 3. RAM and heap strategy
- **Static buffers:** the 8 KB response, 1.4 KB request and 640 B text buffers and the parse result are static; nothing large lives on stacks or the heap per request.
- **Long-lived objects:** one long-lived TLS client with keep-alive, so the 16 KB mbedTLS buffers are allocated once per session, not once per request. Re-sessions happen only after errors.
- **No JSON library:** a bounded parser that never allocates.
- **Bounded responses:** oversize responses are rejected instead of buffered.
- **Short-lived allocations:** HTTP client objects are scoped to one call (small `String` members, freed at once). Each gateway-ping session is created and deleted, and only during suspected outages.
- **Monitoring** (status line `Health:`): `heap`, `min` (lowest ever), `largest` internal block, and the stack high-water mark for each task. If `largest` falls steadily while `heap` stays flat, that's fragmentation; if `min` keeps falling, that's a leak.
- **Guard:** if the largest block stays below 20 KB for 15 minutes, the device makes a controlled restart, recorded as `low memory guard`. The stack canary and light heap poisoning stay on.

## 4. CPU scheduling (analysis of the code, not a measurement)

| Source | Before | After |
|---|---|---|
| Relay loop | `recvfrom()` ×7 + `delay(1)`: ~1000 wake-ups/s | blocks in `select()`; ~10/s idle, immediate on traffic |
| PC monitor | 10 wake-ups/s (flag polling) + 1 probe / 20 s | ≤0.5/s (watchdog feed) + 1 probe / 20 s |
| Telegram task, waiting | 2–10 wake-ups/s (status polling) | sleeps on notifications; long poll 25 s instead of 10 s |
| CPU clock | 240 MHz fixed | 80 MHz fixed (`CPU_FREQ_MHZ`) |

The FreeRTOS 1 kHz tick interrupt remains: tickless idle is not compiled into the core. The idle tasks now get almost all the CPU time.

## 5. Power management

| Measure | Expected effect | Risk / trade-off |
|---|---|---|
| Wi-Fi modem-sleep (was off) | Largest single reduction: the receiver sleeps between beacons instead of listening continuously | Legacy Moonlight-over-Internet UDP relay degrades (measured 2026-11-11); `WIFI_MODEM_SLEEP 0` restores it |
| 80 MHz clock (was 240) | Lower idle current (the datasheet's modem-sleep current falls with CPU clock) | Slower TLS handshakes (rare) |
| Fewer wake-ups / longer polls | Fewer radio bursts and less CPU active time | Unprompted status changes ≤25 s late |
| TX power 8.5 dBm when strong and stable | Lower transmit current peaks: better brownout margin, less regulator heat during bursts | Asymmetric links: restores on weak signal or any drop |

I've deliberately not given numbers. They depend on the module, the regulator, and the router's beacon/DTIM settings. Measure with an inline USB power meter and log for 1 hour for each configuration: (a) this firmware; (b) `WIFI_MODEM_SLEEP 0`; (c) `CPU_FREQ_MHZ 240`. Record average mA at 5 V and the `die=` temperature.

## 6. Thermal considerations
Board heat ≈ regulator loss ((V<sub>in</sub> − 3.3 V) × I) + radio + CPU. Every measure above lowers I. A linear regulator's loss scales directly with current, so supply-side heat falls in proportion. Software can't fix three things: a board placed against the router or another heat source (the −13 dBm RSSI suggests it's very close), a closed enclosure without airflow, and a weak or long USB supply. The `die=` value in the status line is the on-die sensor (driver range 10–50 °C). Use it to compare runs, not as an absolute board temperature.

## 7. What is not measured
Average and peak current, board temperature, the effect of modem-sleep on this router, handshake time at 80 MHz, and heap trends over days. All of these come out of the physical plan in `RELIABILITY_VALIDATION.md`.
