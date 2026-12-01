# Permanent WAN-IP Independence Plan

Status: **PLAN ONLY (Revision 3, 2026-11-14).** No firmware, router, Moonlight or permanent Sunshine change has been applied; nothing is flashed. Implementation is **not approved** — waiting for the user's explicit go-ahead.

**Hostname used everywhere in this plan and in all test scripts: `homewol2026.accesscam.org`** (Dynu).

Evidence grades: **[SRC]** read in upstream source (not executed) · **[OBS]** observed on this system · **[DOC]** vendor documentation · **[MOCK]** executed against a local mock server only · **[OPEN]** not established.

## 0. Verified DNS resolution ≠ verified dynamic update (read this first)

| Claim | Status |
|---|---|
| `homewol2026.accesscam.org` resolves to `42.119.22.171` | **VERIFIED [OBS]** 2026-11-14 ~21:10: `nslookup` via Google `8.8.8.8` and Cloudflare `1.1.1.1` both answered `42.119.22.171`; the zone's nameservers are `ns0,1,3,4,5,6.dynu.com`; **no AAAA record exists** (empty answer). User also reported the same result. |
| That address equals the router WAN IPv4 | Matches the value read from the router earlier (`42.119.22.171`, ~19:50) and re-confirmed by the user (~20:25). A simultaneous router read **at the time of the DNS query** is still pending. |
| Dynu accepts an authenticated IPv4-only update for the exact hostname | **VERIFIED live [OBS] — one request, 2026-11-14 21:21**: `GET https://api-ipv4.dynu.com/nic/update?hostname=homewol2026.accesscam.org&myipv6=no&myip=42.119.22.171`, HTTP Basic header, verified HTTPS → **HTTP 200, body `good 42.119.22.171`** (not `nochg`). Hostname, credentials and `myipv6=no` were accepted by `api-ipv4`. DNS A before/after identical on Google, Cloudflare, `ns0`, `ns1`; AAAA none before/after. Why `good` and not `nochg` is **unexplained** (§6). |
| The **ESP32** can update the record / Dynu detects its public IPv4 | **NOT VERIFIED.** The live test deliberately sent `myip` explicitly, so it says nothing about auto-detection or about the ESP32 path. |
| Update-path logic (request shape, response classification, no credential leakage) | **Verified against a local mock only [MOCK]**: 35/35 checks passed (§6). The mock encodes *my reading* of Dynu's documentation, so it does not prove Dynu behaves that way. |
| One real server response observed | A credential-less request to Dynu returned **HTTP 200 with body `unknown`** (§5). That's the only live Dynu behaviour seen. |

## 1. Root cause recap
- FPT PPPoE gives a new public IPv4 on reconnect: WAN was `42.119.39.84`, is now `42.119.22.171` (PPP up 1d 17h 54m at 19:50) **[OBS]**.
- `sunshine.conf` held `external_ip = 42.119.39.84` (hard-coded 2026-11-11) **[OBS]**; Sunshine forwards that string unmodified as `ExternalIP` **[SRC]**; Moonlight stores it as Remote Address and sends Wake PC there **[SRC]**. So the stale address broke remote wake.
- The 7 UDP forwarding rules to `192.168.1.8` and the ESP32 relay are healthy **[OBS]**, including delivery from the Internet (§3).

## 2. Moonlight / Sunshine behaviour
Installed: Sunshine **2026.914.233613** (`63d35f7`) **[OBS]**; Moonlight **6.1.0** (laptop) **[OBS, user]**. Moonlight source read on `master` and re-read at tag `v6.1.0` (identical for the points below) **[SRC]**.

| # | Question | Finding | Grade |
|---|---|---|---|
| 1 | Accepts a DNS hostname when adding a PC? | Yes (`addNewHostManually()` stores `url.host()`). Not used by this design, because it would overwrite the Tailscale Manual Address. | SRC |
| 2 | Resolves hostname for streaming? | `moonlight-common-c` `resolveHostName()` calls `getaddrinfo()` for any string; stream-start caller not shown. | SRC partial; **OPEN** end-to-end |
| 3 | Resolves hostname for Wake PC? | **Yes, source + executed.** `wake()` uses `QHostInfo::fromName()` for non-literals; ports 9, 47009, 47998, 47999, 48000, 48002, 48010. Pre-test (§3) showed the ESP32 relaying a hostname-addressed wake from a mobile hotspot. | SRC + OBS |
| 4 | Hostname survives restart/update? | Persisted in QSettings (`remoteaddress`/`remoteport`); across *app updates* **OPEN**. | SRC / OPEN |
| 5 | Sunshine `external_ip`: hostname allowed? | Not validated or resolved; forwarded as-is. **Accepted and advertised in the pre-test.** | SRC + OBS |
| 6 | Sunshine auto-detect external IP? | **None in source** (docs claim otherwise). Empty `external_ip` ⇒ no `ExternalIP` sent; Moonlight keeps its stored Remote Address (`ASSIGN_IF_CHANGED_AND_NONNULL`). | SRC |
| 7 | Sunshine/pairing overwrite a manual address? | Discovery never sets `manualAddress`; re-adding the same PC manually does. Pairing path **OPEN**. | SRC / OPEN |
| 8 | Remote = hostname while Manual = Tailscale IP? | Yes: separate fields; the hostname must enter as Remote via Sunshine `external_ip`. **Observed** (Remote showed the test hostname). | SRC + OBS |

## 3. Pre-test results (2026-11-14 20:15–20:40) — passed and fully reverted
Method: Sunshine `external_ip` temporarily = `wol-pretest.test` (set through Sunshine Web UI by the user; the file itself needs administrator rights), laptop `/etc/hosts` entry → `42.119.22.171`, Sunshine service stopped so Moonlight showed the PC offline, laptop on a phone hotspot, passive UDP-9 listener on the PC.
- Sunshine accepted it (log `external_ip = wol-pretest.test` 20:19:09; `serverinfo` returned `<ExternalIP>wol-pretest.test</ExternalIP>`).
- Moonlight showed Remote Address `wol-pretest.test:47989` (user).
- Wake PC from the hotspot: 20:36:23.82 Moonlight's Tailscale-path packet (`from=100.119.42.87`, PC is on), then **20:36:23.84 relay `from=192.168.1.8`** — reachable only via WAN → router → ESP32. A raw UDP packet to `42.119.22.171:47998/47009` was also relayed (20:35:44).
- The first attempt (20:30) was invalid: the hosts entry was not yet on the laptop; only Tailscale-path packets arrived.
- Reverted and verified on the PC: `sunshine.conf` byte-identical to backup (SHA-256 `274F1920…06086`), `external_ip = 42.119.39.84`, Sunshine running, PC hosts file untouched, listener stopped. Laptop hosts-line removal: user-reported only. Backup: `d:\WIRELESS-PC\backups\sunshine_conf_pretest_20261114-201505`.
- Consequence: Moonlight's Remote Address is the stale `42.119.39.84` again; remote wake is broken until deployment (or an interim `external_ip = 42.119.22.171`).

## 4. Options compared
**A — router DDNS (FPT AC1000F, *Access → DDNS*) — not recommended.** The page exists; the provider list is dyndns.org, tzo.net, zoneedit.com, dhs.org, changeip.com, noip.com, hn.org, ez-ip.net, easydns.com **[OBS]**. Dynu is not in the list. dyndns.org is paid (free ended 2014); No-IP free needs 30-day confirmation; others paid/legacy/unknown **[DOC]**. Not changed (DDNS stays **Disabled**).

**B — ESP32-S3 DDNS client to Dynu — recommended.** One HTTPS GET every 5 min in its own task; independent of the PC; needs one reflash (explicit approval) and none on later WAN changes. Free-tier facts [DOC]: 4 hostnames/4 subdomains; Dynu Terms §3.d (may modify/discontinue free services with or without notice), §5.b (may suspend any time), §3 (multiple accounts created to bypass the hostname limit are prohibited), §7.e (update clients must obey the *Abuse Update Policy*, text not retrievable).

**C — Tailscale on ESP32 — deferred.** Only community ESP-IDF projects exist (alpha, newer IDF than the installed core, large RAM); full firmware rewrite; PC's own Tailscale IP cannot receive a wake while off. Not part of this change.

*Superseded alternative: deSEC* (`update.dedyn.io`, Token auth, 2 requests/2 min/domain, 429 + `Retry-After`, 6-month inactivity deletion needing a real-change heartbeat) was fully analysed earlier in this revision history and remains the **fallback provider** if Dynu proves unsuitable; it is not the current design.

## 5. Dynu IP Update Protocol (official documentation, read 2026-11-14) [DOC]
Source: https://www.dynu.com/en-US/DynamicDNS/IP-Update-Protocol
- Servers: `api.dynu.com` (dual-stack; address family follows the connection), **`api-ipv4.dynu.com` (IPv4 only)**, `api-ipv6.dynu.com` (IPv6 only). HTTPS 443; HTTP 80/8245. Only `GET /nic/update?…`.
- Parameters: `hostname` (comma list; one FQDN for single updates), `username`, `password` (plain, **MD5 or SHA-256 hash accepted**; a separate *IP update password* is recommended), `group` (updates a collection; ignores `hostname`), `myip` (omitted ⇒ request origin IP; special `10.0.0.0` ⇒ origin IP; **`myip=no` blocks IPv4 updates**), `myipv6` (**`myipv6=no` blocks IPv6 updates**), `alias`, `offline`.
- Authentication: HTTP Basic header (preferred) or query-string `username`/`password` (for testing / clients that can't send Basic). **A request with no `hostname` updates every hostname of the account not assigned to a group** — so the client must never send without `hostname`.
- Response is a one-word code (optionally followed by details): `good`, `nochg`, `badauth` (also for an invalid parameter such as an unknown domain), `notfqdn`, `nohost`, `numhost` (>20 hostnames), `abuse`, `911` (maintenance: **suspend 10 minutes**), `dnserr` (retry), `servererror` (may resend), `unknown` (malformed request), `!donator`. The page lists **no HTTP status codes, no rate limit, no TLS requirements**.
- Dynu's own clients detect/update every 30–120 s (Windows 120 s default, min 60 s); its scripted guides use 5-minute cron **[DOC]** — not a stated limit.

**Live observations [OBS]:**
- `api-ipv4.dynu.com` → A `162.216.242.240` only (no AAAA); `api.dynu.com` → A `162.216.242.240` + AAAA `2602:ff23:0:8888::253`; `api-ipv6.dynu.com` → AAAA only.
- TLS 1.2, cert `CN=*.dynu.com`, chain `*.dynu.com → Let's Encrypt YR1 → Root YR → ISRG Root X1`, expires 2027-01-11.
- **One credential-less probe** (no password sent): `HTTP/1.1 200 OK`, `Content-Type: text/html; charset=UTF-8`, body **`unknown`**. ⇒ errors come back as HTTP **200**; classify by **body first**. The `Date` header was malformed (`14:7:18 GMT`, unpadded) ⇒ **never parse the HTTP Date header for time**; use SNTP.

## 6. Requested verifications (user's items 1–5) — exactly what is and isn't proven

Request chosen:
```
GET /nic/update?hostname=homewol2026.accesscam.org&myipv6=no HTTP/1.1
Host: api-ipv4.dynu.com                  (connect to its IPv4 address; TLS SNI/verify api-ipv4.dynu.com)
Authorization: Basic base64(<username>:<IP update password or its SHA-256>)   -- header only, never logged
User-Agent: ESP32S3_WOL-ddns/1
```
- **No** `username`/`password`/`group`/`alias`/`myip` parameters; exactly one hostname; refuse to send if `DDNS_HOSTNAME` is empty or contains `,`/whitespace.
- `myip` is **omitted**: Dynu uses the request origin address, and `api-ipv4` can only be reached over IPv4, so it is the WAN IPv4 (FPT PPPoE, public, no CGNAT [OBS]).

| # | Requirement | Documentation | Local mock | Live Dynu |
|---|---|---|---|---|
| 1 | Hostname accepted | `hostname` = FQDN [DOC]; resolves in DNS (§0) | request shape asserted | **VERIFIED live** (21:21): not `nohost`/`notfqdn`/`badauth`; reply `good 42.119.22.171`. |
| 2 | Server detects ESP32's public IPv4 | omitted `myip` ⇒ origin IP; IPv4-only server [DOC] | n/a (cannot be mocked) | **NOT VERIFIED** — can only be proven by a real update from the ESP32 (or the optional user-run check below, which deliberately sends the *existing* IP) |
| 3 | `myipv6=no` leaves AAAA untouched | "blocks IPv6 updates" [DOC]; *untouched vs deleted is not stated* | param asserted present | **PARTLY VERIFIED**: `myipv6=no` is **accepted** by `api-ipv4.dynu.com` (no `unknown`). Effect on an *existing* AAAA is **NOT VERIFIED and deliberately not tested** (no AAAA exists on the production hostname; none was created). If ever needed: separate temporary hostname in the same account, mind the 4-hostname free limit. |
| 4 | `good` / `nochg` | both defined [DOC] | both classified OK | **`good` observed live; `nochg` NOT observed.** An update whose `myip` equalled the DNS-visible A record still returned `good`. Still unexplained, but the Dynu control panel (user screenshot, 2026-11-14) narrows it: the hostname's stored **IPv4 Address = 42.119.22.171** (equal to public DNS and to `myip`), so "stored value differed from DNS" is **weakened**; **Last Update = 11/14/2026 7:22:52 AM** in the panel's timezone, which equals the estimated request instant (result file written 14:22:58 UTC minus the script's 5 s wait ≈ 14:22:52 UTC ⇒ panel is UTC−7). So Dynu **recorded the accepted same-IP update as an update** (Last Update advanced; the previous value was not seen). Remaining hypothesis: Dynu answers `good` for any accepted/logged update and reserves `nochg` for something else (unknown). Also seen: TTL 120 s, Group empty, Email Notification OFF, **Wildcard IPv4 Alias ON, Wildcard IPv6 Alias ON, Enable IPv6 Address ON (IPv6 field empty)** — settings changes are left to the user (§14). Do **not** retry-test without approval; see support Q9. |
| 5 | Auth failures / transient errors | `badauth`, `nohost`, `notfqdn`, `numhost`, `abuse`, `911`, `dnserr`, `servererror`, `unknown` [DOC]; HTTP 200 for errors [OBS] | all classes, HTTP 500, garbage/captive-portal body, hang→timeout, refused connection | `unknown` (no credentials) observed; real `badauth`/`abuse` **NOT triggered on purpose** (wrong-password probing risks `abuse`) |

**Local controlled test — executed [MOCK]**, scripts in the scratchpad (`dynu_proto.ps1`, `dynu_mock_test.ps1`; hostname `homewol2026.accesscam.org`, fake credentials, `127.0.0.1` only, nothing sent to Dynu): **35 passed, 0 failed.** Covers: every response word → class (`OK`, `AUTH_FAIL`, `CONFIG_ERR`, `ABUSE`, `MAINT`, `TRANSIENT`); HTTP 500 and captive-portal HTML → transient; timeout and refused connection → transient; URL is exactly `…/nic/update?hostname=homewol2026.accesscam.org&myipv6=no` with no credentials/`group`/`alias`/`myip`; credentials only in the `Authorization` header (the mock saw it on every authenticated call and never in a URL); empty/multi hostname refused; the log formatter never contains the secret, user name, header or query string. (Harness bugs found and fixed during the run: body returned as bytes when no `Content-Type` ⇒ the real client must decode bytes and not rely on `Content-Type`.)

**Live check — EXECUTED 2026-11-14 21:21 (script `dynu_live_nochg_test.ps1` v2, run by you in an interactive window; credentials typed at hidden prompts, never seen by Claude).** Exactly one request, plain IP-update password only (no hash mode), `myip` = the existing A record `42.119.22.171` (identical on 4 resolvers incl. both authoritative servers), `myipv6=no`, redirects disabled, no retry. Result: **HTTP 200, `good 42.119.22.171`**, DNS unchanged before/after, AAAA none. Proves: real Dynu authentication, hostname acceptance, `myipv6=no` acceptance. Does **not** prove: `nochg` handling, the ESP32's IP auto-detection, AAAA behaviour, hashed-password acceptance (untested — v2 has no hash mode), or that no *other* hostname in the account was touched (cannot be seen from the update protocol; the user should glance at the Dynu dashboard; the request carried only `hostname=homewol2026.accesscam.org`). Per the safety rules the unexpected `good` stops further requests until you approve a diagnosis step (e.g. one identical repeat to see whether it now answers `nochg`, or reading the hostname's IP/last-update fields in the Dynu control panel, which sends nothing).

## 7. Credentials and scope
- Use Dynu's **IP Update Password** (documented as separate from the account password), never the account password. Dynu accepts **MD5/SHA-256 of the password** in the password field [DOC]: store the SHA-256 hex in `config.h` rather than the plain password *if* the live check shows Basic auth accepts it (the hash still works as a credential, but the plaintext is not exposed to reuse elsewhere).
- **Scope limits (honest):** the `hostname` parameter scopes the *request*, not the *credential*. Anyone holding the IP update credential could update any hostname in the account (or all, by omitting `hostname`). Mitigation: keep this Dynu account's hostnames to what you can accept being re-pointed; do **not** create a second account to isolate it (Dynu Terms §3 prohibits multiple accounts to bypass hostname limits). Whether a Dynu **group** can carry its own IP-update password (one forum post says so) is **[OPEN, unverified]**; if confirmed, put only this hostname in a group.
- No expiry setting exists to configure for the IP update password in anything I read; rotation = change it in Dynu + reflash.
- Storage: local `config.h` (git-ignored; no repository exists → keep it and its backups out of shared/synced folders), compiled into plain flash (flash encryption not enabled; physical USB access can extract it). Never in chat, source control, logs or reports; never in a URL.
- Logging: the firmware prints only `DDNS <class> (<reason>)`, last-success age and next-attempt time — no header, URL, user name, secret or response body beyond the first keyword.

## 8. Domain/hostname lifecycle (replaces the deSEC heartbeat design)
- **Dynu's inactivity/expiry policy for free hostnames was not found** in its FAQ, Terms (§3.d, §5.b give only unilateral rights) or protocol page; the *Abuse Update Policy* text is not retrievable; a 2022 forum question about expiry has no answer **[OPEN]**.
- What exists: Dynu's own clients send an update every 30–120 s forever, so continuous updates are the intended keep-alive. Unchanged-IP updates return `nochg`; whether `nochg` counts as activity is **unknown** (the same uncertainty that bit a deSEC user).
- Plan: 5-minute cadence is the keep-alive; **ask Dynu support in writing** whether `nochg` updates keep a free `accesscam.org` hostname active and whether `accesscam.org` (a Dynu-provided shared domain) is guaranteed to remain; log in to the Dynu control panel occasionally (unknown effect). If Dynu says unchanged updates do not count, either add a periodic real change through Dynu's REST API v2 (needs an API credential with broader scope — decision then) or move to the deSEC fallback.
- Residual risk: Dynu discontinuing the free service/shared domain without notice (Terms §3.d) would stop wake-by-name until a new provider is configured (one reflash + Sunshine `external_ip` edit). Provider endpoint/host/classifier are isolated in config constants so a switch is a config change plus a flash.

## 9. HTTPS reliability
- Verified TLS only: `WiFiClientSecure` + CA bundle, hostname check on `api-ipv4.dynu.com`; **no `setInsecure()` anywhere**, not even for diagnostics. Trust anchor: **ISRG Root X1** via the chain above. **[OPEN]** that Arduino core 3.3.8's bundle includes ISRG Root X1 and handles cross-signed Root YR — confirmed by a real handshake, else pin the (public) PEM.
- Time: SNTP (≥2 servers) before any TLS; no TLS until time is plausible (after the build date, stable across two samples); 30 s timeout → log `time not synchronized`, retry with backoff. Dynu's malformed `Date` header is ignored.
- Failure handling: all TLS/DNS/socket errors → retryable state with the mbedTLS error text logged (no secrets); 10 s connect and 15 s handshake/read timeouts; ≥~60 KB free heap required before a handshake; always close the client. A TLS problem can only delay DDNS, never touch the WoL sockets.
- Cert rotation (Let's Encrypt every ~60–90 days) is transparent while ISRG Root X1 is trusted; only a root change needs a firmware update.

## 10. Rate limits, retry and backoff
Dynu documents **no numeric limit**; the Abuse Update Policy is unread. Conservative rules:
1. Normal cadence **every 5 min** (matches Dynu's own scripted guidance, slower than its 60–120 s client) + one update after Wi-Fi/time sync; hard minimum **60 s between any two requests**.
2. `good`/`nochg` → next in 5 min (± jitter). **Observed:** Dynu answered `good` for an update that did not change visible DNS, so the firmware must not assume `nochg` for steady state; if every unchanged update returns `good`, whether that is treated as activity or as abusive repetition is **unknown** (support Q1, Q4, Q9). Keep the 5-minute floor until Dynu answers.
3. Transient (`dnserr`, `servererror`, HTTP ≠ 200, unrecognised body, TLS/DNS/timeout): 30 s → 1 → 2 → 4 → 8 → cap 15 min, ±20 % jitter; reset after one success.
4. `911` → suspend ≥ 10 min (documented), use 15 min.
5. `abuse` → 1 h, doubling to 6 h; log loudly; never retry fast.
6. `badauth`, `notfqdn`, `nohost`, `numhost`, `unknown`, `!donator` → configuration/credential class: retry once per 6 h, one clear log line each time (`badauth` also covers an unknown domain).
7. No `Retry-After` handling is needed for Dynu (it documents none); if an HTTP 429/503 appears it falls under rule 3 and any `Retry-After` is honoured if present.

## 11. IPv4 correctness and AAAA safety
- Only `api-ipv4.dynu.com` is used: connect to its **A record**; abort without sending if the socket isn't IPv4. The origin address of that connection is the FPT WAN IPv4.
- `myipv6=no` is sent on every request to avoid creating/changing an IPv6 record; its exact effect on an *existing* AAAA is **unverified** (§6 #3) and is a **deployment gate**: the dummy-AAAA test must pass before relying on it. If it fails, drop the parameter and keep only `api-ipv4` (an IPv4 connection cannot supply an IPv6 address).
- The firmware never performs an account-wide update: no `group`, no bare-username request, `hostname` mandatory (unit-tested).

## 12. Task isolation and test plan
- DDNS runs in its **own FreeRTOS task** (core 0, priority 1, ≥12 KB stack) after Wi-Fi first connects. The WoL loop (core 1) is unchanged. No shared sockets; shared state is a few `volatile` status fields. The DDNS task never calls `stopUdpRelay()`, `WiFi.disconnect/reconnect/begin`, `ESP.restart()`, and never touches `listenerSockets`/`broadcastSocket`. The WoL loop's 10-minute Wi-Fi-outage restart is independent.
- Tests (status: **NOT RUN** except where noted):

| Layer | Test | Pass condition |
|---|---|---|
| Host unit (C++ header) | response classifier (all words, HTTP ≠ 200, empty/garbage), backoff ladder + jitter bounds, 60 s min-gap, millis rollover, hostname guard, URL builder (no secret in any logged string) | assertions pass |
| Host mock server | same scenarios incl. timeout/refused (PowerShell prototype: **done, 35/35 [MOCK]**; C++ port: not run) | matches §10 |
| Hardware, continuous | PC sends a valid WoL probe every 10 s and asserts exactly one relay within 1 s (cooldown-aware) **during every test below** | zero missed relays |
| Hardware | Wi-Fi drop/reconnect mid-update | DDNS resumes; listeners rebuilt |
| Hardware | DNS failure (blocked resolver) | backoff; WoL unaffected |
| Hardware | TLS failure: SNTP blocked (bad time); mismatching/self-signed endpoint | handshake rejected, no data sent; WoL unaffected |
| Hardware | DDNS outage / `dnserr` / `911` / `abuse` (via a local mock host) | ladder per §10; WoL unaffected |
| Live (needs credentials, your approval) | optional `nochg` check (§6) and dummy-AAAA check | as in §6 |

## 13. Exact configuration changes (all pending approval)
1. **Dynu** (you): confirm `homewol2026.accesscam.org` is the only hostname you want updated; locate/generate the **IP Update Password** (separate from the account password) — typed only into Dynu's page and later into `config.h`, never into chat.
2. **ESP32 `config.h`** (you edit locally): `DDNS_HOSTNAME = "homewol2026.accesscam.org"`, `DDNS_ENDPOINT_HOST = "api-ipv4.dynu.com"`, `DDNS_USERNAME`, `DDNS_SECRET` (SHA-256 hex if the live check allows, else the IP update password). Flash only after explicit approval.
3. **Sunshine**: `external_ip = homewol2026.accesscam.org` (via the Web UI; last manual address edit), only **after** the ESP32 is verifiably updating the record.
4. **Moonlight**: none (Remote Address updates itself; Manual Address `100.88.105.25` and pairing untouched).
5. **Router**: none (DDNS stays Disabled; the 7 UDP rules to `192.168.1.8` stay).
6. *Interim stopgap (optional, separate approval):* `external_ip = 42.119.22.171` restores remote wake until deployment; it will break again at the next PPPoE reconnect.

## 14. Firmware change, manual intervention, failure behaviour, security
- **Firmware:** required once (DDNS task + constants); WoL ports/format/cooldown unchanged; no reflash on future WAN changes.
- **Future manual intervention:** none for WAN changes. Residual: Dynu policy/lifecycle changes (§8), IP-update-password rotation (reflash), ESP32 power loss (re-registers on boot), router factory reset.
- **Failure behaviour:** WAN change → DNS lags ≤ ~5 min (Wake presses in that gap hit the old IP); Dynu/DNS/TLS outage → name stays stale, WoL and Tailscale streaming unaffected, retries per §10; ESP32 Wi-Fi loss → WoL and DDNS pause, WoL recovery per the existing reconnect logic; CGNAT introduced later → DDNS useless (fallback Option C); Dynu discontinues the free hostname → provider switch (§8).
- **Security:** UDP 9/47009/47998–48010 stay unauthenticated (anyone knowing the PC MAC can power it on, ≤0.2 wakes/s); a stable hostname makes the endpoint easier to find than a changing IP; 47990 stays unforwarded; `origin_web_ui_allowed = pc` kept. The IP-update credential is account-wide in effect (§7) and sits in plain flash. Verified TLS only; never `setInsecure()`. A hijacked name could redirect wake packets (harmless) but cannot impersonate the PC for streaming (UUID/cert mismatch rejected, SRC).

## 15. End-to-end acceptance test (exact hostname)
0. Done: hostname pre-test (§3). Still to run: streaming by hostname; hostname survives a Moonlight app update.
1. (Optional, approved) live `nochg` check (§6); dummy-AAAA check; Dynu support answer about `nochg` activity.
2. Flash once (explicit approval). Confirm status: time synced, TLS verified, `ddns=ok`, relay counters unaffected, no secret in logs.
3. Set Sunshine `external_ip = homewol2026.accesscam.org`; Moonlight shows Remote Address `homewol2026.accesscam.org:47989`, Manual `100.88.105.25` unchanged.
4. Real WAN change: router **Reconnect PPPoE Server** (or wait for one); read the new router WAN IP; within ≤ ~5–10 min `nslookup homewol2026.accesscam.org 1.1.1.1` equals it — **no edit by you**.
5. Moonlight still shows the same hostname; shut the PC down (Start → Power → Shut down); from a mobile hotspot press Wake PC → PC powers on.
6. Failure drills (Wi-Fi drop, DDNS outage) with the continuous relay probe.
7. Confirm: no Sunshine edit after step 3, no Moonlight edit, no reflash after step 2, no credential printed anywhere.
Pass = 2–7 succeed. Until step 5 succeeds the system is **NOT YET VERIFIED**.

## 16. Unresolved questions
1. Live authenticated behaviour — **done for** hostname + credentials + `myipv6=no` acceptance (`good 42.119.22.171`). **Still open:** why `good` instead of `nochg`; `nochg` handling live; IP auto-detection by the ESP32; `myipv6=no` vs an existing AAAA (not to be tested on production); hashed password over Basic auth.
2. Dynu's inactivity rule and the Abuse Update Policy text (limits). Does `nochg` count as activity? Is `accesscam.org` guaranteed?
3. Can a Dynu group hold its own IP-update password (scope narrowing)?
4. CA bundle contains ISRG Root X1 in Arduino core 3.3.8 (confirm by handshake or pin).
5. Hostname streaming end-to-end and survival of a Moonlight app update; pairing-path effect.
6. Simultaneous router-WAN read at DNS-query time (pending).

## Sources
- Dynu IP Update Protocol: https://www.dynu.com/en-US/DynamicDNS/IP-Update-Protocol · Dynu FAQ: https://www.dynu.com/FAQ/Dynamic-DNS-Service · Terms of Use: https://www.dynu.com/en-US/legal/termsofuse · Dynu IP Update Client/guides: https://www.dynu.com/DynamicDNS/IPUpdateClient
- Sunshine at commit 63d35f7 (`src/nvhttp.cpp`, `src/config.cpp`, `src/upnp.cpp`, `src/rtsp.cpp`, `docs/configuration.md`) — https://github.com/LizardByte/Sunshine
- moonlight-qt (`master`, tag `v6.1.0`: `app/backend/nvcomputer.cpp`, `computermanager.cpp`, `nvaddress.cpp`) — https://github.com/moonlight-stream/moonlight-qt · moonlight-common-c `src/PlatformSockets.c` — https://github.com/moonlight-stream/moonlight-common-c
- Fallback provider docs (deSEC): https://desec.readthedocs.io/en/latest/dyndns/update-api.html · https://desec.readthedocs.io/en/latest/auth/tokens.html · https://desec.readthedocs.io/en/latest/rate-limits.html · https://desec.readthedocs.io/en/latest/dns/rrsets.html · https://desec.readthedocs.io/en/latest/dns/domains.html · https://talk.desec.io/t/dns-desactivated-because-6-months-without-connexion/1703
- ESP32 Tailscale/WireGuard projects (search results): https://github.com/CamM2325/microlink · https://components.espressif.com/components/trombik/esp_wireguard · https://github.com/Csontikka/esphome-tailscale
