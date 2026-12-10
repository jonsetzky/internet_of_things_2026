#include <Arduino.h>
#include "esp32-hal-alloc-bt-classic-mem.h"
#include "esp32-hal-bt.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_heap_caps.h"
#include "Check.h"
#include "HeadsetLink.h"
#include "HfpAudio.h"
#include "VoiceAgent.h"

#if !defined(CONFIG_IDF_TARGET_ESP32)
#error This sketch uses Bluetooth Classic HFP and requires the original ESP32.
#endif

// IDF 6.1's BTC uses this preference when the headset advertises its HFP codecs.
extern "C" uint8_t btc_conf_hf_force_wbs;

namespace {

constexpr uint32_t ButtonDebounceMs = 25;

VoiceAgent voice;
bool bluetoothReady = false;
bool agentStarted = false;

void pollSerial() {
  if (!bluetoothReady || !Serial.available()) return;
  String command = Serial.readStringUntil('\n');
  command.trim();
  if (command.equalsIgnoreCase("p")) {
    esp_bd_addr_t peer;
    if (headset::parseAddress(VOICE_AGENT_JBL_ADDRESS, peer)) headset::connect(peer);
    else Serial.println("VOICE_AGENT_JBL_ADDRESS is not a valid address");
  } else if (command.equalsIgnoreCase("s")) {
    headset::scan();
  } else if (command.equalsIgnoreCase("a")) {
    headset::retryAudio();
  } else if (command.startsWith("p ") || command.startsWith("P ")) {
    esp_bd_addr_t peer;
    if (headset::parseAddress(command.c_str() + 2, peer)) headset::connect(peer);
    else Serial.println("Use p AA:BB:CC:DD:EE:FF");
  } else if (!command.isEmpty()) {
    Serial.printf("p = JBL, s = scan for %s, p <MAC> = connect by address, a = retry audio\n",
                  VOICE_AGENT_HEADSET_NAME);
  }
}

void pollButton() {
  static bool raw = false;
  static bool pressed = false;
  static uint32_t changed = 0;
  const bool down = digitalRead(VOICE_AGENT_BUTTON_PIN) == LOW;
  const uint32_t now = millis();
  if (down != raw) {
    raw = down;
    changed = now;
  }
  if (pressed != raw && now - changed >= ButtonDebounceMs) {
    pressed = raw;
    if (pressed) voice.press();
    else voice.release();
  }
}

void reportHeap(const char *stage) {
  constexpr uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  Serial.printf("%s: %u bytes internal heap free, largest block %u\n", stage,
                static_cast<unsigned>(heap_caps_get_free_size(caps)),
                static_cast<unsigned>(heap_caps_get_largest_free_block(caps)));
}

}  // namespace

void setup() {
  Serial.begin(115200);
  Serial.setTimeout(25);
  pinMode(VOICE_AGENT_BUTTON_PIN, INPUT_PULLUP);
  if (!hfp_audio::begin(voice)) return;
  if (!btStartMode(BT_MODE_CLASSIC_BT)) {
    Serial.println("Bluetooth Classic start failed");
    return;
  }
  if (!check("Bluedroid init", esp_bluedroid_init()) || !check("Bluedroid enable", esp_bluedroid_enable())) return;
  btc_conf_hf_force_wbs = VOICE_AGENT_PREFER_WIDEBAND != 0;
  esp_bt_io_cap_t capability = ESP_BT_IO_CAP_NONE;
  bluetoothReady = check("GAP callback", esp_bt_gap_register_callback(headset::onGap)) &&
                   check("Pairing setup", esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &capability,
                                                                      sizeof(capability))) &&
                   check("Bluetooth name", esp_bt_gap_set_device_name("ESP32 Voice Agent")) &&
                   check("SCO path", esp_bredr_sco_datapath_set(ESP_SCO_DATA_PATH_HCI)) &&
                   check("HFP audio callbacks", hfp_audio::registerCallbacks()) &&
                   check("HFP callback", esp_hf_ag_register_callback(headset::onHfp)) &&
                   check("HFP init", esp_hf_ag_init());
  if (!bluetoothReady) return;
  reportHeap("Bluetooth initialized");
  Serial.printf("HFP preferred codec: %s\n", btc_conf_hf_force_wbs ? "mSBC" : "CVSD");
  headset::start();
}

void loop() {
  pollSerial();
  if (bluetoothReady) headset::poll();
  if (bluetoothReady && !agentStarted && hfp_audio::active()) {
    agentStarted = true;
    reportHeap("Hands-free connected");
    if (!voice.begin()) Serial.println("Could not start the voice agent network task");
    reportHeap("Wi-Fi initialized");
  }
  if (agentStarted) voice.pollWiFi();
  pollButton();
  delay(5);
}
