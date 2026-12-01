# Reliability validation

**Status:** the recovery logic is unit-tested on the host, including multi-hour simulations. **No hardware run has happened.** The endurance plan in §5 is what turns "designed" into "demonstrated".

## 1. Reconnection behaviour

| Event | Firmware response | Bound |
|---|---|---|
| Wi-Fi drop | full TX power, then retry at 15 → 30 → 60 s (auto-reconnect also active); Telegram and the PC monitor are notified at once | ≤ 60 s between attempts |
| Outage ≥ 10 min (router off) | Wi-Fi stack restart every 10 min (not the chip) | — |
| Outage ≥ 60 min | **one** reboot (`Wi-Fi outage recovery`); an RTC-RAM flag prevents a second one for the same outage; the flag is cleared when Wi-Fi returns | 1 reboot per outage |
| Wi-Fi back | sockets rebuilt, DNS fallback set, Telegram session rebuilt (new DNS + TCP + TLS), stale taps discarded if the gap was ≥ 120 s | immediate |
| Associated but passes no traffic | no HTTP traffic for 3 min → gateway ping; silent twice (~2 min apart, router proven pingable) → forced Wi-Fi reconnect | ~5–7 min |
| WAN/IP change, Telegram down | the TLS read times out (≤ 35 s); backoff 2 → 60 s; 429 honoured; 401/403 every 10 min; **no reboot** | ≤ 60 s between tries |
| Router DNS broken | lwIP falls back to `1.1.1.1` | per DNS query |
| Power loss | normal boot; credentials from NVS; dashboard note `restarted: power-on` | — |

## 2. Watchdog design

| Layer | Watches | Timeout | Why it can't fire during a normal outage |
|---|---|---|---|
| Interrupt WDT (core) | interrupts disabled too long | 300 ms | unrelated to the network |
| Task WDT (hardware), core-0 idle task | core 0 starved | 15 s (was 5 s) | a TLS handshake at 80 MHz is far below 15 s |
| Task WDT, `loopTask` | relay loop hang | 15 s | every loop pass ≤ ~1 s (select 100 ms; stack restart < 1 s) |
| Task WDT, `pcmon` | monitor hang | 15 s | feeds before each probe and each second of a ping |
| Software WDT, `tgsvc` | Telegram task hang | 5 min | every call is bounded (8 s connect, 10 s TLS, ≤ 35 s read) and feeds on return, success or failure |
| Heap guard | no ≥ 20 KB contiguous block | 15 min sustained | short dips during handshakes are ignored |
| Brownout detector (core) | supply dip | hardware | kept on; reported by name |

Every reset is classified at the next boot: the ESP-IDF reset reason, plus the app reason from RTC RAM. It is printed and shown once on the dashboard. A panic or watchdog reset also leaves a core dump in flash.

## 3. Recovery mechanisms that were deliberately *not* added
- **Periodic or scheduled reboot.** It hides leaks and hangs instead of exposing them.
- **Reboot on Telegram or Internet failure.** It can't fix an external outage.
- **Reboot on a long router outage beyond the first.** That would be a reboot loop.

## 4. Test results (host, actually executed)

`tests/health_test.cpp`: 6 groups, all pass.
- **Wi-Fi outage:** a 24-hour router-off simulation, evaluated every second through one reboot, gives exactly 1 reboot and a stack restart every ~10 min.
- **TX power:** policy thresholds, invalid readings, and no oscillation for a signal between the thresholds.
- **Link health:** healthy traffic means no pings; a router that never answers pings never causes a reconnect; a WAN outage with a reachable gateway never reconnects; a silent, previously pingable gateway forces a reconnect after 2 checks; traffic resets the counter.
- **Software watchdog:** the feed-after-read race no longer causes a false trip, and `millis()` rollover is handled.
- **Heap guard:** triggers only when sustained; 24 hours of 5-second dips every 10 minutes never trigger it.
- **Restart reasons:** the names fit the dashboard note.

The Telegram, protocol and tools suites still pass (see `TEST_REPORT.md`).

## 5. Endurance plan (requires flashing — your separate approval)

Equipment: the PC with a serial log (115200 baud, timestamped, to a file on D:), an inline USB power meter, and the phone with Telegram on mobile data. The serial log has everything needed. These are the `Status:`, `Telegram:` and `Health:` lines once a minute.

### Success criteria (all stages)
| Metric | Pass |
|---|---|
| Unplanned resets | 0 (`boots` stays 1; `reset="power-on"`) |
| `min` heap | stops falling after the first hour; no downward trend over days |
| `largest` block | stays ≥ 40 KB |
| Stack high-water marks | loop ≥ 1.5 KB, tg ≥ 4 KB, pcmon ≥ 1 KB free |
| Telegram | WAKE and REFRESH answered within 3 s for every scheduled tap; dashboard `Last update` never older than 10 min while the network is up |
| Recovery | dashboard current again ≤ 2 min after Wi-Fi/WAN returns; no manual action |
| Power / thermal | record average mA and `die=`; compare against `WIFI_MODEM_SLEEP 0` / `CPU_FREQ_MHZ 240` |

### Stages
1. **24 h:** baseline. Tap WAKE (PC already on) and REFRESH every few hours. Record stack, heap, current and `die=`.
2. **72 h:** add fault injection once each: AP off for 2 min; router reboot; WAN/PPPoE reconnect; block `api.telegram.org` at the router for 10 min; pull ESP32 power for 30 s. Expected log lines: `Wi-Fi connection lost` / `RECONNECTED`, a Telegram backoff `retry in N s` (≤ 60 s), `session ready`, and the dashboard note `back after N min outage` or `restarted: power-on`.
3. **7 days:** unattended, with a real wake from mobile data with the PC off, once a day. Add one router outage longer than 60 min. Expect exactly one `Wi-Fi outage recovery` reboot, then stack restarts every 10 min until the router returns.
4. **30 days:** unattended. Weekly glance at `min`, `largest`, `boots`, `failures` and `linkreconnects`.

### Failure patterns to watch for
| Pattern in the log | Likely cause | Action |
|---|---|---|
| `min`/`largest` falling day after day | leak / fragmentation | report the trend and core dumps; do not paper over it with reboots |
| `reset="brownout…"` | weak USB supply or cable; TX bursts | better supply; confirm TX power is `reduced` |
| `reset="task watchdog"` or `panic` | software defect | read the core dump (`esptool` + `espcoredump`) |
| `wifidrops` rising steadily with modem-sleep | router incompatible with power save | try `WIFI_MODEM_SLEEP 0`, compare |
| `linkreconnects` > 0 | associated-but-dead events (audit H2) | check that they line up with real outages |
| Telegram `network error` while the PC's Internet works | TLS / DNS / CA problem | check the DNS fallback; check the CA (RECOVERY_AND_RELIABILITY.md) |
| `taskstackfree` < 2 KB | stack too small | raise the task stack |

### What the tests establish and what they don't
A clean 30-day run shows the absence of fast leaks, correct recovery from the injected faults, and the resource and thermal operating point. It can't prove multi-year behaviour. Leaks slower than the measurement resolution, flash ageing, `millis()` rollover at 49.7 days (handled in code and unit-tested, but first seen in real life only on day 50), seasonal heat, router firmware updates, and Telegram API changes all remain open. The mitigations are the persistent diagnostics (reset reasons, core dumps, heap trend) and keeping the 60-second status log running on the PC.
