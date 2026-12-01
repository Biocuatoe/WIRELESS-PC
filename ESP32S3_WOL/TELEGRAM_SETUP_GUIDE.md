# Telegram setup guide (beginner-friendly)

Written for the owner of the PC. It matches what is actually implemented. **Nothing here can work until the new firmware has been flashed to the ESP32, which needs your separate approval** (see Part 6). Do Parts 1–2 now; they need no ESP32.

> **Golden rule:** the bot token is a password. Anyone who has it can control your bot. Never paste it into a chat with an AI, an email, a screenshot, a GitHub issue or a text file. The tools below ask for it in a *hidden* prompt and never print it.

## Part 1 — Create the bot

1. Open Telegram (phone or desktop) and search for **@BotFather**. Pick the one with the blue verified tick.
2. Send `/newbot`.
3. It asks for a **display name** (anything, e.g. `Home PC`) and then a **username** that must end in `bot` (e.g. `my_home_pc_1234_bot`). Pick something hard to guess.
4. BotFather replies with a long line like `123456789:AAH…` — that is the **token**. Keep that chat open; do not copy it anywhere yet.
5. Optional hardening in BotFather: `/setjoingroups` → *Disable* (nobody can add the bot to groups); `/setprivacy` is irrelevant.

## Part 2 — Find your numeric Telegram user id

The ESP32 obeys one **numeric** id (not a username — usernames can change or be taken).

1. In Telegram, open your new bot, press **Start** and send it the word `hi` from **your own account**.
2. On the PC open PowerShell in `d:\WIRELESS-PC\ESP32S3_WOL` and run:
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\tools\get_telegram_user_id.ps1
   ```
3. Paste the token when asked (nothing appears while you paste — that is normal) and press Enter.
4. It prints only lines like `Telegram user id: 1234567890`. Write that number down (it is not secret).
   - If it lists several ids, someone else wrote to your bot; use only **your own** id.
   - "No messages found": send `hi` again and rerun.
   - "conflict (409)": another program is polling this bot (for example an already-provisioned ESP32). Stop it, or run `provision_telegram.ps1 -Clear` first.
5. You can delete `get_telegram_user_id.ps1` afterwards; the firmware does not need it.

## Part 3 — Put the token and id into the ESP32

Requires the new firmware to be running on the ESP32, connected by USB.

1. Close the Arduino IDE Serial Monitor (the port must be free).
2. Run:
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\tools\provision_telegram.ps1 -Port COM3
   ```
3. Paste the token (hidden), then type your numeric user id. The script first asks Telegram to confirm the token (it shows the bot's public username), then sends it to the ESP32 over the USB cable.
4. Opening the port may reboot the ESP32; the script waits up to 30 s for it. Expected ending: `Stored. The ESP32 will now connect to Telegram by itself.`

**Where it is stored:** inside the ESP32's flash (NVS, namespace `tgwake`). Not in any file on the PC, not in source code, not in Git.
**Other useful commands:** `-Status` (is something stored? shows your id, never the token) and `-Clear` (erases token + id; the local Wake relay keeps running).
**Replace / revoke the token:** in @BotFather send `/revoke` (or `/token`) and choose your bot → it issues a new token and the old one stops working at once. Then run `provision_telegram.ps1` again with the new token. If the ESP32 is lost or sold: `/revoke` is all you need to do.

**Residual risk (honest version):** anyone holding the ESP32 can read its flash and recover the token. Flash encryption/secure boot are *not* enabled. The damage is limited to someone controlling this bot, and `/revoke` ends it.

## Part 4 — Use the dashboard

1. In Telegram open your bot and send `/start`. The ESP32 replies with **one dashboard message**:
   ```
   HOME PC CONTROL

   PC: 🟢 ONLINE (Sunshine reachable)
   🟢 ESP32: ONLINE

   Last update: 21:35:20
   Last command: none yet
   ```
   with two buttons: **⚡ WAKE PC** and **🔄 REFRESH STATUS**. (Sending `/start` again makes a fresh dashboard at the bottom and deletes the old one. If you delete the dashboard yourself, the ESP32 recreates it.)
2. **WAKE PC** sends the magic packet to the PC. You get a small pop-up ("Wake packet sent"), and *Last command* says `Wake packet sent HH:MM:SS - waiting for PC`. It changes to `Wake OK: PC online at … (N s after wake)` only when the PC's Sunshine service actually answers; after 5 minutes without that it says `PC did not come online`. A second tap within 5 s is ignored ("already sent N s ago").
3. **REFRESH STATUS** makes the ESP32 check the PC right now (about 2–6 s) and updates the same message.

**What the words mean**

| Shown | Meaning |
|---|---|
| PC: ONLINE | Sunshine on the PC (port 47984) accepted a connection from the ESP32 just now. |
| PC: OFFLINE | 3 checks in a row failed. Most often the PC is off or asleep — but it can also mean Windows is on while Sunshine is stopped or blocked. |
| PC: UNKNOWN | The ESP32 cannot tell (it has just started, or its own Wi-Fi/LAN is down). |
| ESP32: ONLINE (note) | The ESP32 wrote this message itself. Notes: `restarted`, `back after N min outage`. |
| **STALE** | The ESP32 cannot write "offline" when it is dead. Instead the message says it refreshes every 5 min: **if *Last update* is older than 10 minutes, treat the ESP32 as STALE/offline** and check power/Wi-Fi. |

Commands you tapped while the ESP32 was offline/restarting are **discarded**, never run later; the dashboard says how many (`N command(s) tapped while offline were discarded`). Tap again.

## Part 5 — Troubleshooting

| Symptom | What to check |
|---|---|
| Bot does not answer `/start` | Serial log (115200 baud): `Telegram: not provisioned` → run Part 3. `rejected the bot token (401)` → token wrong/revoked, re-provision. `phase=wait-wifi` / `wait-time` → no Wi-Fi or clock yet. `ignored update from non-authorized sender (user id N)` → the id you stored is not your account's id; compare N with Part 2. Answer only appears for the exact id provisioned. |
| `Telegram: another program is polling this bot (HTTP 409)` | Stop other users of the token (the id helper, a test script). The ESP32 retries every 30 s. If a webhook was set, the ESP32 asks Telegram to remove it. |
| Dashboard says Last update is old | ESP32 off, Wi-Fi/router down, or Telegram unreachable from your network. Look at the ESP32's 60 s status line: `Telegram: phase=… failures=…`. |
| PC shows UNKNOWN for long | ESP32 LAN down, or the status IP/port does not match (default 192.168.1.12:47984; see `config.example.h`). |
| PC shows OFFLINE while Windows is on | Sunshine not running/blocked from the ESP32's address by Windows Firewall. The Wake button still works regardless. |
| Wake sent but the PC does not boot | The ESP32 did its part (serial log `Relayed Telegram wake to LAN broadcast …:9`). Check BIOS "Wake on LAN / PCIe wake", Windows NIC "Wake on Magic Packet", ErP/deep-sleep power settings (still unverified in this project). |
| Wi-Fi does not reconnect | Serial log `Wi-Fi disconnect event(s) … reason`. Retries come every 15 → 30 → 60 s; every 10 min of outage the Wi-Fi stack is restarted, and once (at 60 min) the board reboots itself. |
| Dashboard note says `restarted: brownout …` | The USB supply dipped. Use a better 5 V supply/shorter cable. Other reasons (`task watchdog`, `panic`) point to a software fault: keep the serial log. |
| `Telegram … network error (HTTP -1)` repeating | Internet/DNS/TLS problem. It backs off to 60 s and keeps trying; the Moonlight relay is unaffected. |

## Part 6 — Build and flash (needs your explicit approval first)

I did **not** flash anything. When you approve:
- Use the same Arduino IDE board settings as the 2026-11-11 flash (`esp32:esp32:esp32s3`, same flash/PSRAM/partition choices) and **Tools → Core Debug Level → None** (the build refuses levels 4–5 because they can print the token). The image is ~1.10 MB of the 1.25 MB app slot.
- Flash exactly as described in `README.md` ("Flashing this board": BOOT + RST, esptool `--before no-reset`). Do not erase flash/NVS.
- First boot: provisioning (Part 3), then `/start`.
