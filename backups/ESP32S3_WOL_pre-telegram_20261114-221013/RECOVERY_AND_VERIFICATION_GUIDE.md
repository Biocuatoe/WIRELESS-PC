# Recovery and Verification Guide — Remote Wake

Written for a non-specialist. Do the steps **in order** and stop at the first step whose result differs; the "If different" line says what to do.
Never type router passwords into chat, files or a terminal — only into the router's own login page.

**What is already proven (2026-11-14 18:45, from the PC):** the ESP32 is online at `192.168.1.8`, receives packets on all 7 ports, and its rebroadcast reaches the PC's network port. So the fault, if it still exists, is *before* the ESP32 (Moonlight address / Internet / router rules) or *after* it (the PC's power-on from shutdown). Waiting longer does not help: routers do not store wake packets.

**Menu names:** the FPT router's exact menu wording was not visible to me today; names below follow the router's "Virtual Server" wording in README.md and may differ slightly. Look for the closest match.

---

## STEP 1 — Test the whole outside path while the PC is still ON (needs a second device, no travel)

Why: if the PC is on, you can see whether the wake packet arrives without risking being locked out.

1. **Where:** on the PC (it is on). Tell Claude "ready". Claude's passive listener is already running until about 19:22 on 2026-11-14 (else Claude restarts it for 30 min).
2. **Where:** on the laptop (`t470s`) with **Wi-Fi turned off and a phone hotspot (mobile data) on** — it must NOT be on the home Wi-Fi.
3. **Click:** Moonlight → right-click the PC card → **Wake PC**. Wait 10 seconds.
4. **Inspect:** the log file `D:\Temp\EurekaUser\claude\ee74a97083571237\f094bb97-b564-4b80-b328-8840f44b997d\scratchpad\wake_listener.log` for a line like `RX len=102 from=192.168.1.8:… magicMAC=00:E0:97:21:49:A4`.
5. **Expected:** one such line within ~5 seconds of the click.
   - **If present →** Internet, router, ESP32 and broadcast are all fine. Skip to STEP 5 (the only thing left is the PC powering on from shutdown).
   - **If absent →** go to STEP 2.

## STEP 2 — Read the home's real public address (router)

1. **Where:** any device on the home network (the router login page was opened in the PC's browser: `http://192.168.1.1/cgi-bin/login.asp`). Sign in yourself with the router admin credentials.
2. **Click:** the router's status / WAN / Internet page (look for "WAN", "Internet", or "PPPoE").
3. **Inspect:** the **WAN IP address** and connection type. Write it down (call it *WAN-IP*).
4. **Expected:** it is a normal public address (does NOT start with `10.`, `192.168.`, `172.16–31.` or `100.64–100.127.`).
   - **If it starts with one of those →** the ISP puts you behind another NAT (CGNAT); port forwarding cannot work. Call FPT, ask for a public (non-CGNAT) IPv4, or use another design. Stop here.
5. **Compare with the Internet's view:** on your **phone connected to the home Wi-Fi** (turn mobile data off), open `https://api.ipify.org`. Do **not** use the PC for this: Cloudflare WARP on the PC hides the real address.
6. **Expected:** the phone shows exactly *WAN-IP*. If not → double NAT; stop and report both numbers to Claude.

## STEP 3 — Check Moonlight's address (Case 1)

1. **Where:** laptop, Moonlight → right-click the PC card → **View Details**.
2. **Inspect:** **Remote Address** (previously `42.119.39.84:47989`).
3. **Expected:** the IP part equals *WAN-IP* from Step 2.
   - **If different →** this is **Case 1: stale IP**. Do **not** edit Manual Address (it is your Tailscale path) and do not re-pair. Send Claude the two numbers; Claude will check Moonlight's source for how Remote Address is refreshed and give the one exact change. A router DDNS hostname is the lasting fix because the address will change again.
   - **If equal →** go to Step 4.

## STEP 4 — Check router forwarding (Case 2)

1. **Where:** router web UI (logged in) → "Virtual Server" / "Port forwarding".
2. **Inspect** all seven rows. Each must be: **Enabled**, protocol **UDP** (not TCP), external port = internal port, destination `192.168.1.8`:

   | Port | 9 | 47009 | 47998 | 47999 | 48000 | 48002 | 48010 |
   |---|---|---|---|---|---|---|---|

3. **Also inspect:** DHCP/"LAN host" reservation: `192.168.1.8` ↔ `E0:72:A1:D6:D2:40`.
4. **Expected:** all 7 present and enabled; reservation intact. Port **47990 must not** be forwarded.
   - **If a row is missing/disabled/wrong →** fix only that row, **save/apply**, and repeat Step 1.
   - **If the router rebooted or rules vanished after saving →** screenshot (hide any password) and send it to Claude.
   - **If all correct but Step 1 still fails →** the ESP32 may have been unreachable at that moment: from the PC run `ping 192.168.1.8`; replies mean it is up (then Claude should run the Step 1 listener again). No replies → press the ESP32 **RST** button once (do not hold BOOT), wait 20 s, ping again; report that it had hung (this is audit finding H2).

## STEP 5 — Test waking from real shutdown (Case 5) — only after Step 1 succeeded

1. **Where:** the PC. Click Start → Power → **Shut down** (not Restart, not Sleep). Wait until the fans stop and LEDs are off. Keep the ESP32 powered.
2. **Where:** laptop on hotspot: Moonlight → **Wake PC**.
3. **Expected:** within ~30 s the PC powers on by itself.
   - **If it wakes →** done; this is the only result that counts as success. Then check Tailscale (see Step 7).
   - **If it does not →** Case 5. Windows settings are already correct (checked today: Wake on Magic Packet, Shutdown Wake-On-Lan enabled; Fast Startup off). Next, physically at the PC:
     1. Press power button to start it. Restart and press **Del**/**F2** for BIOS. Find "Wake on LAN", "Power On By PCI-E/PCI/LAN" and enable it; find **ErP/EuP** (or "Deep Sleep") and set to **Disabled**. Save and exit. (Names vary by motherboard.)
     2. Shut down again and repeat Step 5. Change **one** setting at a time.
     3. If a wake still fails, check that the Ethernet port LEDs stay on while the PC is off (if they go dark, ErP is still on or the PSU/NIC isn't kept powered).

## STEP 6 — (Optional, needs your decision) deploy the improved firmware

The workspace firmware adds reconnect rebuild, outage restart and clearer logs (see `FIRMWARE_CHANGELOG.md`). It has **not** been flashed. Do this only at home, only if Steps 1–5 point to the ESP32 having hung, and only after you reply "flash it":
1. Close any serial monitor using COM3.
2. Hold **BOOT**, tap **RST**, release **BOOT**; Claude then flashes with esptool `--before no-reset` (README, "Flashing this board"), and opens the serial log to confirm `UDP relay: 7/7 listener sockets open`.
3. Expected: Wi-Fi connected, 7/7 listeners, ping `192.168.1.8` replies, Step 1 passes again.

## STEP 7 — Tailscale (needed to *stream* after waking; separate from waking)

Today `tailscale status` on the PC says it cannot reach the coordination server (offline) while Cloudflare WARP is running. After the PC boots remotely, the stream path may fail even though the wake worked. Test only after Step 5 succeeds: on the PC, right-click Tailscale tray icon → check it says **Connected**; if not, try turning **Cloudflare WARP off** and watch whether Tailscale connects. Report the result; do not change anything else.

---

## Quick case table

| Case | Evidence | Exact test | Success looks like | Minimal fix | Physical access? |
|---|---|---|---|---|---|
| 1 Stale public IP | Router WAN-IP ≠ Moonlight Remote Address | Steps 2–3 | equal values | refresh Remote Address / DDNS (Claude to confirm exact Moonlight action) | No |
| 2 Forwarding broken | Step 1 absent although Step 3 equal | Step 4 | 7 UDP rules enabled → `192.168.1.8` | fix rule, save | No (remote router access works) |
| 3 ESP32 not receiving | rules fine, `ping 192.168.1.8` fails or no log | Step 4 last bullet | ping replies | press RST; later flash improved firmware | Yes (RST/flash) |
| 4 ESP32 won't broadcast | listener logs nothing though ESP32 pings and rules fine | Step 1 with ESP32 serial log | `Relayed Moonlight WoL…` line | read serial, act on error | Yes |
| 5 Broadcast arrives, PC stays off | Step 1 passes, Step 5 fails | Step 5 | PC powers on | BIOS WoL on, ErP off | Yes |

Remember: **the system counts as fixed only when Step 5 succeeds from outside the home.**
