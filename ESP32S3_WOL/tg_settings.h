#ifndef ESP32S3_WOL_TG_SETTINGS_H
#define ESP32S3_WOL_TG_SETTINGS_H

// Tunables for the Telegram + PC-monitor layer. Every value can be overridden by
// defining the macro in your local (git-ignored) config.h BEFORE this header is
// included -- config.h is included first by app_config.h. Defaults are what was tested
// on the host; none of them is a secret.
//
// Secrets (bot token, authorized user id) are NOT here: they are provisioned over USB
// serial into NVS (see TELEGRAM_SETUP_GUIDE.md).

// ---- PC availability probe ------------------------------------------------
// The ESP32 opens a TCP connection to Sunshine's HTTPS port on the PC and closes it
// again (no TLS handshake, no data). The port defaults to SUNSHINE_HTTP_PORT - 5,
// i.e. 47984 for the default 47989; override with PC_STATUS_PORT.
#ifndef PC_STATUS_IP
#define PC_STATUS_IP "192.168.1.12"
#endif
#ifndef PC_PROBE_INTERVAL_MS
#define PC_PROBE_INTERVAL_MS 20000UL       // normal cadence
#endif
#ifndef PC_PROBE_FAST_INTERVAL_MS
#define PC_PROBE_FAST_INTERVAL_MS 5000UL   // while waiting for a woken PC
#endif
#ifndef PC_PROBE_TIMEOUT_MS
#define PC_PROBE_TIMEOUT_MS 1500UL
#endif
#ifndef PC_FAIL_THRESHOLD
#define PC_FAIL_THRESHOLD 3                // consecutive failures before OFFLINE
#endif
#ifndef WAKE_WATCH_TIMEOUT_MS
#define WAKE_WATCH_TIMEOUT_MS 300000UL     // how long to wait for the PC after a wake
#endif

// ---- Telegram -------------------------------------------------------------
#ifndef TG_API_HOST
#define TG_API_HOST "api.telegram.org"
#endif
#ifndef TG_POLL_TIMEOUT_S
#define TG_POLL_TIMEOUT_S 25               // getUpdates long-poll length. Button taps are
                                           // delivered immediately regardless; this only
                                           // bounds how late an unprompted PC status change
                                           // reaches the dashboard. 25 s = 2.5x fewer radio
                                           // wake-ups than 10 s (power/heat).
#endif
#ifndef TG_POLL_TIMEOUT_FAST_S
#define TG_POLL_TIMEOUT_FAST_S 3           // shorter polls while a wake is being watched
#endif
#ifndef TG_HEARTBEAT_MS
#define TG_HEARTBEAT_MS 300000UL           // dashboard refresh even if nothing changed
#endif
#ifndef TG_MIN_EDIT_INTERVAL_MS
#define TG_MIN_EDIT_INTERVAL_MS 2500UL     // Telegram allows ~1 msg/s per chat
#endif
#ifndef TG_SESSION_GAP_MS
#define TG_SESSION_GAP_MS 120000UL         // gap after which queued taps are discarded
#endif
#ifndef TG_REFRESH_COOLDOWN_MS
#define TG_REFRESH_COOLDOWN_MS 3000UL      // ignore REFRESH taps closer together
#endif

// ---- Power / radio (see ENGINEERING_DESIGN.md for the reasoning) -------------
#ifndef CPU_FREQ_MHZ
#define CPU_FREQ_MHZ 80          // 80/160/240. 80 = lowest clock Wi-Fi supports; the
                                 // precompiled core has no DFS (CONFIG_PM_ENABLE=n)
#endif
#ifndef WIFI_MODEM_SLEEP
#define WIFI_MODEM_SLEEP 1       // 1: radio sleeps between beacons (Wi-Fi power save).
                                 // 0: radio always on. Set 0 ONLY if you still rely on
                                 // Moonlight Wake PC packets forwarded from the Internet
                                 // through the router: those were measured to be lost
                                 // with power save on (2026-11-11).
#endif
#ifndef WIFI_TX_POWER_ADAPTIVE
#define WIFI_TX_POWER_ADAPTIVE 1 // lower TX power while RSSI is very strong and stable
#endif
#ifndef DNS_FALLBACK_SERVER
#define DNS_FALLBACK_SERVER "1.1.1.1"  // used only if the router's DNS fails; "" = off
#endif

// ---- Supervision -------------------------------------------------------------
#ifndef TG_SOFT_WDT_MS
#define TG_SOFT_WDT_MS 300000UL        // Telegram task silent this long = hung
#endif
#ifndef LINK_SUSPECT_AFTER_MS
#define LINK_SUSPECT_AFTER_MS 180000UL // no HTTP traffic this long -> ping the gateway
#endif
#ifndef HEAP_GUARD_MIN_BLOCK
#define HEAP_GUARD_MIN_BLOCK 20000UL   // TLS needs ~16 KB contiguous
#endif

// ---- Time (needed before any TLS) -----------------------------------------
#ifndef DASHBOARD_TZ
#define DASHBOARD_TZ "<+07>-7"             // POSIX TZ, Vietnam (UTC+7)
#endif
#ifndef NTP_SERVER_1
#define NTP_SERVER_1 "pool.ntp.org"
#endif
#ifndef NTP_SERVER_2
#define NTP_SERVER_2 "time.google.com"
#endif
#ifndef NTP_SERVER_3
#define NTP_SERVER_3 "time.cloudflare.com"
#endif

#endif
