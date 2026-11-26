#include <Arduino.h>
#include "esp32-hal-alloc-bt-classic-mem.h"
#include "esp32-hal-bt.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_gap_bt_api.h"
#include "esp_hf_ag_api.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "../JblTone/MicLevel.h"
#include "VoiceReplay.h"

// The previously discovered JBL Charge 2+.
esp_bd_addr_t speaker = {0xB8, 0x69, 0xC2, 0x34, 0x86, 0x20};
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
MicLevel mic;
VoiceReplay voice;
StreamBufferHandle_t ring = nullptr;
esp_timer_handle_t timer = nullptr;
bool audio = false;
uint32_t lastReport = 0;
uint32_t txCalls = 0, txBytes = 0, txUnderruns = 0, timerCalls = 0;
uint32_t rxPeak = 0;

void incoming(const uint8_t *data, uint32_t len) {
  portENTER_CRITICAL(&mux);
  for (uint32_t i = 0; i + 1 < len; i += 2) {
    const int16_t sample = static_cast<int16_t>(static_cast<uint16_t>(data[i]) | (static_cast<uint16_t>(data[i + 1]) << 8));
    const int32_t value = sample;
    const uint32_t magnitude = value < 0 ? -value : value;
    if (magnitude > rxPeak) rxPeak = magnitude;
    mic.add(sample);
    voice.input(sample);
  }
  portEXIT_CRITICAL(&mux);
}
uint32_t outgoing(uint8_t *data, uint32_t len) {
  const bool available = ring && xStreamBufferBytesAvailable(ring) >= len;
  const uint32_t sent = available ? xStreamBufferReceive(ring, data, len, 0) : 0;
  portENTER_CRITICAL(&mux);
  ++txCalls;
  txBytes += sent;
  if (!sent) ++txUnderruns;
  portEXIT_CRITICAL(&mux);
  return sent;
}
void generate(void *) {
  portENTER_CRITICAL(&mux);
  ++timerCalls;
  portEXIT_CRITICAL(&mux);
  int16_t mono[30] = {};
  if (xStreamBufferSpacesAvailable(ring) >= sizeof(mono)) {
    portENTER_CRITICAL(&mux);
    for (size_t i = 0; i < 30; ++i) voice.next(mono[i]);
    portEXIT_CRITICAL(&mux);
    xStreamBufferSend(ring, mono, sizeof(mono), 0);
  }
  esp_hf_ag_outgoing_data_ready();
}
void hfp(esp_hf_cb_event_t event, esp_hf_cb_param_t *param) {
  if (event == ESP_HF_PROF_STATE_EVT) {
    Serial.printf("HFP profile state: %d\n", param->prof_stat.state);
  } else if (event == ESP_HF_CIND_RESPONSE_EVT) {
    // The speaker requests phone indicators during service-level setup.
    esp_err_t result = esp_hf_ag_cind_response(
        param->cind_rep.remote_addr, ESP_HF_CALL_STATUS_CALL_IN_PROGRESS,
        ESP_HF_CALL_SETUP_STATUS_IDLE, ESP_HF_NETWORK_STATE_AVAILABLE, 4,
        ESP_HF_ROAMING_STATUS_INACTIVE, 3, ESP_HF_CALL_HELD_STATUS_NONE);
    Serial.printf("HFP indicator response: %s\n", esp_err_to_name(result));
  } else if (event == ESP_HF_CONNECTION_STATE_EVT) {
    Serial.printf("HFP connection state: %d\n", param->conn_stat.state);
    if (param->conn_stat.state == ESP_HF_CONNECTION_STATE_SLC_CONNECTED) {
      // Simulate an active call so the speaker can enable its call audio path.
      Serial.printf("Active-call indicator: %s\n", esp_err_to_name(
          esp_hf_ag_ciev_report(speaker, ESP_HF_IND_TYPE_CALL, ESP_HF_CALL_STATUS_CALL_IN_PROGRESS)));
      Serial.printf("Audio request: %s\n", esp_err_to_name(esp_hf_ag_audio_connect(speaker)));
    }
  } else if (event == ESP_HF_AUDIO_STATE_EVT) {
    Serial.printf("Audio state: %d\n", param->audio_stat.state);
    const bool active = param->audio_stat.state == ESP_HF_AUDIO_STATE_CONNECTED;
    if (param->audio_stat.state == ESP_HF_AUDIO_STATE_CONNECTED_MSBC) {
      Serial.println("mSBC is not supported by this sketch");
      esp_hf_ag_audio_disconnect(speaker);
    }
    if (active && !audio) {
      xStreamBufferReset(ring);
      const esp_err_t result = esp_timer_start_periodic(timer, 3750);
      Serial.printf("Audio timer: %s\n", esp_err_to_name(result));
    } else if (!active && audio) esp_timer_stop(timer);
    portENTER_CRITICAL(&mux);
    audio = active;
    mic = {};
    voice.reset();
    portEXIT_CRITICAL(&mux);
  }
}
void gap(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param) {
  if (event == ESP_BT_GAP_CFM_REQ_EVT) esp_bt_gap_ssp_confirm_reply(param->cfm_req.bda, true);
  if (event == ESP_BT_GAP_PIN_REQ_EVT) {
    esp_bt_pin_code_t pin = {'0','0','0','0'};
    esp_bt_gap_pin_reply(param->pin_req.bda, true, 4, pin);
  }
  if (event == ESP_BT_GAP_AUTH_CMPL_EVT) Serial.printf("Pairing status: %d\n", param->auth_cmpl.stat);
}
bool check(const char *name, esp_err_t e) {
  if (e == ESP_OK) return true;
  Serial.printf("%s failed: %s\n", name, esp_err_to_name(e));
  return false;
}
void setup() {
  Serial.begin(115200);
  ring = xStreamBufferCreate(480, 1);
  esp_timer_create_args_t args = {};
  args.callback = generate;
  args.name = "sco_audio";
  if (!ring || !check("timer", esp_timer_create(&args, &timer))) return;
  if (!btStartMode(BT_MODE_CLASSIC_BT)) { Serial.println("Bluetooth start failed"); return; }
  if (!check("Bluedroid init", esp_bluedroid_init()) || !check("Bluedroid enable", esp_bluedroid_enable())) return;
  esp_bt_io_cap_t capability = ESP_BT_IO_CAP_NONE;
  if (!check("GAP callback", esp_bt_gap_register_callback(gap)) ||
      !check("pairing", esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &capability, sizeof(capability))) ||
      !check("name", esp_bt_gap_set_device_name("ESP32 JBL")) ||
      !check("SCO path", esp_bredr_sco_datapath_set(ESP_SCO_DATA_PATH_HCI)) ||
      !check("audio callbacks", esp_hf_ag_register_data_callback(incoming, outgoing)) ||
      !check("HFP callback", esp_hf_ag_register_callback(hfp)) ||
      !check("HFP init", esp_hf_ag_init())) return;
  Serial.println("Put JBL in pairing mode, then send p to connect.");
}
void loop() {
  if (Serial.available()) {
    char command = Serial.read();
    if (command == 'p' || command == 'P')
      Serial.printf("HFP connection request: %s\n", esp_err_to_name(esp_hf_ag_slc_connect(speaker)));
  }
  if (millis() - lastReport >= 1000) {
    lastReport = millis();
    MicLevel snapshot;
    bool active;
    VoiceReplay::State voiceState;
    uint32_t peak, calls, bytes, underruns, ticks;
    portENTER_CRITICAL(&mux);
    snapshot = mic;
    mic = {};
    active = audio;
    voiceState = voice.state();
    peak = rxPeak; rxPeak = 0;
    calls = txCalls; txCalls = 0;
    bytes = txBytes; txBytes = 0;
    underruns = txUnderruns; txUnderruns = 0;
    ticks = timerCalls; timerCalls = 0;
    portEXIT_CRITICAL(&mux);
    if (active && snapshot.samples()) Serial.printf("JBL mic: %.1f dBFS RMS (%lu samples)\n", snapshot.dbfs(), static_cast<unsigned long>(snapshot.samples()));
    else if (active) Serial.println("JBL mic: no audio samples");
    if (active) Serial.printf("Voice: %s\n", voiceState == VoiceReplay::Listening ? "listening" : voiceState == VoiceReplay::Recording ? "recording" : "playing");
    if (active) Serial.printf("Audio diagnostic: rx_peak=%lu tx_calls=%lu tx_bytes=%lu tx_underruns=%lu timer_ticks=%lu\n",
                              static_cast<unsigned long>(peak), static_cast<unsigned long>(calls),
                              static_cast<unsigned long>(bytes), static_cast<unsigned long>(underruns),
                              static_cast<unsigned long>(ticks));
  }
  delay(5);
}
