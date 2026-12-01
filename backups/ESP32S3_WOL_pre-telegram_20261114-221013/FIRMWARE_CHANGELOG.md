# Firmware Changelog — 2026-11-14 audit

**Nothing was flashed.** The ESP32 still runs whatever was deployed on 2026-11-11. Changes below exist only in the workspace and need your explicit go-ahead to deploy.

Backup of the pre-change workspace: `d:\WIRELESS-PC\backups\ESP32S3_WOL_pre-audit_20261114-184720` (SHA-256 of originals: `ESP32S3_WOL.ino` `CB82AC88…6DFC`, `wol_protocol.h` `3A2851EE…175A`, `tests/protocol_test.cpp` `C1D8F74A…591C`). There is no Git repository; no deployed `.bin` existed on disk to preserve.

## Modified files

### `wol_protocol.h` (additions only; existing functions untouched)
- Added `WolVerdict`, `classifyWolDatagram()`, `wolVerdictName()`, `wolRelayAllowed()`.
- **Why:** distinguishable rejection reasons for logging, and a rollover-safe, testable cooldown.
- **Before/after:** acceptance rule unchanged (exactly 102 bytes, 6×0xFF, 16 identical MAC repeats, MAC == configured). Test asserts `classify` and `matchesMagicPacket` agree.
- **Compatibility:** no packet-format or port change; Moonlight unaffected.

### `ESP32S3_WOL.ino`
| Change | Before | After |
|---|---|---|
| Poll all open sockets (`loop`) | all 7 polled only if every listener+broadcast socket opened | each open socket polled; partial init failure no longer silences the rest |
| `stopUdpRelay()` + rebuild on every Wi-Fi (re)connect | sockets assumed to survive outage | all sockets closed and recreated on each reconnect; init logged as `UDP relay: n/7 listener sockets open` |
| `onWiFiEvent()` | no reason | records disconnect reason code/count (event task writes only `volatile`s; logging done in `loop`, rate-limited) |
| Wi-Fi outage restart | none | `ESP.restart()` after 10 min continuously disconnected (also if Wi-Fi never connects within 10 min of boot) |
| Verdict logging in `processListener` | "Ignored non-WoL" vs "REJECTED …MAC" | separate messages: invalid length (short/long), bad header, inconsistent repeats, wrong MAC (with MAC) |
| Counters / status line | rx, accepted, rejected, relayed | adds badlen, malformed, wrongmac, relayfail, wifidrops, last reason code, open listeners n/7 |
| Valid packet while offline | unconditional print | counted (`relayfail`), rate-limited log stating the cause |
| Broadcast failure | log only, reuse socket | counted, logged "NOT relayed", socket closed and recreated within 5 s |
| Cooldown check | inline expression | `wolRelayAllowed()` (same semantics) |

- **Unchanged on purpose:** port list, packet format, 5 s cooldown, subnet-directed broadcast to port 9, `setSleep(false)`, Wi-Fi retry logic (audit M2), credentials handling, no new ports, no authentication.
- **Compatibility:** same hardware/build settings (no new libraries; uses `WiFi.onEvent`, available in core 3.3.8). Serial output format changed (new/renamed lines); README log descriptions are updated.

### `tests/protocol_test.cpp`
Added (existing assertions kept): valid packet; every truncated length 0–101; one trailing byte (103 B); wrong MAC (+reported MAC); each of the 6 sync bytes corrupted; every byte 6–101 corrupted (inconsistent repeats); zeros/all-0xFF/ASCII payloads; null guards; classify/match agreement; verdict names distinct; cooldown boundaries; 7-packet burst → 1 relay; millis rollover.

### `README.md`
Log-line descriptions updated for the new messages (see below). Content on router/Moonlight unchanged.

### New reports
`INCIDENT_DIAGNOSTIC_REPORT.md`, `FIRMWARE_AUDIT_REPORT.md`, `FIRMWARE_CHANGELOG.md`, `RECOVERY_AND_VERIFICATION_GUIDE.md`.

## Tests run

| Test | Result |
|---|---|
| Host unit tests, new header + new tests, `g++ 16.1 -std=c++11 -Wall -Wextra` | **Passed**, 0 warnings |
| Original tests against original header (baseline) | Passed |
| Original tests against the *new* header (compatibility) | Passed |
| Syntax-only compile of the modified sketch with the real ESP32-S3 core 3.3.8 headers (Xtensa g++, `-fsyntax-only -Wall -Wextra`, `dio_opi` sdkconfig) | **Passed**, no errors/warnings in project files; negative control (injected undefined function) correctly failed |
| Full link/build + binary comparison | **NOT RUN** — `arduino-cli`/IDE build not available here; syntax check is not a build |
| Hardware tests of the **new** firmware (reconnect, reinit, outage restart, startup without Wi-Fi) | **NOT RUN** — not flashed |
| Black-box LAN tests of the **old, deployed** firmware | Passed (7/7 ports, 7 reject cases, cooldown) — see incident report |
| Wi-Fi disconnect/reconnect, listener reinit, broadcast failure, startup without Wi-Fi | **No automated test exists**: these need sockets/radio; cannot be unit-tested without a mock layer. Marked NOT RUN, not simulated |
| Static analysis (`cppcheck`, `clang-tidy`) | **NOT AVAILABLE** (not installed); `-Wall -Wextra` only |

## Remaining risks
- New control flow (reconnect rebuild, outage restart, event handler) is compile-checked but **never executed on hardware**. The outage restart could reboot a healthy board only if Wi-Fi is down ≥10 min, which is equivalent to a dead relay anyway.
- "Connected but dead" stall (audit H2) is not detected; a gateway liveness probe or scheduled restart is recommended but needs your decision.
- Wi-Fi retry interrupting a slow association (M2) and single-shot broadcast (L2) are unchanged.
- If you flash this build, expected first serial lines: `Wi-Fi connected…`, `Listening for Moonlight WoL on UDP …` ×7, `UDP relay: 7/7 listener sockets open, broadcast socket ok`.
