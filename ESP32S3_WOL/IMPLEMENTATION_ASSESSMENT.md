# Implementation Assessment — Telegram remote wake

Status: **implemented and compiled; NOT flashed; NOT hardware-tested.** Date: 2026-11-15.
Rollback copy of every file as it was before this work: `d:\WIRELESS-PC\backups\ESP32S3_WOL_pre-telegram_20261114-221013` (everything except the local secret `config.h`, which was not modified).

## 1. Existing architecture (what I found)

| Item | Finding |
|---|---|
| Form | One Arduino sketch (`ESP32S3_WOL.ino`) + header-only pure logic (`wol_protocol.h`) + host test (`tests/protocol_test.cpp`). No PlatformIO file existed. |
| Build used for the 2026-11-11 flash | Arduino core 3.3.8, FQBN `esp32:esp32:esp32s3`, 4 MB flash, default partition table (app slot 0x140000 = 1.25 MB), found in an earlier session's build folder. |
| Tasks | One (`loopTask`): Wi-Fi supervision, 7 non-blocking UDP listeners (9, 47009, 47998, 47999, 48000, 48002, 48010), magic-packet rebroadcast to the computed subnet broadcast, 5 s cooldown, 60 s status line. |
| Wi-Fi | `WiFi.setSleep(false)`, auto-reconnect + manual retry every 15 s, socket rebuild on reconnect, restart after 10 min without Wi-Fi. |
| Secrets | Wi-Fi SSID/password and PC MAC in git-ignored `config.h` (there is no git repository at all; `.gitignore` exists). |
| Dynu/DDNS | Plan documents only (`PERMANENT_WAN_INDEPENDENCE_PLAN.md`, `DYNU_SUPPORT_INQUIRY.md`); no firmware code. Left untouched. |
| Verified facts re-checked now | Sunshine (process `sunshine`) listens on 47984, 47989, 47990, 48010 on the PC; a TCP connect to 192.168.1.12:47984 succeeds from the PC itself. `sunshine.conf` backup sets no custom `port`, so HTTPS = 47989 − 5 = **47984**. **Not** verified from the ESP32 (needs hardware). |

## 2. Reused unchanged

`wol_protocol.h` (not modified), `buildMagicPacket()`, `sendLanMagicPacket()` (broadcast socket, subnet-broadcast computation), the 5 s relay cooldown, all 7 Moonlight listeners and `processListener()`, Wi-Fi event/outage logic, status line, `tests/protocol_test.cpp` (still passes). The Telegram wake calls the **same** `sendLanMagicPacket()` and shares the **same** cooldown (`wolRelayAllowed()`); no second packet implementation exists.

## 3. Changes

Modified (additive, minimal): `ESP32S3_WOL.ino` (include block now `app_config.h`; Wi-Fi retry is 15→30→60 s backoff instead of fixed 15 s; `serviceTelegramWake()`; start of two tasks; serial-command poll; second status line), `.gitignore`, `config.example.h` (comment only).
New firmware modules: `app_config.h`, `tg_settings.h`, `tg_json.h`, `tg_protocol.h`, `tg_dashboard.h`, `tg_provision.h`, `reliability.h`, `wake_decision.h`, `wake_service.{h,cpp}`, `pc_monitor.{h,cpp}`, `tg_net.{h,cpp}`, `tg_store.{h,cpp}`, `tg_service.{h,cpp}`, `serial_provision.{h,cpp}`.
New tools/tests/build: `tools/get_telegram_user_id.ps1`, `tools/provision_telegram.ps1`, `tests/telegram_test.cpp`, `tests/tools_selftest.ps1`, `platformio.ini` (compile-verification only).
New docs: this file, `TELEGRAM_SETUP_GUIDE.md`, `RECOVERY_AND_RELIABILITY.md`, `TEST_REPORT.md`.

## 4. Architecture as built

```
loopTask  (core 1)  existing UDP relay + Wi-Fi supervision + serial TG* commands + executes wake requests
tgsvc     (core 0)  Telegram: SNTP -> TLS -> getMe -> backlog flush -> dashboard -> getUpdates long poll
pcmon     (unpinned) TCP connect to Sunshine 47984 every 20 s (5 s while watching a wake)
```
Telegram never touches the broadcast socket: it posts a request (`wake_service`) and `loopTask` performs it on its own socket. A TLS stall, DNS failure or Telegram outage therefore cannot delay the relay. No new listening port exists (verified by search); everything Telegram-related is an outbound HTTPS connection.

## 5. Design decisions worth reviewing

1. **Backlog is flushed, not replayed.** On every boot and after any Telegram gap ≥ 120 s, queued updates are read and discarded (counted). Reason: a Wake tap made while the ESP32 was unreachable would otherwise execute hours later. Consequence: the update *offset is deliberately not stored in flash* (it adds nothing once the backlog is flushed, and avoids flash writes). Replays inside a session are blocked by `UpdateDeduper` (strictly increasing update_id). Trade-off: a `/start` or tap sent while the ESP32 was down is lost; send it again.
2. **Allowlist of exactly one numeric user id**, and the update must come from a non-bot in that user's *private* chat (chat id == user id). Usernames are never used. Strangers get no reply at all.
3. **Heartbeat edits (every 5 min).** The ESP32 cannot mark itself offline. So the message is refreshed periodically and says so: "if *Last update* is older than 10 min treat the ESP32 as STALE". STALE is therefore something the reader sees from the timestamp, not a state the dead ESP32 can write. The first update after a restart/outage carries a note ("restarted", "back after N min outage").
4. **A wake is never reported as success by itself.** After the packet is sent the dashboard says "waiting for PC"; only a later successful Sunshine probe turns it into "Wake OK … s after wake", and a 5-minute timeout produces "PC did not come online".
5. **PC ONLINE = Sunshine's port accepts a TCP connection.** OFFLINE needs 3 consecutive failed probes (a burst of 3 on REFRESH). If the ESP32 has no LAN, or cannot create a probe socket, the result is UNKNOWN, never OFFLINE.
6. **TLS:** server certificate chain and host name always validated against the CA bundle already linked into the Arduino core (`setInsecure()` is never used). Time is synchronised (SNTP, 3 servers) before any TLS attempt. The built image contains the root of today's Telegram chain (Go Daddy Root CA G2) — checked in the binary.
7. **No JSON library:** a small bounded parser (`tg_json.h`) is unit-tested with realistic Telegram payloads, including oversized/unparseable updates that must not wedge polling (poison-update protection).

## 6. Risks and limitations

- **Never executed on hardware.** TLS handshake memory/stack use, HTTPClient behaviour with the real server, IPv6/AAAA resolution on the ESP32, Sunshine reachability *from the ESP32* (Windows Firewall scope) and every recovery scenario are unproven. The status line prints `taskstackfree` so stack headroom can be read during the first run.
- **Credentials sit in ordinary flash (NVS, plaintext).** Anyone with physical access to the board can read the token with esptool. Flash encryption / secure boot / eFuses were **not** enabled (by instruction). If the board is lost: revoke the token in @BotFather (`/revoke`) and provision a new one.
- Provisioning goes over USB serial. Opening the port may reboot the ESP32 (CH343 auto-reset). Never open COM3 casually.
- *(Superseded 2026-11-15, see `ENGINEERING_DESIGN.md`)*: the unconditional reboot after 10 min without Wi-Fi was replaced by Wi-Fi stack restarts + at most one reboot per outage; "connected but dead" (H2) is now detected by a gateway ping. Telegram/Internet loss alone never reboots the board.
- Sunshine availability ≠ PC power state (service stopped, firewall rule, PC asleep with the NIC awake…).
- `config.h` (existing, local) contains the Wi-Fi password in plain text and the PC MAC; unchanged.
- The CA bundle comes from the core version used to build. If Telegram ever moves to a root CA that bundle lacks, rebuild with a newer core. Leaf certificates (the current one expires 2026-12-13) rotate transparently.
- PlatformIO prints two harmless `-Wunused-function … setup()/loop()` warnings; the original sketch does too. The Arduino IDE preprocessor does not.
