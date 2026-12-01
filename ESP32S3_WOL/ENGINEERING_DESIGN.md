# Engineering design — long-term unattended operation

Date: 2026-11-15. Scope: the ESP32-S3 Telegram wake controller in this folder. **Compiled and host-tested only. Not flashed; nothing here has run on the hardware yet.**

## 1. What is actually known (evidence, not assumptions)

| Item | Known | Source | Not known |
|---|---|---|---|
| SoC | ESP32-S3, ROM `esp32s3-20210327` | serial log 2026-11-11 | exact module, silicon revision (now printed at boot) |
| Board | USB-serial via CH343 (auto-reset cannot enter download mode) | README / earlier sessions | regulator type, enclosure, antenna |
| Flash | image built as 4 MB, DIO 80 MHz; default 4 MB partition table (nvs 20 KB, 2 × 1.25 MB app, spiffs, 64 KB coredump) | earlier Arduino build folder | chip vendor/model, real size (needs `esptool flash-id` = COM3, not allowed) |
| PSRAM | not used by this firmware (Arduino default "disabled") | build options | whether the module has any |
| Framework | Arduino-ESP32 core 3.3.8 on ESP-IDF 5.5.4, precompiled libraries | installed packages | — |
| Power management | `CONFIG_PM_ENABLE` **off**, no tickless idle, FreeRTOS tick 1 kHz | core sdkconfig | — |
| Watchdogs | TWDT on (5 s default, panic, checks core-0 idle task), interrupt WDT 300 ms, bootloader WDT | core sdkconfig | — |
| Safety nets in the core | brownout detector level 7, stack-overflow canary, light heap poisoning, ELF core dump to flash on panic | core sdkconfig | — |
| Radio conditions | RSSI **−13 dBm** (one sample, old firmware) | serial log 2026-11-11 | stability over time, router DTIM |
| Heap | ~212 KB free on the old firmware | serial log 2026-11-11 | value with TLS active (now logged) |

Consequences: dynamic frequency scaling and automatic light-sleep are **not available** without rebuilding ESP-IDF ("Arduino as a component"). That would be a large, risky toolchain change, so I rejected it. Every power measure below works within the precompiled core.

## 2. Architecture (final)

Three application tasks. Each has one job, sleeps when idle, and is supervised:

| Task | Core / prio | Job | Idle behaviour | Supervision |
|---|---|---|---|---|
| `loopTask` (Arduino) | 1 / 1 | Wi-Fi supervision + outage escalation, existing UDP relay, magic packet, serial provisioning, health supervisor (1 s) | `select()` on the relay sockets, ≤100 ms | hardware TWDT (15 s) |
| `tgsvc` | 0 / 1 | Telegram: SNTP, TLS, long poll (25 s), dashboard | blocked in the long poll or on a task notification | software watchdog (5 min), checked by loopTask |
| `pcmon` | any / 1 | Sunshine TCP probe every 20 s; gateway ping on request | task notification, ≤2 s | hardware TWDT |

**Considered and rejected: merging `pcmon` into the loop.** A non-blocking probe in the loop's `select()` would save one 4 KB stack. It would also complicate the hardware-verified relay loop, so the saving isn't worth the risk to proven code.

## 3. Decisions

Legend: ✅ implemented · ❌ rejected · ⏸ left as an option.

### CPU and scheduling
- ✅ **The relay loop spun every 1 ms; now it uses `select()`.** The original loop called `recvfrom()` on 7 sockets and then `delay(1)`, about 1000 wake-ups per second forever. Now it blocks in `select()` until a datagram arrives or 100 ms pass. Relay latency is unchanged, because a packet wakes it at once. A Telegram wake request waits at most 100 ms.
- ✅ **Event-driven waits in the other tasks.** `pcmon` previously polled a flag every 100 ms. `tgsvc` polled Wi-Fi state every 100–500 ms while waiting. Both now block on FreeRTOS task notifications. Wi-Fi events, new credentials and check requests wake them directly.
- ✅ **Static CPU clock of 80 MHz (`CPU_FREQ_MHZ`).** Without DFS the clock is fixed, so it should be the lowest one that does the job. 80 MHz is the lowest that Wi-Fi supports. On the S3 the 80 MHz peripheral clock is the same at 80 and 240 MHz, so UART and timers are unaffected. The workload is a few small HTTPS exchanges a minute. The trade-off is that a TLS handshake is roughly 3× slower than at 240 MHz. That's acceptable because sessions are kept alive and handshakes are rare. Fallback: set it to 160 if the hardware test shows slow handshakes.
- ✅ **Long poll raised from 10 s to 25 s.** Button taps arrive instantly either way. The longer poll means 2.5× fewer request/response radio bursts (about 3,500 a day instead of 8,600). An unprompted PC-status change can reach the dashboard up to 25 s later. While a wake is being watched, polls are 3 s.
- ❌ **Deep sleep and timer wake-up.** The controller must react to a Telegram tap within seconds, and a TLS reconnect after each wake would cost more energy than it saves.
- ❌ **Automatic light-sleep and DFS.** Not compiled into the core (see §1).

### Wireless
- ✅ **Wi-Fi modem-sleep back on (`WIFI_MODEM_SLEEP=1`).** An always-on radio is the largest continuous current draw on an idle ESP32. `setSleep(false)` was added on 2026-11-11 for one measured reason: *unsolicited* Moonlight UDP packets forwarded from the Internet were lost (1 of 7 arrived). Telegram replaced that path. Everything the device relies on now is either started by the ESP32 (Telegram, PC probe, magic packet) or a reply to it, and the access point buffers those during sleep. Trade-off: the legacy Internet→router→ESP32 Moonlight relay is expected to degrade again. Set `WIFI_MODEM_SLEEP 0` if that path is still needed. The hardware test must confirm Telegram and the probe under modem-sleep.
- ✅ **Adaptive transmit power.** With RSSI at −13 dBm, full 19.5 dBm transmit power only adds supply current peaks. Peaks are what stress a weak USB supply and brownout margin. TX power drops to 8.5 dBm only after the link has been strong (≥ −45 dBm) and stable for 10 minutes. It returns to full power below −60 dBm, on any disconnect, and for every reconnection attempt.
- ✅ **DNS fallback.** If the router's DNS stops answering, Telegram is unreachable even though the Internet works. lwIP's FALLBACK slot (DHCP never overwrites it) is set to `1.1.1.1` and is used only after the router's DNS fails. Set `DNS_FALLBACK_SERVER ""` to disable it.
- Kept: bounded Wi-Fi retry backoff (15→30→60 s), socket rebuild on reconnect, and a fresh DNS + TCP + TLS session after every interruption.

### Fault detection and recovery
- ✅ **Hardware task watchdog on `loopTask` and `pcmon`.** Each loop pass and each probe step is bounded, so a missed feed is a real hang.
- ✅ **TWDT timeout raised from 5 s to 15 s (`esp_task_wdt_reconfigure`).** The core's TWDT also checks the core-0 idle task. A software ECDHE handshake (the S3 has no ECC accelerator) by the Telegram task on core 0 doesn't yield. At 80 MHz it must not come near 5 s, or a normal reconnect would become a crash loop. 15 s still catches any real hang.
- ✅ **Software watchdog for the Telegram task.** Its operations block legitimately for tens of seconds, so it can't be fed every 15 s. Every operation has a bound (connect 8 s, TLS handshake 10 s, socket read ≤35 s), and the task feeds at every operation boundary. Only a feed older than **5 minutes** counts as a hang, so a network outage can never trip it. A timestamp race that would have caused false restarts was found in review and fixed, with a test.
- ✅ **Wi-Fi outage escalation instead of the unconditional 10-minute reboot.** A switched-off router is a normal outage, and rebooting every 10 minutes during it was churn. Now the Wi-Fi *stack* restarts every 10 minutes, which clears a wedged driver, and the chip reboots **at most once per outage**, at 60 minutes. An RTC-RAM flag survives that reboot and is cleared when Wi-Fi returns.
- ✅ **Detection of a link that is associated but passes no traffic (audit H2).** If no HTTP traffic has succeeded for 3 minutes, the gateway is pinged. If it answers, the problem is WAN or Telegram, so nothing happens and nothing reboots. If it is silent twice, about 2 minutes apart, Wi-Fi is forced to reconnect. The check is only trusted after the router has been seen answering pings at least once; some routers never answer ICMP.
- ✅ **Heap guard.** TLS needs about 16 KB of contiguous internal RAM. If the largest free block stays below 20 KB for 15 minutes, TLS can never work again, so the device makes a controlled restart and records why.
- ✅ **Reset-reason diagnostics with no flash writes.** `esp_reset_reason()` plus an RTC-RAM record of app-initiated restarts are printed at boot and shown once on the dashboard (e.g. `restarted: brownout (supply voltage dip)`). After a panic, the core's ELF core dump is in the `coredump` partition.
- ❌ **Periodic or scheduled reboots.** They hide defects instead of fixing them.
- Kept as-is: brownout detector on (never disabled; a brownout is reported as such), interrupt watchdog, stack canaries.

### Flash endurance
- ✅ **`WiFi.persistent(false)`.** The Arduino core stores the Wi-Fi configuration in NVS by default, and this firmware calls `WiFi.begin()` on every reconnect attempt (every 15–60 s during an outage). The configuration is compiled into the firmware, so RAM storage loses nothing and removes that write path.
- ✅ **Dashboard recreation rate-limited to once per 10 minutes**, and a redundant NVS write removed. A misbehaving API can no longer cause a write per message.
- Existing design kept: the update offset is not stored, counters and timestamps live only in RAM, and NVS writes happen only on provisioning and when the dashboard message ID changes (human-triggered events).

### Memory
- Kept: all large buffers static (8 KB response, request and text buffers, parse result), no JSON library, one long-lived TLS client, and HTTP objects scoped per call.
- ✅ **Monitoring:** free heap, minimum-ever free heap, largest internal free block, and the stack high-water mark of all three tasks, once a minute.
- ❌ **Moving TLS buffers to PSRAM or shrinking the mbedTLS buffers.** These are sdkconfig decisions in the precompiled core, and about 200 KB of heap is free anyway.

## 4. Thermal view
Board temperature comes from the regulator (input minus 3.3 V, times current), the radio, and the CPU, set against the enclosure and ambient temperature. The software measures above reduce average current (modem-sleep, 80 MHz, fewer wake-ups) and peak current (TX power). Less current also cuts regulator dissipation proportionally. None of this has been measured yet. The status line now logs the on-die temperature (`die=`) so before/after runs can be compared. That reading is a relative indicator, not a board temperature. Hardware matters too: ventilation, not mounting the board against the router (it is very close, given −13 dBm), and a USB supply with margin. Software can't fix a poor supply. A brownout now shows up as a named reset reason.

## 5. Residual uncertainty
Real current draw and temperature; modem-sleep behaviour with this particular router; handshake time at 80 MHz; heap behaviour over weeks with real TLS traffic; the Wi-Fi driver's behaviour across repeated stack restarts. All of these are covered by the measurement plan in `RELIABILITY_VALIDATION.md`, and the firmware now logs what that plan needs.
