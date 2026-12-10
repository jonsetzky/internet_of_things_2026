#pragma once

#include "esp_gap_bt_api.h"
#include "esp_hf_ag_api.h"

// Finds and connects the hands-free headset, then brings up its call audio.
namespace headset {

void onGap(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param);
void onHfp(esp_hf_cb_event_t event, esp_hf_cb_param_t *param);

// Starts the startup countdown that selects the configured headset by default.
void start();
// Runs headset selection and the call audio state machine from loop().
void poll();

// Serial commands.
void scan();
void connect(const esp_bd_addr_t &peer);
void retryAudio();

bool parseAddress(const char *text, esp_bd_addr_t &address);

}  // namespace headset
