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

#ifndef VOICE_AGENT_HEADSET_NAME
#define VOICE_AGENT_HEADSET_NAME "Arctis Nova 5"  // Bluetooth name matched when scanning
#endif

#ifndef VOICE_AGENT_HEADSET_ADDRESS
#define VOICE_AGENT_HEADSET_ADDRESS ""  // Optional address of the previously paired headset
#endif

#ifndef VOICE_AGENT_JBL_ADDRESS
#define VOICE_AGENT_JBL_ADDRESS "B8:69:C2:34:86:20"  // Speaker selected with the serial command p
#endif

#ifndef VOICE_AGENT_CAPTURE_FRAMES
#define VOICE_AGENT_CAPTURE_FRAMES 5
#endif

#ifndef VOICE_AGENT_PREFER_WIDEBAND
#define VOICE_AGENT_PREFER_WIDEBAND 0
#endif
