# Moonlight ESP32-S3 Wake-on-LAN relay

This relay receives Moonlight Desktop's standard Wake PC UDP packets and rebroadcasts a valid packet to the configured PC Ethernet MAC on the ESP32's home Wi-Fi subnet. It does not replace or modify Moonlight, Sunshine, or Tailscale. The ESP32 itself is not a Tailscale node.

## Telegram remote control (new, 2026-11-15 — compiled, not yet flashed)

The preferred remote-wake path is now a Telegram bot dashboard instead of Moonlight's UDP packets crossing the router: the ESP32 makes only outbound HTTPS connections to Telegram, so a changing public IP no longer matters. The Moonlight relay code described below is unchanged (note: Internet-forwarded Moonlight packets need `WIFI_MODEM_SLEEP 0`, see below). Start with `TELEGRAM_SETUP_GUIDE.md`; design and limits are in `IMPLEMENTATION_ASSESSMENT.md`, long-term operation in `ENGINEERING_DESIGN.md`, `RESOURCE_AND_POWER_REPORT.md` and `RELIABILITY_VALIDATION.md`, failure behaviour in `RECOVERY_AND_RELIABILITY.md`, evidence in `TEST_REPORT.md`. Extra host tests: `tests\telegram_test.cpp`, `tests\health_test.cpp` (each: `g++ -std=c++11 <file> -o t.exe`) and `tests\tools_selftest.ps1`. Compile check: `pio run -d <this folder>` (compile verification only; flash as described under "Flashing this board").

## Moonlight protocol verified from official source

Checked the current `moonlight-stream/moonlight-qt` source at commit `4113dd26be0907f2edf1805c7b9fd23766e17161`:

- [`NvComputer::wake()`](https://github.com/moonlight-stream/moonlight-qt/blob/4113dd26be0907f2edf1805c7b9fd23766e17161/app/backend/nvcomputer.cpp#L218-L353) builds exactly 102 bytes: six `FF` bytes followed by the target MAC repeated 16 times. It sends this packet to static UDP ports 9 and 47009, and dynamic ports `base + {9, 10, 11, 13, 21}`. With the default Sunshine HTTP base port 47989, these are UDP 47998, 47999, 48000, 48002, and 48010.
- [`uniqueAddresses()`](https://github.com/moonlight-stream/moonlight-qt/blob/4113dd26be0907f2edf1805c7b9fd23766e17161/app/backend/nvcomputer.cpp#L487-L508) includes local, remote, IPv6, and manually configured addresses. Wake PC also sends to broadcast addresses on the laptop's local interfaces. A laptop away from home cannot use its own local broadcast to reach the home router; its Moonlight host entry must include the home public/DDNS address to send a packet there.
- Moonlight's WOL payload has **no authentication**. The relay accepts only the configured PC MAC, ignores malformed packets, and suppresses duplicate sends for five seconds. Exposing its UDP ports publicly still lets anyone who knows the MAC trigger a wake; use only the specified port forwards and keep the firmware updated.

## Configure and flash

1. In Arduino IDE 2.x install **esp32 by Espressif Systems**. No third-party Arduino libraries are required.
2. Verify the exact board/module marking and its manufacturer's USB/flash/PSRAM instructions. Select that variant, port, USB CDC/upload mode, flash, and PSRAM settings in Arduino IDE; do not infer them from “ESP32-S3” alone. The relay uses Serial Monitor at 115200 baud.
3. `config.h` is local and Git-ignored. Wi-Fi credentials have been entered there and are never logged. Fill `PC_ETHERNET_MAC` with the target PC's **wired Ethernet** Physical Address from `ipconfig /all`. If Sunshine uses a non-default HTTP port, change `SUNSHINE_HTTP_PORT` to match it.
4. Open `ESP32S3_WOL.ino`, compile for the board you verified, upload, and inspect Serial Monitor. It reports the ESP32 chip, Wi-Fi connection/IP, bound UDP ports, and accepted valid packet relays. It never logs the SSID or password.

## Router and Moonlight setup

1. Reserve a fixed DHCP address for the ESP32 in the router. This address is the UDP forwarding destination.
2. Add **UDP-only** forwarding rules from the router's Internet/WAN side to that ESP32 address, preserving the destination ports: **9, 47009, 47998, 47999, 48000, 48002, 48010** (for Sunshine HTTP port 47989). If Sunshine's base HTTP port is changed, replace the last five with `base + 9, +10, +11, +13, +21`. Do not forward Moonlight Test Network ports or expose the ESP32 web/serial interfaces.
3. If the home public IPv4 changes, configure a DDNS hostname on the router or another always-on device and keep its record current. In Moonlight, add the home's **public/DDNS address** as a manual address for the existing PC (HTTP base port 47989), while retaining the existing Tailscale address. Moonlight sends Wake PC to its known remote/manual addresses as well as local broadcasts; Tailscale's PC address alone is not the router's public address. Keep using the Tailscale address/path for Sunshine streaming.
4. Check for CGNAT: compare the router's WAN/Internet IPv4 shown in its status page with the public IPv4 seen from home. A WAN address in `100.64.0.0/10` or a private range (`10/8`, `172.16/12`, `192.168/16`), or a WAN/public mismatch, indicates CGNAT or another upstream NAT. Ordinary port forwarding will not cross CGNAT/double NAT. Ask the ISP for a public IPv4 or use a separately reachable VPN/subnet-router design. The router and ISP status were not accessible from this workspace, so CGNAT cannot be determined here.

## Diagnostics and verified results (2026-11-11)

Serial output (115200 baud) logs every datagram the relay receives:

- `Relayed Moonlight WoL from <ip>:<port> (UDP n) ...` — valid packet, relayed to the LAN.
- `Valid WoL ... relay already sent within cooldown` — duplicate within 5 s (Moonlight sends several).
- `REJECTED from ...: wrong destination MAC, target xx:...` — well-formed WoL for a different MAC (Moonlight has a stale MAC).
- `REJECTED from ...: invalid length (too short|too long)` / `bad synchronization header` / `inconsistent MAC repetitions` — not a valid magic packet (scanner/other traffic).
- `Valid WoL ... NOT relayed: ...` — valid packet but Wi-Fi/broadcast socket unavailable or the broadcast `sendto` failed.
- `Wi-Fi disconnect event(s): total=N, last reason code=R` — 802.11 reason code of the latest drop; `Wi-Fi RECONNECTED` follows when it returns, and all UDP sockets are rebuilt (`UDP relay: n/7 listener sockets open`).
- `Wi-Fi down for 10 minutes; restarting the ESP32` — last-resort recovery.
- `Status: uptime=... wifi=... listeners=n/7 rx= accepted= rejected= (badlen= malformed= wrongmac=) relayed= relayfail= wifidrops= lastreason= heap=` every 60 s.

(Log lines above describe the 2026-11-14 source; the board runs them only after it is re-flashed. The firmware deployed on 2026-11-11 prints the older `REJECTED magic packet` / `Ignored non-WoL datagram` lines.)

Packets forwarded from the Internet show the router's LAN address (`192.168.1.1`) as their source, because the FPT AC1000F rewrites the source on Virtual Server traffic.

Findings from the end-to-end diagnosis:

- **Wi-Fi modem sleep dropped router-forwarded packets.** With the default power save on, only 1 of 7 ports reached the ESP32 through the router's NAT, although direct LAN packets always arrived. Since `WiFi.setSleep(false)` was added, all 7 arrive. *(2026-11-15: modem sleep is ON again by default because the Telegram path no longer needs unsolicited inbound packets; `#define WIFI_MODEM_SLEEP 0` in `config.h` restores this relay behaviour. See `ENGINEERING_DESIGN.md`.)*
- The ESP32 was once found offline (no ARP reply) until it was reset. The 60 s status line exists so a recurrence can be seen in the log.
- Router: WAN is PPPoE with a public IPv4 identical to the address seen from the Internet, so there is no CGNAT. Virtual Server rules for all 7 UDP ports point to `192.168.1.8`, and both DHCP reservations are present.
- Moonlight's stored MAC is the Ethernet MAC (no rejections in the log). Wake PC from a mobile hotspot reached the ESP32 and was relayed; some ports (e.g. UDP 9) may be dropped by the mobile network, and that is harmless.

### Flashing this board

The CH343 auto-reset circuit resets the chip but cannot enter download mode. To flash, hold **BOOT**, tap **RST**, release **BOOT**, then upload with esptool `--before no-reset` (Arduino IDE's normal upload resets the chip out of download mode). Opening COM3 from a serial monitor may reset the board.

## Tests

Run the host-side packet/port tests:

```powershell
g++ -std=c++11 .\tests\protocol_test.cpp -o .\protocol_test.exe
.\protocol_test.exe
```

The test checks the exact 102-byte format, rejection of wrong MACs/lengths, subnet broadcast calculation, and Moonlight's default and custom port mapping.
