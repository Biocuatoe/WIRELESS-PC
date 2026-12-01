# Dynu Support Inquiry — DRAFT (not sent)

Prepared 2026-11-14. **Status of every answer: PENDING — Dynu has not replied.** Nothing below is a statement of Dynu policy; it is a list of questions. Send it yourself from your own Dynu account (support/contact form); it contains no credentials and no personal details other than the hostname. Replace the bracketed placeholders before sending.

---

**Subject:** Free hostname `homewol2026.accesscam.org` — inactivity policy, update frequency and `nochg` handling

Hello Dynu Support,

I use the free Dynamic DNS hostname **homewol2026.accesscam.org** (account username: `[your Dynu username]`) to reach a home router that receives a new public IPv4 address from its ISP (PPPoE) every few days or weeks. I am going to update the hostname automatically from a small always-on device using the IP Update Protocol over HTTPS (`GET https://api-ipv4.dynu.com/nic/update?hostname=homewol2026.accesscam.org&myipv6=no`, HTTP Basic authentication in the `Authorization` header, IPv4-only server). Most of the time the IP will be unchanged, so the server will answer `nochg`. I would like to be sure I stay within your policies and keep the hostname, so I have these questions:

1. **Activity:** Does a successful IP update request that returns `nochg` (IP unchanged) count as activity for retaining a free Dynamic DNS hostname?
2. **Inactivity/expiry:** Is there an inactivity-based expiry, suspension or deletion policy for free hostnames? If so, what is the time period, what counts as activity (an update that changes the IP, any successful update, a control-panel login, a DNS record change), and are warning notices sent (to which address)?
3. **Update interval:** What update interval do you recommend when the public IP remains unchanged (my plan is one request every 5 minutes, never faster than once per 60 seconds)?
4. **Abuse Update Policy:** What is the current Abuse Update Policy, and what is the maximum acceptable update frequency (per hostname and per account)? Which responses and which client behaviour should I expect after exceeding it (`abuse`, throttling, blocking), and how long should a client wait before retrying after `abuse`, `911` or `servererror`?
5. **Shared suffix:** Is `accesscam.org` a shared domain managed by Dynu? What are the retention and continuity policies for hostnames under it (for example: could the suffix be withdrawn from the free service, changed, or retired, and with how much notice)?
6. **`myipv6=no`:** Does `myipv6=no` mean IPv6 updates are skipped without altering an existing AAAA record for that hostname (as opposed to deleting or blanking it)? And is `myipv6=no` accepted when the request is sent to the IPv4-only server `api-ipv4.dynu.com`?

9. **`good` vs `nochg`:** I sent an authenticated update with `myip=<the IPv4 already shown by public DNS for the hostname>` and `myipv6=no` and received `good <that IP>` rather than `nochg`; public and authoritative DNS were identical before and after. When exactly does the server return `good` versus `nochg`? Does a `good` for an unchanged address count as a real update (activity) and does repeated `good` at a 5-minute cadence risk the Abuse Update Policy?

Optional, if you can answer: (7) Can an IP Update Password be restricted to one hostname or one group, and does it allow anything other than IP updates? (8) Is HTTP Basic authentication with the SHA-256 hash of the IP Update Password (instead of the plain password) accepted?

Thank you.
`[your name / signature]`

---

## Answer tracker (fill in when Dynu replies; do not guess)

| # | Question | Dynu's answer | Date | Plan impact if "no" / adverse |
|---|---|---|---|---|
| 1 | Does `nochg` count as activity? | **PENDING** | — | Add a periodic real change (Dynu REST API v2, broader credential) or switch to the deSEC fallback |
| 2 | Inactivity expiry policy, notices | **PENDING** | — | Design a keep-alive / monitoring around the stated period |
| 3 | Recommended interval when IP unchanged | **PENDING** | — | Set the firmware cadence to Dynu's figure (currently 5 min, ≥60 s gap) |
| 4 | Abuse Update Policy / max frequency / retry waits | **PENDING** | — | Adjust backoff ladder (§10 of the plan) |
| 5 | `accesscam.org` shared suffix, retention/continuity | **PENDING** | — | If not guaranteed: plan a provider-switch procedure or own-domain option |
| 6 | `myipv6=no` vs existing AAAA; accepted on `api-ipv4`? | **PENDING** | — | If unclear: drop `myipv6=no` (IPv4-only server cannot supply IPv6) |
| 9 | When `good` vs `nochg`? (observed `good` for an unchanged IP, 2026-11-14 21:21) | **PENDING** | — | If `good` is returned every time: confirm it is not treated as abuse at the chosen cadence |
| 7 | (optional) IP Update Password scope | **PENDING** | — | Narrow via group, or accept account-wide scope |
| 8 | (optional) SHA-256 hash in Basic auth | **PENDING** | — | Store the plain IP Update Password in `config.h` instead |

Until these are answered, the plan treats questions 1, 2, 4 and 5 as **unknown** and keeps the deSEC fallback available.
