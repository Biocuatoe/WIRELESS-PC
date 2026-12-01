# Firmware Audit Report — ESP32S3_WOL

Scope: `ESP32S3_WOL.ino`, `wol_protocol.h`, `tests/protocol_test.cpp`, `config.example.h` (+ non-secret fields of `config.h`). Audit is of the **original** source (backup `backups/ESP32S3_WOL_pre-audit_20261114-184720`). Marked **Proven** where read directly from code or reproduced by test, **Hypothesis** otherwise. Hardware/serial behaviour was not observed.

## 1. Architecture

- Single Arduino sketch; one task (`loopTask`), cooperative loop with `delay(1)`.
- `wol_protocol.h`: pure, host-testable logic (MAC parse, magic-packet build/match, subnet broadcast, Moonlight port list).
- `setup()`: Serial 115200, parse MAC, `startWiFi()` (STA, `setSleep(false)`, `setAutoReconnect(true)`).
- `loop()`: `maintainWiFi()` (retry every 15 s) → when connected and not `udpRelayReady`, `startUdpRelay()` every 5 s → poll the 7 non-blocking lwIP UDP sockets (`processListener`) → 60 s status line.
- `processListener()`: `recvfrom` into a 103-byte buffer (so oversize is detectable), validate, 5 s global cooldown, `sendLanMagicPacket()` to the **computed** subnet broadcast (from IP+mask, not hard-coded) port 9, rebuilding the packet from the configured MAC (it never forwards received bytes).
- Credentials live only in git-ignored `config.h`; not logged anywhere.

## 2. Findings

### Critical
None found.

### High

**H1 — One failed listener silences all listeners.** *Proven (code).*
`ESP32S3_WOL.ino`, `loop()`: `if (udpRelayReady) { for … processListener(i); }`. `udpRelayReady` is true only if *all* listeners and the broadcast socket opened (`startUdpRelay()` return value). If any single `bind`/`socket` fails (e.g. lwIP socket exhaustion, a transient failure), the six sockets that did open are never polled until all succeed; retries happen every 5 s but a persistent failure of one port disables the whole relay, with only a log line as a clue. *Fix:* poll every open socket regardless of `udpRelayReady`. **Applied.**

**H2 — No recovery from a silent Wi-Fi/stack stall.** *Hypothesis for cause; the symptom is documented.* README records the ESP32 "was once found offline (no ARP reply) until it was reset." `WiFi.status()==WL_CONNECTED` can remain true while the radio path is dead, and nothing in the original firmware (a) detected lack of reachability, (b) escalated a long outage, or (c) rebooted. Functions: `maintainWiFi()`, `loop()`. *Fix applied (partial):* reboot after 10 min continuous disconnect. *Not applied (needs your decision):* a liveness probe of the gateway (e.g. periodic TCP connect to `192.168.1.1:80`) and/or a scheduled daily restart; these would catch "connected but dead", which the outage timer cannot. This is the finding most consistent with an intermittent "nothing happens" that later heals.

### Medium

**M1 — Listeners were not rebuilt after a Wi-Fi reconnect.** *Hypothesis (not reproduced).* `udpRelayReady` was never cleared, so after an outage the original code assumed the lwIP sockets were still good. Sockets bound to `INADDR_ANY` normally survive netif down/up, so this is probably benign, but it was never verified and the IP could change on re-association. *Fix applied:* close and recreate all sockets on every `not connected → connected` transition (idempotent `stopUdpRelay()` + `startUdpRelay()`).

**M2 — Wi-Fi retry can interrupt a connection in progress.** *Hypothesis.* `maintainWiFi()` calls `WiFi.disconnect()` then `WiFi.begin()` every 15 s whenever `status != WL_CONNECTED`, while `setAutoReconnect(true)` is also active; a slow association/DHCP (>15 s, e.g. after an AP reboot) is cancelled and restarted. Not changed (insufficient evidence; changing Wi-Fi retry behaviour untested on hardware is riskier than leaving it).

**M3 — Disconnect cause was invisible.** *Proven.* Only "Wi-Fi connection lost" was printed; no reason code, no count. *Fix applied:* `onWiFiEvent()` records the 802.11 reason code and count (logged from `loop()`, not from the event task) and both appear in the 60 s status line.

**M4 — Failed broadcast kept using the same socket.** *Proven (code).* In `processListener()`, a `sendto` failure only logged (via `sendLanMagicPacket`) and counted nothing; the broadcast socket was reused indefinitely. *Fix applied:* count, log "NOT relayed", close the socket and let `loop()` recreate it.

### Low

**L1 — Rejections were not distinguishable.** *Proven.* Every non-matching datagram was "Ignored non-WoL" (length, header, repeat errors all alike); only well-formed wrong-MAC was named. *Applied:* `classifyWolDatagram()` + per-reason counters/logs.

**L2 — Single-shot broadcast to port 9 only, no repeat.** *Hypothesis.* One UDP broadcast may be lost on Wi-Fi→AP→wired forwarding (APs often send broadcasts at low rate / without ACK). Mitigation would be 2–3 sends 100–200 ms apart. Not applied: only the relay hop was shown reliable (5/5 sends this session), and the extra sends are a behaviour change; recommended if S5 wake proves flaky.

**L3 — Global rate limit, first-packet-wins.** *Proven/by design.* `RELAY_COOLDOWN_MS=5000` bounds broadcast rate to 0.2/s regardless of ports/sources (verified: 7-packet burst → 1 relay). Log lines are separately limited to 40 per 10 s. Good abuse resistance; note a legitimate wake within 5 s of a prior (possibly spurious) one is dropped.

**L4 — Polling with `delay(1)`.** *Proven.* 7 non-blocking `recvfrom` per ms; correct but wasteful. `select()` with timeout would remove it. Not changed (hardware-untestable here).

**L5 — Heap temporaries in logging.** `WiFi.localIP().toString()` allocates a `String` in `printStatus`, `loop`, `sendLanMagicPacket` logging paths. Occurs ≤1/min + per relay; no leak (temporaries freed) and heap is printed in the status line, so a leak would be visible. No change.

**L6 — Minor.** `inet_ntoa` uses a static buffer (single task → safe); `acceptedCount` counted before the Wi-Fi check (now a separate `relayfail` counter covers it); no explicit task-watchdog subscription for `loopTask` (a hang inside `loop()` is not self-detected; the Arduino core's idle-task watchdog does not cover it). Mentioned for completeness.

## 3. Checklist from the brief

| # | Topic | Result |
|---|---|---|
| 1–2 | Socket init/ports | All 7 opened (observed: 7/7 relays); failures logged with errno; H1 fixed |
| 3 | Buffer/truncation | 103-byte buffer; datagram >102 B is detectable and rejected; verified live (103 B → rejected) |
| 4–6 | Structure/MAC/bounds | Length, 6×0xFF, 16 identical repeats, MAC equal; no OOB access (fixed-size arrays, length checked before indexing); verified by unit + live tests |
| 7 | Broadcast | Computed from IP/mask, not `192.168.1.255` literal; unit-tested for /24 and /20 |
| 8–9 | Reconnect / listener recovery | Hypothesis M1/M2; defensive rebuild applied; **not exercised on hardware** |
| 10–11 | Memory/cleanup | No dynamic allocation except log `String`s; sockets closed on every failure path in `openListener`; `stopUdpRelay()` added |
| 12–13 | Watchdog/concurrency | Single task; Wi-Fi callback now only writes `volatile` values; no explicit WDT (L6) |
| 14 | Logging | Improved (distinct verdicts, listener count, disconnect reasons) |
| 15 | Rate limiting | Sound (L3) |
| 16 | Startup failure | MAC invalid → logged, listeners still open, everything rejected; Wi-Fi never up → now restarts at 10 min |
| 17–18 | Prolonged uptime / silent stop | millis rollover handled (unsigned subtraction, now unit-tested); silent-stall risk H2 remains partly open |

## 4. Security notes

- Moonlight's WoL packet is unauthenticated. Forwarding UDP 9/47009/47998–48010 from the Internet lets **anyone who knows the PC's MAC** trigger a wake. MAC is not secret (visible on LAN). Impact is limited to powering on the PC, bounded to ≤0.2 wakes/s.
- The relay cannot be turned into a general UDP relay: it never forwards received payload, only a locally-built packet for the single configured MAC, to the local subnet broadcast, port 9. Source IP is not filtered (the router rewrites it to `192.168.1.1`, per README), so filtering is not possible anyway.
- Do not forward 47990 (Sunshine UI) — not forwarded, not needed. Wi-Fi password is not logged.
- Keep forwarding to the ESP32 only; no ports beyond the 7 listed.
