#ifndef ESP32S3_WOL_CONFIG_H
#define ESP32S3_WOL_CONFIG_H

// Copy to config.h. The local config.h is ignored by Git.
static const char* const WIFI_SSID = "";
static const char* const WIFI_PASSWORD = "";

// Required: use the target PC's wired Ethernet MAC, not its Tailscale or Wi-Fi MAC.
static const char* const PC_ETHERNET_MAC = "";

// Moonlight's default Sunshine HTTP base port. Set this to Sunshine's configured value.
static constexpr uint16_t SUNSHINE_HTTP_PORT = 47989;

// ---- Optional overrides for the Telegram dashboard / PC monitor -------------------
// Defaults live in tg_settings.h and need no change on the documented setup. To
// override, define the macro in your local config.h, e.g.:
//   #define PC_STATUS_IP   "192.168.1.12"   // PC probed for "ONLINE" (default shown)
//   #define PC_STATUS_PORT 47984            // default: SUNSHINE_HTTP_PORT - 5
//   #define DASHBOARD_TZ   "<+07>-7"        // POSIX TZ string for the clock shown
// The Telegram bot token and your user id are NOT configured here: they are stored in
// the ESP32 over USB with tools\provision_telegram.ps1 (see TELEGRAM_SETUP_GUIDE.md).

#endif
