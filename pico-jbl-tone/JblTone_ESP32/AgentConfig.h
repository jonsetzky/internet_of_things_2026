#pragma once

#if __has_include("AgentSecrets.h")
#include "AgentSecrets.h"
#endif

#ifndef VOICE_AGENT_DEVICE_KEY
#define VOICE_AGENT_DEVICE_KEY ""
#endif

#ifndef VOICE_AGENT_URL
#define VOICE_AGENT_URL "https://payload-ingest.jkarna23.workers.dev"
#endif

#ifndef VOICE_AGENT_WIFI_SSID
#define VOICE_AGENT_WIFI_SSID "panoulu"
#endif

#ifndef VOICE_AGENT_WIFI_PASSWORD
#define VOICE_AGENT_WIFI_PASSWORD ""
#endif

#ifndef VOICE_AGENT_BUTTON_PIN
#define VOICE_AGENT_BUTTON_PIN 0  // BOOT on the original ESP32 Dev Module
#endif

#ifndef VOICE_AGENT_HEADSET_ADDRESS
#define VOICE_AGENT_HEADSET_ADDRESS ""  // Optional address of a previously paired Arctis Nova 5
#endif

#ifndef VOICE_AGENT_CAPTURE_FRAMES
#define VOICE_AGENT_CAPTURE_FRAMES 5
#endif

#ifndef VOICE_AGENT_PREFER_WIDEBAND
#define VOICE_AGENT_PREFER_WIDEBAND 0
#endif
