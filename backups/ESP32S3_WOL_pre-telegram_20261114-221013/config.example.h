#ifndef ESP32S3_WOL_CONFIG_H
#define ESP32S3_WOL_CONFIG_H

// Copy to config.h. The local config.h is ignored by Git.
static const char* const WIFI_SSID = "";
static const char* const WIFI_PASSWORD = "";

// Required: use the target PC's wired Ethernet MAC, not its Tailscale or Wi-Fi MAC.
static const char* const PC_ETHERNET_MAC = "";

// Moonlight's default Sunshine HTTP base port. Set this to Sunshine's configured value.
static constexpr uint16_t SUNSHINE_HTTP_PORT = 47989;

#endif
