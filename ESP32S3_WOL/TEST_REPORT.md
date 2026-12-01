# Test report — Telegram remote wake

Date: 2026-11-15. Everything below was actually executed on the owner's PC (Windows 10, no ESP32 attached or touched, COM3 not opened). **A successful compile is not hardware verification.**

## 0. Round 2 — long-term reliability / power work (latest)

**Build** (same command as §1): **SUCCESS**. Flash 1,114,956 B (85.1 % of the 1.25 MB slot); static RAM 58,028 B (`.dram0.data` 22,297 + `.dram0.bss` 35,728). `firmware.bin` SHA-256 `C3008D86…C66511`. New warnings in project code: **0** (the 2 pre-existing PlatformIO `setup()/loop()` warnings remain). The §1 figures below describe the previous build.

**Host tests** (g++ 16.1, `-std=c++11 -Wall -Wextra`, 0 warnings):
| Suite | Result |
|---|---|
| `tests/health_test.cpp` (new): Wi-Fi outage escalation incl. 24 h router-off simulation (exactly 1 reboot), TX-power policy and hysteresis, associated-but-dead link detection (6 scenarios), software watchdog incl. the feed/read race and rollover, heap guard incl. 24 h of short dips, restart-reason text length | 6/6 groups PASS |
| `tests/telegram_test.cpp` | 12/12 PASS |
| `tests/protocol_test.cpp` (original relay) | PASS |
| `tests/tools_selftest.ps1` | 29/29 PASS |

**Other checks:**
- **Flash-write call sites:** an audit of all project code found NVS writes only in `tg_store.cpp` (provisioning and dashboard ID). `WiFi.persistent(false)` removes the core's Wi-Fi-config writes.
- **Defects found in review and fixed before testing:**
  - *False-restart race:* the supervisor's software-watchdog check could see a feed time newer than its own clock reading, which would wrap around and trigger a false restart. Fixed and covered by a test.
  - *TWDT crash-loop risk at 80 MHz:* a long software TLS handshake on core 0 could approach the core's default 5 s task-watchdog timeout and trigger a crash loop. Fixed by setting a 15 s timeout.
  - *Dashboard recreation flood:* a misbehaving API could cause one dashboard recreation, and one NVS write, per message. Now rate-limited to once per 10 minutes.
  - *Invalid TX power restore:* a TX-power reading of 0 could later be "restored" as an invalid value. Now guarded.

**Not verified (hardware needed):**
- Current draw, temperature, and modem-sleep behaviour with this router.
- TLS handshake time at 80 MHz.
- Behaviour of `esp_task_wdt_reconfigure`, `esp_ping`, `esp_netif` DNS fallback and Wi-Fi stack restarts on the real chip.
- Stack and heap headroom.
- Any endurance run.

See `RELIABILITY_VALIDATION.md` §5.

## 1. Build

Command (compile verification only; installed PlatformIO, pioarduino platform 55.03.38-1 = Arduino-ESP32 core 3.3.8, same core as the Arduino IDE install, Xtensa GCC 14.2):

```powershell
$env:PLATFORMIO_NO_ANSI='true'
C:\Users\HLC\.platformio\penv\Scripts\pio.exe run -d d:\WIRELESS-PC\ESP32S3_WOL
```
Result: **SUCCESS** (full link, image created). Flash 1,103,252 B = 84.2 % of the 1,310,720 B app slot of the 4 MB default layout that the 2026-11-11 flash used; RAM 57,876 B (17.7 %). Original sketch for comparison: 857,524 B / 44,044 B. `firmware.bin` SHA-256 `BCF1BB95…4769D`. Warnings in project code: none, apart from two `-Wunused-function … setup()/loop()` warnings that PlatformIO also emits for the **original** sketch (verified by building the backup copy).
Note: `platformio.ini` is a stand-in board definition used only to compile and size-check; it is not a record of your hardware, and you flash with the Arduino IDE/esptool procedure.

## 2. Host unit tests (g++ 16.1, `-std=c++11 -Wall -Wextra`, 0 warnings)

```powershell
g++ -std=c++11 -Wall -Wextra -o telegram_test.exe tests\telegram_test.cpp ; .\telegram_test.exe
g++ -std=c++11 -Wall -Wextra -o protocol_test.exe tests\protocol_test.cpp ; .\protocol_test.exe
```
| Group | Covers | Result |
|---|---|---|
| json reader | valid/escaped/truncated strings, over-long keys, 15 malformed inputs, nesting bomb, integer limits | PASS |
| update parsing + authorization | realistic callback/message payloads; owner accepted; stranger, group chat, wrong chat id, bot sender, id 0/negative all rejected; `/start` forms; unsupported update types; >5 updates; truncated data can't equal a command; send/edit/getMe results; trailing garbage | PASS |
| poison-update id scan | unparseable body still yields max update_id; forged `"update_id"` inside text ignored | PASS |
| classification + retry policy | network vs HTTP vs API errors (400 not-modified / gone / other, 401, 403, 409, 429 + retry_after, 5xx, HTML pages, oversize); bounded delays | PASS |
| backoff | exact sequences (2…60 s, 15/30/60 s), reset, 100 000 jittered draws never leave bounds, no overflow | PASS |
| pc status tracker | 1–2 timeouts don't flip to OFFLINE; threshold; recovery; LAN-down → UNKNOWN | PASS |
| wake watch | accepted wake ≠ online; confirm; timeout; already-online; millis rollover | PASS |
| duplicate update handling | replay/old/gap ids; same body delivered 3× runs the wake once; flush marks | PASS |
| link phase transitions | boot, Wi-Fi drop/return, router reboot, stale session, invalid clock, no credentials; **all 160 (phase × input) combinations** satisfy the invariants | PASS |
| dashboard + request bodies | rendering for ONLINE/OFFLINE/UNKNOWN, no silent truncation, JSON bodies parse back to the exact text, escaping, int64 formatting | PASS |
| provisioning parser | token/id validation, malformed `TGSET` variants, invalid SET carries no data | PASS |
| magic packet / wake gate integration | packet for `00:E0:97:21:49:A4` built by the existing `buildMagicPacket()` is accepted by the existing relay classifier; broadcast for 192.168.1.8/24 is 192.168.1.255; same cooldown rule incl. rollover | PASS |
| original `protocol_test.cpp` (unchanged `wol_protocol.h`) | all prior relay tests | PASS |

## 3. PowerShell tools (offline self-test, `tests\tools_selftest.ps1`) — 29/29 PASS
Fake serial port + local mock Telegram server. Verified: scripts parse; token/id validation; exactly one well-formed `TGSET` is sent; **the token never appears in script output** (success, format error, flash error), serial boot noise is not echoed; silent device → clear message with bounded wait, nothing sent; id helper prints only numeric ids of private non-bot senders, no names or message text; HTTP 401 and a malformed token produce friendly messages without echoing the token or URL. Not tested: a real COM port, real Telegram.

## 4. Other verifications
| Check | Result |
|---|---|
| No token-shaped string anywhere in the tree (regex `[0-9]{8,10}:[A-Za-z0-9_-]{35}`, excluding `.pio`) | none found |
| Every log statement reviewed: no path to the token, request URL or Wi-Fi password | confirmed by search/read |
| New listening services (`WiFiServer`, `WebServer`, `AsyncUDP`, `listen`, OTA, mDNS) | none; the only inbound sockets remain the 7 existing relay UDP listeners |
| `CORE_DEBUG_LEVEL` guard (token could appear in core debug logs) | syntax-checked: levels 0 and 3 compile, 4 and 5 stop with the `#error` |
| Telegram's root CA present in the built image | `Go Daddy Root Certificate Authority - G2` found in `firmware.bin`; live chain read from api.telegram.org: leaf ← Go Daddy Secure CA G2 ← that root (TLS 1.2) |
| Sunshine ports (read-only) | `sunshine` listens on 47984/47989/47990/48010; TCP connect to 192.168.1.12:47984 succeeded **from the PC itself** |
| Socket budget | lwIP max sockets = 16; relay uses 8, Telegram TLS 1, probe 1 |

An incident to disclose: while inspecting `config.h` I ran a search that printed the Wi-Fi password into my tool output (it is also in plain text in the existing local `config.h`). It was not written anywhere else. Change the Wi-Fi password if you consider that conversation log exposed.

## 5. NOT performed (cannot be done without hardware or live accounts)
- Any run on the ESP32: TLS handshake, memory/stack headroom (`taskstackfree` in the status line), HTTPClient with the real server, SNTP, IPv6/AAAA behaviour, NVS read/write, serial provisioning with a real COM port.
- A real Telegram bot: no token exists yet, so no real `getUpdates`, button tap, rate limit or webhook behaviour was observed. Real payloads were modelled from the Bot API format.
- Reconnect/outage scenarios on the radio (Wi-Fi drop, router reboot, PPPoE change, Telegram outage) — logic only.
- Sunshine reachability *from the ESP32* (Windows Firewall scope), PC wake from a powered-off state via the Telegram path, BIOS/ErP wake settings.
- Static analysis (no cppcheck/clang-tidy available); fuzzing beyond the unit cases.

## 6. Physical test checklist (after you approve flashing)
1. Flash (README procedure, no erase). Read the serial log: `Wi-Fi connected`, 7× `Listening … UDP`, `PC monitor: probing 192.168.1.12:47984`, `Telegram: not provisioned`. **Moonlight Wake PC from a phone hotspot still relays** (regression check).
2. Provision (`provision_telegram.ps1`), `-Status` shows your id. Serial: `credentials loaded`, `session ready`. Note `taskstackfree` and `heap` in the 60 s status line (stack headroom ≥ ~4 KB wanted).
3. Home network: `/start` creates exactly one dashboard; REFRESH updates the same message; PC shows ONLINE with the PC on.
4. Unauthorized: from a second Telegram account message the bot and press a forwarded dashboard's buttons → no reply, serial shows `ignored update from non-authorized sender`, `denied` counter rises, nothing wakes.
5. Mobile data (Wi-Fi off on the phone), PC shut down: WAKE → "waiting for PC" → PC boots → "Wake OK … s after wake". Time it. Double tap → "already sent".
6. PC status accuracy: PC off (3 checks ≈ 40–60 s → OFFLINE), PC asleep, Sunshine stopped (OFFLINE while Windows is on), ESP32 Wi-Fi off (UNKNOWN).
7. Wi-Fi disconnect/restore: disable the AP for 1 min → dashboard shows "back after N min outage"; a Wake tapped during the outage is discarded afterwards.
8. Router reboot: ESP32 reconnects without intervention (also try > 10 min: expect the board's own reboot, then recovery).
9. WAN change / PPPoE reconnect: reconnect the WAN on the router; Telegram resumes within ~1 min with no action.
10. ESP32 power removal/restore: same dashboard message is reused ("restarted"); relay and Telegram both work.
11. Telegram outage: block `api.telegram.org` at the router (or unplug the WAN) for 5 min → serial shows backoff up to 60 s, relay still works, no reboot; unblock → resumes.
12. Delete the dashboard message in Telegram → it is recreated. Revoke the token in @BotFather → serial `401`, retries every 10 min; re-provision restores.
13. Leave it 24–48 h; check `failures`, `heap`, `sessions` in the status line for leaks or runaway counters.
