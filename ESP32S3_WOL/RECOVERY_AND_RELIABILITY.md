# Recovery and reliability

How the firmware behaves in each failure, **and how much of it has actually been proven.** "Host test" = unit-tested logic on this PC (`tests/telegram_test.cpp`). "Hardware" = needs the flashed ESP32 and is **not yet verified**. No claim of permanent 100 % uptime is made.

## Principles
- The ESP32 only makes **outbound** connections to Telegram. It does not depend on the home's public IP, DDNS, port forwarding or any inbound connection. (The old Moonlight UDP relay code and its forwarding rules are untouched. Since 2026-11-15 Wi-Fi modem-sleep is on by default, and Moonlight packets forwarded from the Internet were measured to be lost in that mode; set `WIFI_MODEM_SLEEP 0` if you still need that path. The Dynu files are left in place, unused.)
- Telegram runs in its own task on core 0; the UDP relay + magic packet stay in `loopTask` on core 1; PC probing is a third task. A stuck Telegram call cannot block the relay.
- Nothing about Telegram can reboot the board. Retries are always bounded.
- Every Telegram session starts from scratch: new DNS lookup, new TCP connection, new TLS handshake. After any error or Wi-Fi loss the old connection is closed, never reused.

## Phase machine (host-tested, exhaustively over all inputs)
`NO_CREDENTIALS → WAIT_WIFI → WAIT_TIME → START_SESSION → POLLING`
- Wi-Fi lost in *any* phase → `WAIT_WIFI`; on return the path is again `WAIT_TIME → START_SESSION` (fresh session).
- Clock not valid → `WAIT_TIME` (no TLS before time is set).
- `POLLING → START_SESSION` if no successful Telegram exchange for ≥ 120 s.
- No credentials → idle; the relay and the PC monitor keep running.

## Scenarios

| # | Event | Behaviour | Proven by |
|---|---|---|---|
| A | **Power restored** | Boot → config/credentials loaded from flash → Wi-Fi connect (retry 15/30/60 s, never blocks) → SNTP → `getMe` → backlog flush (stale taps discarded) → existing dashboard edited with note "restarted". The relay's 7 UDP listeners start as before. | Phase/flush logic: host test. Whole sequence: **hardware** |
| B | **Wi-Fi disconnect** | Disconnect event recorded; Telegram and the PC monitor are woken by the event. Reconnect attempts with backoff 15 → 30 → 60 s at full TX power (bounded; reset on success). UDP sockets are rebuilt on reconnect (existing). Telegram session dropped immediately and rebuilt after reconnect. Long outage: Wi-Fi **stack** restart every 10 min; at most **one** chip reboot per outage (at 60 min). Replaces the earlier unconditional reboot every 10 min. | Backoff, phases, 24 h outage simulation: host test. Radio behaviour: **hardware** |
| C | **Router reboot** | Same as B: the ESP32 waits, then reconnects when the AP returns, no manual action. A router that is off for hours causes stack restarts every 10 min and a single reboot at 60 min, never a reboot loop. | **hardware** |
| D | **WAN IP change / PPPoE reconnect** | Wi-Fi stays up but the old TLS connection is dead. The in-flight long poll fails by timeout (read timeout = poll length + 10 s = 35 s) → connection closed → backoff 2 → 60 s → new DNS + TLS (with a public DNS fallback if the router's DNS fails). No WAN address is stored or used anywhere. If the outage lasts ≥ 120 s the next session flushes queued taps instead of running them. | Classification/backoff/stale rule: host test. Real PPPoE event: **hardware** |
| E | **Telegram unreachable** | Network errors back off 2, 4, 8, 16, 32, 60, 60 … s (±20 % jitter). HTTP 429 honours `retry_after` (1–120 s). 401/403 (token revoked / bot blocked) retry only every 10 min. 409 every 30 s (and a set webhook is removed). 5xx and malformed replies back off. The PC monitor and magic-packet path are unaffected. | Policy: host test. Live behaviour: **hardware** |
| F | **TLS / time** | SNTP (`pool.ntp.org`, `time.google.com`, `time.cloudflare.com`) must give a date after 2023-11-14 before any TLS attempt; re-kicked every 30 s while invalid. The certificate chain **and** host name are always validated against the CA bundle in the Arduino core. Verification is never disabled. | Clock rule: host test. Root CA present in image: verified. Handshake: **hardware** |

## Dashboard error handling
- Edit with identical text ("message is not modified") → treated as success.
- Dashboard message deleted ("message to edit not found") → recreated automatically and the new id stored.
- 429 on edits → waits `retry_after`; edits are also spaced ≥ 2.5 s apart.
- A failing dashboard edit never blocks command handling.
- Oversized or unparseable update → its id is skipped so polling cannot wedge (poison-update protection; host-tested).

## PC status (what ONLINE really means)
The ESP32 opens a TCP connection to `192.168.1.12:47984` (Sunshine HTTPS) and closes it (no TLS handshake, no data), timeout 1.5 s, every 20 s (5 s while waiting for a woken PC). ONLINE on first success; OFFLINE after 3 consecutive failures (REFRESH runs a burst of 3); UNKNOWN if the ESP32 has no LAN or no socket for the probe. **Limitations:** Sunshine reachable ≠ powered on (and the reverse): a stopped/blocked Sunshine looks OFFLINE; a PC that is on but where the firewall blocks the ESP32 looks OFFLINE; Windows must run Sunshine before login for this to work after boot (whether Sunshine runs as a service on this PC at the boot screen has not been verified here).

## Certificate maintenance
No certificate is pinned. The firmware trusts the roots in the Arduino-ESP32 core's bundle (core 3.3.8 in this build). Today's chain is `api.telegram.org` ← Go Daddy Secure CA G2 ← **Go Daddy Root CA G2** (valid to 2038); that root is in the image. The leaf (expires 2026-12-13) is renewed by Telegram and needs no action. Action is only needed if Telegram moves to a root absent from the bundle: rebuild with a newer ESP32 core. Symptom: repeated `network error` with the TLS handshake failing while the Internet is otherwise fine.

## Added 2026-11-15 (see ENGINEERING_DESIGN.md / RELIABILITY_VALIDATION.md)
- "Wi-Fi connected but dead" (audit H2): no HTTP traffic for 3 min → gateway ping; silent twice → forced Wi-Fi reconnect (never a reboot).
- Watchdogs: hardware TWDT 15 s on the relay loop and monitor; 5-min software watchdog on the Telegram task; heap guard; reset reasons shown on the dashboard.

## Not covered
- Credentials in plain flash (see `IMPLEMENTATION_ASSESSMENT.md` §6).
- Telegram being blocked/throttled by an ISP: the board just keeps retrying.
