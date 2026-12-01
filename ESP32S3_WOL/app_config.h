#ifndef ESP32S3_WOL_APP_CONFIG_H
#define ESP32S3_WOL_APP_CONFIG_H

// Single include point for the local configuration, shared by the sketch and the
// firmware modules. Same fallback rule the sketch always used: the local config.h
// (git-ignored, holds Wi-Fi credentials) wins, config.example.h is the fallback.
#include <Arduino.h>

#if __has_include("config.h")
#include "config.h"
#else
#include "config.example.h"
#endif

#include "tg_settings.h"

#endif
