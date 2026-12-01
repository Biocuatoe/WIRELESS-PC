# Incident Diagnostic Report — ESP32-S3 Remote Wake

Incident date: 2026-11-14. Investigation window: 18:40–18:55 (UTC+7).
Status of the system: **NOT YET VERIFIED end-to-end** (see §8).

## 1. Incident summary

Remote "Wake PC" from Moonlight, from outside the home network, reportedly does nothing while the PC is shut down and the ESP32 power LED is lit.

**Premise discrepancy found:** the session ran *on the target PC itself* (hostname `DESKTOP-QF465MB`, MAC `00-E0-97-21-49-A4`, IP `192.168.1.12`). That PC was **powered on** during the investigation (last boot 2026-11-14 12:46:29). So the PC could not be "fully shut down" at that time. Either the PC has since been started (by whom/what is unknown — Windows does not record the wake source for a cold boot from S5), or the brief describes an earlier moment. Because the PC is on, COM3 and the LAN were reachable, which made more tests possible than the brief assumed.

## 2. Confirmed configuration (observed this session)

| Item | Observed value | How |
|---|---|---|
| Target PC LAN IP / wired MAC | `192.168.1.12/24`, `00-E0-97-21-49-A4` (Realtek PCIe GbE) | `Get-NetAdapter`, `Get-NetIPAddress` |
| Default gateway | `192.168.1.1` (MAC `38-d5-7a-05-6f-00`) | `route print`, `arp -a` |
| ESP32 on LAN | `192.168.1.8`, MAC `E0:72:A1:D6:D2:40`; 3/3 ping replies, 2–6 ms | `ping`, `arp -a` |
| MAC configured in firmware source | `00:E0:97:21:49:A4`, Sunshine base port 47989 | `config.h` (credential lines not read) |
| PC NIC wake settings | Wake on Magic Packet = Enabled; Shutdown Wake-On-Lan = Enabled; device is in `powercfg /devicequery wake_armed`; Fast Startup (`HiberbootEnabled`) = 0 | `Get-NetAdapterAdvancedProperty`, `powercfg`, registry |
| Tailscale on PC | `100.88.105.25` present but **offline**: "Unable to connect to the Tailscale coordination server" | `tailscale status` |
| Cloudflare WARP | Interface **Up** on the PC; it steers general internet traffic (`0.0.0.0/5`, `128.0.0.0/3` … via `192.0.2.1`) | `route print` |
| Radmin VPN | Interface up; has a competing default route `0.0.0.0/0 via 26.0.0.1`, metric 9257 | `route print` |
| Router admin | `http://192.168.1.1/` answers and redirects to `/cgi-bin/login.asp` (login required) | unauthenticated GET |

## 3. Unverified assumptions (still unverified)

- Home public IPv4 now, and whether `42.119.39.84` is still it. **Not obtainable from this PC** (WARP rewrites egress: the default-route query returned `104.28.242.247`, a Cloudflare address; binding to the Ethernet IP returned nothing). Requires the router status page (login) or a device on the home Wi-Fi without WARP.
- Whether the router WAN address is private / `100.64.0.0/10` / double NAT (README records "no CGNAT" for 2026-11-11; not re-checked today).
- Whether the 7 Virtual Server rules still exist, are enabled, UDP, and point to `192.168.1.8`. Requires login.
- Whether the DHCP reservation `192.168.1.8 → E0:72:A1:D6:D2:40` is intact (the ESP32 *is* currently at that IP, which is consistent but not proof of the reservation).
- ZTE ZXHN H196A mode (bridge/AP vs router). Not queried. Indirect evidence in §5 says the PC and ESP32 share a broadcast domain.
- What Moonlight currently sends to (Remote Address, Moonlight version). Moonlight runs on the laptop (`t470s`), not accessible here. The packet format/ports came from the earlier source review recorded in README.md (commit `4113dd26…`); **not re-checked today**.
- ESP32 serial output / uptime: **not obtained.** COM3 exists, but opening it can reset the board (README), which would destroy evidence and could mask the fault. It was deliberately not opened.
- That the deployed binary equals the workspace source. No deployed binary or build artifact exists to compare; flash was not read.
- BIOS/UEFI WoL and ErP/EuP setting. Not readable from the OS.

## 4. Packet path and status of each hop

```
Moonlight (laptop, away)
   │ [A] Moonlight sends 102-byte magic packet to known Remote/Manual addr, UDP 9/47009/47998/47999/48000/48002/48010
   ▼
Internet / WAN
   │ [B] home public IP == address Moonlight uses?  
   ▼
FPT AC1000F  192.168.1.1  (Virtual Server, UDP, 7 ports → 192.168.1.8)
   │ [C] forwarding rules present + enabled?
   ▼
ESP32-S3  192.168.1.8   (Wi-Fi, 7 UDP listeners)
   │ [D] receives, validates, relays          ← VERIFIED LIVE (LAN-origin) 18:45
   ▼
Magic packet → subnet broadcast (192.168.1.255):9
   │ [E] reaches PC's Ethernet segment        ← VERIFIED LIVE 18:45
   ▼
PC Ethernet adapter (Realtek)
   │ [F] NIC armed in OS                       ← VERIFIED (settings); BIOS/ErP NOT verified
   ▼
PC powers on from S5                           ← NOT TESTED (PC is currently on)
```

| Hop | Status |
|---|---|
| A Moonlight sends correct packet | Unverified today (earlier source review + 2026-11-11 hotspot test per README) |
| B Public IP matches | **Unverified — leading suspect** |
| C Router forwarding | Unverified today (README: verified 2026-11-11) |
| D ESP32 receives/validates/relays | **Confirmed working** for LAN-origin packets on all 7 ports |
| E Broadcast reaches PC segment | **Confirmed** (see §5) |
| F/G NIC armed; S5 power-on | Windows side confirmed; actual wake from S5 untested; BIOS unknown |

## 5. Diagnostic evidence (all executed this session)

Run on the PC (`192.168.1.12`), packets sent from its Ethernet interface to the ESP32, rebroadcasts captured with a UDP socket bound to port 9 on the PC.

1. **ESP32 alive on LAN:** 3/3 ICMP replies from `192.168.1.8`; ARP entry `e0-72-a1-d6-d2-40` resolved via the PC's Ethernet port. ARP requests are broadcasts, so the broadcast from the wired PC reached the Wi-Fi ESP32 and the reply came back → they share a Layer-2 segment through the ZTE/FPT path. (This does not prove the ESP32→PC *broadcast* direction; test 2 does.)
2. **Relay end-to-end on LAN:** valid 102-byte packet for `00:E0:97:21:49:A4` to `192.168.1.8:47998` → a byte-identical 102-byte datagram arrived on UDP 9 from `192.168.1.8` **10 ms later**. This confirms the ESP32 → subnet broadcast → PC NIC path crosses the ZTE and Windows firewall, so ZTE broadcast isolation is not blocking it.
3. **All 7 listener ports** (9, 47009, 47998, 47999, 48000, 48002, 48010), one valid packet each, 5–6 s apart: **7/7 produced exactly one rebroadcast.**
4. **Reject paths** (deployed firmware): wrong MAC, 101-byte, 103-byte, bad sync byte, corrupted MAC repetition, ASCII garbage, empty datagram → **0 rebroadcasts each**; a valid control packet afterwards → 1.
5. **Rate limit:** 7 valid packets to 7 ports back-to-back → **1 rebroadcast** (5 s cooldown works).
6. Router `192.168.1.1` reachable from the PC (2/2 ping, HTTP login page). Its UI requires credentials; the login page was opened in the PC's default browser for you to sign in. No credentials were requested or entered.

These are black-box network tests of the **deployed** firmware, not serial-log observations and not unit tests.

## 6. Most likely root cause (ranked)

No test run so far fails; the failing hop is therefore upstream of the ESP32 or downstream at the PC's S5 wake. Ranking uses evidence plus priors and **is not a finding**:

| # | Hypothesis | Confidence | Basis |
|---|---|---|---|
| 1 | **Case 1/2 — public IP changed (stale Moonlight Remote Address) or router forwarding lost** (e.g. after a PPPoE reconnect/router reboot) | Low–Medium | FPT PPPoE addresses are normally dynamic; the stored address was `42.119.39.84`. Everything behind the router is now proven healthy, so WAN-side is the largest unverified region. No direct evidence. |
| 2 | Case 3 — ESP32 had silently hung/lost Wi-Fi at the time of the attempt and has since recovered (or was reset) | Low | README records it was once found offline until reset, and the firmware had no recovery for that (see audit H2). It is healthy now, but uptime is unknown. |
| 3 | Case 5 — packet arrives but S5 power-on fails (BIOS/ErP) | Low | Windows-side settings are correct; BIOS unverified; the S5 wake test was never completed (still "pending" in project notes). |
| 4 | Case 4 — ESP32 receives but cannot broadcast | **Ruled out for now** | Broadcast verified at 18:45 on all 7 ports. |

Overall diagnosis confidence: **Unknown** (narrowed to WAN side/Moonlight address or S5).

Observation outside the WoL path that will matter to the user's real goal (wake → stream): Tailscale on the PC is offline with a coordination-server error while Cloudflare WARP is active and Radmin VPN adds a default route. A WARP/Tailscale conflict is plausible but unproven; this was not changed.

## 7. What was actually tested vs not

Tested: items in §5; host unit tests and a syntax-only compile of the modified sketch (see FIRMWARE_CHANGELOG.md).

Not tested / blocked:
- Router configuration (login required; not attempted beyond opening the login page).
- Home public IP and CGNAT/double-NAT check (WARP masks egress on this PC).
- Real external UDP delivery (needs an outside device; a passive listener is armed, see §9).
- ESP32 serial log/uptime; Wi-Fi reconnect under real failure; reflash/binary comparison.
- ZTE mode and VLAN/isolation settings (only indirectly implied).
- Wake from S5 (PC is on); BIOS settings.
- Moonlight version/addresses.

## 8. Acceptance status

The required criterion (outside → ESP32 → broadcast → powered-off PC wakes) has **not** been performed. **NOT YET VERIFIED.**

## 9. Evidence that distinguishes the remaining hypotheses

| Observation | Meaning |
|---|---|
| Router WAN IP ≠ Moonlight Remote Address, or WAN IP is private/`100.64/10` | Case 1 / CGNAT |
| Rules missing/disabled/wrong dest | Case 2 |
| Wake PC from outside while the PC listener is armed: **no** UDP 9 broadcast from `192.168.1.8` | Case 1 or 2 (or Moonlight not sending) |
| Same test: broadcast **is** logged | Cases 1–4 all cleared; only S5/BIOS remains → Case 5 |
| ESP32 stops answering ping later | Case 3 (hang); capture serial then |

A passive listener (`wake_listener.ps1`, scratchpad) is running on the PC until ≈19:22 on 2026-11-14 and logs any UDP 9 datagram to `D:\Temp\EurekaUser\claude\ee74a97083571237\f094bb97-b564-4b80-b328-8840f44b997d\scratchpad\wake_listener.log`.
