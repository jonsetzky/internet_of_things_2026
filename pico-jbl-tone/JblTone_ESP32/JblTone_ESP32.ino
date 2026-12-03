#include <Arduino.h>
#include <ctype.h>
#include "esp32-hal-alloc-bt-classic-mem.h"
#include "esp32-hal-bt.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_gap_bt_api.h"
#include "esp_hf_ag_api.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/stream_buffer.h"
#include "../JblTone/MicLevel.h"
#include "VoiceAgent.h"

#if !defined(CONFIG_IDF_TARGET_ESP32)
#error This sketch uses Bluetooth Classic HFP and requires the original ESP32.
#endif

// IDF 6.1 keeps the PCM callbacks used by Espressif's HFP AG example.
extern "C" esp_err_t esp_hf_ag_register_data_callback(void (*receive)(const uint8_t *, uint32_t),
                                                      uint32_t (*send)(uint8_t *, uint32_t));
extern "C" void esp_hf_ag_outgoing_data_ready(void);
// IDF 6.1's BTC uses this preference when the headset advertises its HFP codecs.
extern "C" uint8_t btc_conf_hf_force_wbs;

namespace {

constexpr uint32_t ButtonDebounceMs = 25;
constexpr size_t TickSamples = 30;
constexpr uint32_t AudioTickUs = 3750;
constexpr uint32_t CallIndicatorDelayMs = 350;
constexpr uint32_t AudioRequestDelayMs = 250;
constexpr uint32_t AudioRetryDelayMs = 900;
constexpr uint32_t AudioConnectTimeoutMs = 6000;
constexpr uint32_t StartupChoiceMs = 2000;
constexpr uint32_t HeadsetSearchIntervalMs = 15000;
constexpr uint8_t MaxAudioAttempts = 3;
constexpr char HeadsetName[] = "Arctis Nova 5";
const esp_bd_addr_t JblAddress = {0xB8, 0x69, 0xC2, 0x34, 0x86, 0x20};

VoiceAgent voice;
MicLevel mic;
portMUX_TYPE audioMux = portMUX_INITIALIZER_UNLOCKED;
StreamBufferHandle_t sco = nullptr;
esp_timer_handle_t audioTimer = nullptr;
bool audio = false;
bool wideband = false;
bool halfSample = false;
int16_t previousSample = 0;
bool bluetoothReady = false;
bool agentStarted = false;
uint32_t underruns = 0;

portMUX_TYPE peerMux = portMUX_INITIALIZER_UNLOCKED;
esp_bd_addr_t target;
esp_bd_addr_t foundHeadset;
bool targetSet = false;
bool scanning = false;
bool headsetFound = false;
bool hfpConnecting = false;

bool startupChoicePending = true;
uint32_t startupChoiceAt = 0;
bool autoHeadset = false;
bool tryKnownHeadset = false;
uint32_t nextHeadsetAttempt = 0;
bool knownHeadsetSet = false;
esp_bd_addr_t knownHeadset;
bool manualConnectPending = false;
esp_bd_addr_t manualPeer;

enum class ScoStep : uint8_t { Idle, AnnounceCall, Connect, Connecting, Ready, EndCall };
esp_bd_addr_t hfpPeer;
bool hfpService = false;
bool callAnnounced = false;
ScoStep scoStep = ScoStep::Idle;
uint8_t audioAttempts = 0;
uint32_t scoDue = 0;

bool check(const char *action, esp_err_t result) {
  if (result == ESP_OK) return true;
  Serial.printf("%s: %s\n", action, esp_err_to_name(result));
  return false;
}

int16_t sampleAt(const uint8_t *pcm) {
  return static_cast<int16_t>(static_cast<uint16_t>(pcm[0]) | (static_cast<uint16_t>(pcm[1]) << 8));
}

void incoming(const uint8_t *data, uint32_t size) {
  portENTER_CRITICAL(&audioMux);
  const bool wide = wideband;
  if (!wide) {
    for (uint32_t i = 0; i + 1 < size; i += 2) mic.add(sampleAt(data + i));
  }
  portEXIT_CRITICAL(&audioMux);
  if (!wide || size % sizeof(int16_t)) {
    voice.capture(data, size);
    return;
  }

  // Wideband HFP delivers decoded 16 kHz PCM. Average adjacent samples for the 8 kHz API.
  uint32_t offset = 0;
  while (offset < size) {
    int16_t mono[120];
    size_t written = 0;
    portENTER_CRITICAL(&audioMux);
    while (offset < size && written < sizeof(mono) / sizeof(mono[0])) {
      const int16_t sample = sampleAt(data + offset);
      offset += sizeof(int16_t);
      if (halfSample) {
        const int16_t averaged = (static_cast<int32_t>(previousSample) + sample) / 2;
        mono[written++] = averaged;
        mic.add(averaged);
      } else {
        previousSample = sample;
      }
      halfSample = !halfSample;
    }
    portEXIT_CRITICAL(&audioMux);
    if (written) voice.capture(reinterpret_cast<const uint8_t *>(mono), written * sizeof(int16_t));
  }
}

uint32_t outgoing(uint8_t *data, uint32_t size) {
  if (xStreamBufferBytesAvailable(sco) >= size) return xStreamBufferReceive(sco, data, size, 0);
  portENTER_CRITICAL(&audioMux);
  ++underruns;
  portEXIT_CRITICAL(&audioMux);
  return 0;
}

void generate(void *) {
  portENTER_CRITICAL(&audioMux);
  const bool active = audio;
  const bool wide = wideband;
  portEXIT_CRITICAL(&audioMux);
  if (!active) return;

  int16_t mono[TickSamples];
  const size_t size = wide ? 2 * sizeof(mono) : sizeof(mono);
  if (xStreamBufferSpacesAvailable(sco) >= size) {
    voice.render(reinterpret_cast<uint8_t *>(mono), sizeof(mono));
    if (wide) {
      int16_t expanded[2 * TickSamples];
      for (size_t i = 0; i < TickSamples; ++i) expanded[2 * i] = expanded[2 * i + 1] = mono[i];
      xStreamBufferSend(sco, expanded, size, 0);
    } else {
      xStreamBufferSend(sco, mono, size, 0);
    }
  }
  const size_t packetBytes = wide ? 4 * sizeof(mono) : sizeof(mono);
  if (xStreamBufferBytesAvailable(sco) >= packetBytes) esp_hf_ag_outgoing_data_ready();
}

void setAudio(esp_hf_audio_state_t state) {
  const bool wide = state == ESP_HF_AUDIO_STATE_CONNECTED_MSBC;
  const bool active = wide || state == ESP_HF_AUDIO_STATE_CONNECTED;
  portENTER_CRITICAL(&audioMux);
  const bool previous = audio;
  const bool changed = previous != active || (active && wideband != wide);
  portEXIT_CRITICAL(&audioMux);
  if (!changed) return;

  if (previous) esp_timer_stop(audioTimer);
  voice.audioConnected(false);
  xStreamBufferReset(sco);
  portENTER_CRITICAL(&audioMux);
  audio = active;
  wideband = wide;
  halfSample = false;
  mic = {};
  portEXIT_CRITICAL(&audioMux);

  if (active && check("Start SCO audio timer", esp_timer_start_periodic(audioTimer, AudioTickUs))) {
    voice.audioConnected(true);
    Serial.printf("Hands-free audio ready (%s). Hold BOOT to talk.\n", wide ? "mSBC, 16 kHz" : "CVSD, 8 kHz");
  } else {
    portENTER_CRITICAL(&audioMux);
    audio = false;
    portEXIT_CRITICAL(&audioMux);
  }
}

void updateScoState(esp_hf_audio_state_t state) {
  const uint32_t now = millis();
  portENTER_CRITICAL(&peerMux);
  if (state == ESP_HF_AUDIO_STATE_CONNECTED || state == ESP_HF_AUDIO_STATE_CONNECTED_MSBC) {
    scoStep = ScoStep::Ready;
  } else if (state == ESP_HF_AUDIO_STATE_CONNECTING && scoStep == ScoStep::Connect) {
    scoStep = ScoStep::Connecting;
    scoDue = now + AudioConnectTimeoutMs;
  } else if (state == ESP_HF_AUDIO_STATE_DISCONNECTED) {
    if (scoStep == ScoStep::Connecting && audioAttempts < MaxAudioAttempts) {
      scoStep = ScoStep::Connect;
      scoDue = now + AudioRetryDelayMs;
    } else if (scoStep == ScoStep::Connecting || scoStep == ScoStep::Ready) {
      scoStep = ScoStep::EndCall;
      scoDue = now;
    }
  }
  portEXIT_CRITICAL(&peerMux);
}

void hfp(esp_hf_cb_event_t event, esp_hf_cb_param_t *param) {
  if (event == ESP_HF_PROF_STATE_EVT) {
    Serial.printf("HFP profile state: %d\n", param->prof_stat.state);
  } else if (event == ESP_HF_CIND_RESPONSE_EVT) {
    portENTER_CRITICAL(&peerMux);
    const bool active = callAnnounced;
    portEXIT_CRITICAL(&peerMux);
    check("HFP indicators", esp_hf_ag_cind_response(
        param->cind_rep.remote_addr, active ? ESP_HF_CALL_STATUS_CALL_IN_PROGRESS : ESP_HF_CALL_STATUS_NO_CALLS,
        ESP_HF_CALL_SETUP_STATUS_IDLE, ESP_HF_NETWORK_STATE_AVAILABLE, 4,
        ESP_HF_ROAMING_STATUS_INACTIVE, 3, ESP_HF_CALL_HELD_STATUS_NONE));
  } else if (event == ESP_HF_CONNECTION_STATE_EVT) {
    Serial.printf("HFP connection state: %d\n", param->conn_stat.state);
    if (param->conn_stat.state == ESP_HF_CONNECTION_STATE_SLC_CONNECTED) {
      portENTER_CRITICAL(&peerMux);
      memcpy(hfpPeer, param->conn_stat.remote_bda, sizeof(hfpPeer));
      hfpConnecting = false;
      hfpService = true;
      callAnnounced = false;
      audioAttempts = 0;
      scoStep = ScoStep::AnnounceCall;
      scoDue = millis() + CallIndicatorDelayMs;
      portEXIT_CRITICAL(&peerMux);
      Serial.printf("HFP control ready (peer features 0x%lX)\n",
                    static_cast<unsigned long>(param->conn_stat.peer_feat));
    } else if (param->conn_stat.state == ESP_HF_CONNECTION_STATE_DISCONNECTED) {
      portENTER_CRITICAL(&peerMux);
      hfpConnecting = false;
      hfpService = callAnnounced = false;
      scoStep = ScoStep::Idle;
      portEXIT_CRITICAL(&peerMux);
      setAudio(ESP_HF_AUDIO_STATE_DISCONNECTED);
    }
  } else if (event == ESP_HF_AUDIO_STATE_EVT) {
    Serial.printf("HFP audio state: %d\n", param->audio_stat.state);
    updateScoState(param->audio_stat.state);
    setAudio(param->audio_stat.state);
  } else if (event == ESP_HF_BCS_RESPONSE_EVT) {
    Serial.printf("HFP negotiated codec: %d\n", param->bcs_rep.mode);
  }
}

void pollSco() {
  const uint32_t now = millis();
  esp_bd_addr_t peer;
  ScoStep action = ScoStep::Idle;
  uint8_t attempt = 0;
  portENTER_CRITICAL(&peerMux);
  if (hfpService && static_cast<int32_t>(now - scoDue) >= 0) {
    action = scoStep;
    memcpy(peer, hfpPeer, sizeof(peer));
    switch (action) {
      case ScoStep::AnnounceCall:
        callAnnounced = true;
        scoStep = ScoStep::Connect;
        scoDue = now + AudioRequestDelayMs;
        break;
      case ScoStep::Connect:
        attempt = ++audioAttempts;
        scoStep = ScoStep::Connecting;
        scoDue = now + AudioConnectTimeoutMs;
        break;
      case ScoStep::Connecting:
        scoStep = ScoStep::EndCall;
        scoDue = now;
        break;
      case ScoStep::EndCall:
        callAnnounced = false;
        scoStep = ScoStep::Idle;
        break;
      default:
        action = ScoStep::Idle;
        break;
    }
  }
  portEXIT_CRITICAL(&peerMux);

  if (action == ScoStep::AnnounceCall) {
    check("Active call indicator", esp_hf_ag_ciev_report(peer, ESP_HF_IND_TYPE_CALL,
                                                         ESP_HF_CALL_STATUS_CALL_IN_PROGRESS));
  } else if (action == ScoStep::Connect) {
    Serial.printf("Requesting hands-free audio (%u/%u)\n", static_cast<unsigned>(attempt),
                  static_cast<unsigned>(MaxAudioAttempts));
    if (!check("Request SCO audio", esp_hf_ag_audio_connect(peer))) {
      updateScoState(ESP_HF_AUDIO_STATE_DISCONNECTED);
    }
  } else if (action == ScoStep::Connecting) {
    Serial.println("Hands-free audio setup timed out; send a to retry");
    check("Close timed-out SCO link", esp_hf_ag_audio_disconnect(peer));
  } else if (action == ScoStep::EndCall) {
    check("Idle call indicator", esp_hf_ag_ciev_report(peer, ESP_HF_IND_TYPE_CALL, ESP_HF_CALL_STATUS_NO_CALLS));
  }
}

void retrySco() {
  portENTER_CRITICAL(&peerMux);
  const bool connected = hfpService;
  const bool idle = scoStep == ScoStep::Idle;
  if (connected && idle) {
    audioAttempts = 0;
    scoStep = ScoStep::AnnounceCall;
    scoDue = millis();
  }
  portEXIT_CRITICAL(&peerMux);
  if (!connected) Serial.println("Connect a headset before retrying audio");
  else if (!idle) Serial.println("Hands-free audio is already connected or connecting");
}

bool selectedPeer(const uint8_t *address) {
  portENTER_CRITICAL(&peerMux);
  const bool match = targetSet && memcmp(target, address, sizeof(target)) == 0;
  portEXIT_CRITICAL(&peerMux);
  return match;
}

void connectTo(const uint8_t *address) {
  esp_bd_addr_t peer;
  memcpy(peer, address, sizeof(peer));
  portENTER_CRITICAL(&peerMux);
  memcpy(target, peer, sizeof(target));
  targetSet = true;
  hfpConnecting = true;
  portEXIT_CRITICAL(&peerMux);
  Serial.printf("Connecting HFP to %02X:%02X:%02X:%02X:%02X:%02X\n",
                peer[0], peer[1], peer[2], peer[3], peer[4], peer[5]);
  if (!check("HFP connection request", esp_hf_ag_slc_connect(peer))) {
    portENTER_CRITICAL(&peerMux);
    hfpConnecting = false;
    portEXIT_CRITICAL(&peerMux);
  }
}

void discoveryResult(const esp_bt_gap_cb_param_t::disc_res_param &result) {
  char name[ESP_BT_GAP_MAX_BDNAME_LEN + 1] = {};
  for (int i = 0; i < result.num_prop; ++i) {
    const auto &property = result.prop[i];
    if (property.type == ESP_BT_GAP_DEV_PROP_BDNAME && property.len > 0) {
      const size_t length = min(static_cast<size_t>(property.len), sizeof(name) - 1);
      memcpy(name, property.val, length);
      break;
    }
    if (property.type == ESP_BT_GAP_DEV_PROP_EIR) {
      uint8_t length = 0;
      auto *eir = static_cast<uint8_t *>(property.val);
      const auto *label = esp_bt_gap_resolve_eir_data(eir, ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME, &length);
      if (!label) label = esp_bt_gap_resolve_eir_data(eir, ESP_BT_EIR_TYPE_SHORT_LOCAL_NAME, &length);
      if (label) memcpy(name, label, min(static_cast<size_t>(length), sizeof(name) - 1));
    }
  }
  if (!name[0]) return;
  Serial.printf("Bluetooth: %s %02X:%02X:%02X:%02X:%02X:%02X\n", name, result.bda[0], result.bda[1],
                result.bda[2], result.bda[3], result.bda[4], result.bda[5]);
  if (!strstr(name, HeadsetName)) return;

  portENTER_CRITICAL(&peerMux);
  const bool match = scanning && !headsetFound;
  if (match) {
    memcpy(foundHeadset, result.bda, sizeof(foundHeadset));
    headsetFound = true;
  }
  portEXIT_CRITICAL(&peerMux);
  if (match) check("Finish Bluetooth scan", esp_bt_gap_cancel_discovery());
}

void gap(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param) {
  if (event == ESP_BT_GAP_CFM_REQ_EVT) {
    esp_bt_gap_ssp_confirm_reply(param->cfm_req.bda, selectedPeer(param->cfm_req.bda));
  } else if (event == ESP_BT_GAP_PIN_REQ_EVT) {
    esp_bt_pin_code_t pin = {'0', '0', '0', '0'};
    const bool accept = selectedPeer(param->pin_req.bda) && !param->pin_req.min_16_digit;
    esp_bt_gap_pin_reply(param->pin_req.bda, accept, accept ? 4 : 0, pin);
  } else if (event == ESP_BT_GAP_AUTH_CMPL_EVT) {
    Serial.printf("Bluetooth pairing status: %d\n", param->auth_cmpl.stat);
  } else if (event == ESP_BT_GAP_DISC_RES_EVT) {
    discoveryResult(param->disc_res);
  } else if (event == ESP_BT_GAP_DISC_STATE_CHANGED_EVT &&
             param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STOPPED) {
    portENTER_CRITICAL(&peerMux);
    const bool wasScanning = scanning;
    const bool found = headsetFound;
    scanning = false;
    portEXIT_CRITICAL(&peerMux);
    if (wasScanning && !found) Serial.println("Arctis Nova 5 not found. Put it in Bluetooth pairing mode.");
  }
}

void scanForHeadset() {
  portENTER_CRITICAL(&peerMux);
  const bool alreadyScanning = scanning;
  if (!alreadyScanning) {
    scanning = true;
    headsetFound = false;
  }
  portEXIT_CRITICAL(&peerMux);
  if (alreadyScanning) return;

  Serial.printf("Looking for %s in Bluetooth pairing mode\n", HeadsetName);
  if (!check("Bluetooth scan", esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, 8, 0))) {
    portENTER_CRITICAL(&peerMux);
    scanning = false;
    portEXIT_CRITICAL(&peerMux);
  }
}

bool parseAddress(const char *text, esp_bd_addr_t &address) {
  if (strlen(text) != 17) return false;
  for (size_t i = 0; i < sizeof(address); ++i) {
    const char *part = text + i * 3;
    if (!isxdigit(static_cast<unsigned char>(part[0])) || !isxdigit(static_cast<unsigned char>(part[1])) ||
        (i + 1 < sizeof(address) && part[2] != ':')) return false;
    const char hex[] = {part[0], part[1], '\0'};
    address[i] = strtoul(hex, nullptr, 16);
  }
  return true;
}

void chooseHeadset(bool preferKnown) {
  startupChoicePending = false;
  manualConnectPending = false;
  autoHeadset = true;
  tryKnownHeadset = preferKnown;
  nextHeadsetAttempt = millis();
}

void chooseManualPeer(const esp_bd_addr_t &peer) {
  startupChoicePending = false;
  autoHeadset = false;
  manualConnectPending = true;
  memcpy(manualPeer, peer, sizeof(manualPeer));
  portENTER_CRITICAL(&peerMux);
  const bool cancelScan = scanning;
  headsetFound = false;
  portEXIT_CRITICAL(&peerMux);
  if (cancelScan) check("Cancel Bluetooth scan", esp_bt_gap_cancel_discovery());
}

void pollHeadset() {
  const uint32_t now = millis();
  if (startupChoicePending && now - startupChoiceAt >= StartupChoiceMs) {
    Serial.println("Selecting Arctis Nova 5 by default");
    chooseHeadset(true);
  }
  if (!autoHeadset && !manualConnectPending) return;

  portENTER_CRITICAL(&peerMux);
  const bool scanActive = scanning;
  const bool connected = hfpService;
  const bool connecting = hfpConnecting;
  const bool found = headsetFound && !scanActive && autoHeadset;
  if (found) {
    memcpy(knownHeadset, foundHeadset, sizeof(knownHeadset));
    headsetFound = false;
  }
  portEXIT_CRITICAL(&peerMux);
  if (scanActive) return;

  if (manualConnectPending) {
    manualConnectPending = false;
    connectTo(manualPeer);
  } else if (connected) {
    tryKnownHeadset = true;
    nextHeadsetAttempt = now;
  } else if (!connecting) {
    if (found) {
      knownHeadsetSet = true;
      connectTo(knownHeadset);
    } else if (static_cast<int32_t>(now - nextHeadsetAttempt) >= 0) {
      if (tryKnownHeadset && knownHeadsetSet) {
        tryKnownHeadset = false;
        connectTo(knownHeadset);
      } else {
        tryKnownHeadset = true;
        nextHeadsetAttempt = now + HeadsetSearchIntervalMs;
        scanForHeadset();
      }
    }
  }
}

void pollSerial() {
  if (!bluetoothReady || !Serial.available()) return;
  String command = Serial.readStringUntil('\n');
  command.trim();
  if (command.equalsIgnoreCase("p")) {
    chooseManualPeer(JblAddress);
  } else if (command.equalsIgnoreCase("s")) {
    chooseHeadset(false);
  } else if (command.equalsIgnoreCase("a")) {
    retrySco();
  } else if (command.startsWith("p ") || command.startsWith("P ")) {
    esp_bd_addr_t peer;
    if (parseAddress(command.c_str() + 2, peer)) chooseManualPeer(peer);
    else Serial.println("Use p AA:BB:CC:DD:EE:FF");
  } else if (!command.isEmpty()) {
    Serial.println("p = JBL, s = scan for Arctis Nova 5, p <MAC> = connect by address, a = retry audio");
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

void reportMic() {
  static uint32_t lastReport = 0;
  if (millis() - lastReport < 1000) return;
  lastReport = millis();
  portENTER_CRITICAL(&audioMux);
  const MicLevel snapshot = mic;
  const bool active = audio;
  const uint32_t emptyPackets = underruns;
  mic = {};
  underruns = 0;
  portEXIT_CRITICAL(&audioMux);
  if (active && snapshot.samples()) {
    Serial.printf("Mic %.1f dBFS, %lu samples, %lu empty SCO requests\n", snapshot.dbfs(),
                  static_cast<unsigned long>(snapshot.samples()), static_cast<unsigned long>(emptyPackets));
  } else if (active) {
    Serial.println("Hands-free audio connected; no mic samples received");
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
  sco = xStreamBufferCreate(960, 1);
  esp_timer_create_args_t args = {};
  args.callback = generate;
  args.name = "sco_audio";
  if (!sco || !check("Create SCO timer", esp_timer_create(&args, &audioTimer))) return;
  if (!btStartMode(BT_MODE_CLASSIC_BT)) {
    Serial.println("Bluetooth Classic start failed");
    return;
  }
  if (!check("Bluedroid init", esp_bluedroid_init()) || !check("Bluedroid enable", esp_bluedroid_enable())) return;
  btc_conf_hf_force_wbs = VOICE_AGENT_PREFER_WIDEBAND != 0;
  esp_bt_io_cap_t capability = ESP_BT_IO_CAP_NONE;
  bluetoothReady = check("GAP callback", esp_bt_gap_register_callback(gap)) &&
                   check("Pairing setup", esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &capability,
                                                                      sizeof(capability))) &&
                   check("Bluetooth name", esp_bt_gap_set_device_name("ESP32 Voice Agent")) &&
                   check("SCO path", esp_bredr_sco_datapath_set(ESP_SCO_DATA_PATH_HCI)) &&
                   check("HFP audio callbacks", esp_hf_ag_register_data_callback(incoming, outgoing)) &&
                   check("HFP callback", esp_hf_ag_register_callback(hfp)) &&
                   check("HFP init", esp_hf_ag_init());
  if (!bluetoothReady) return;
  reportHeap("Bluetooth initialized");
  Serial.printf("HFP preferred codec: %s\n", btc_conf_hf_force_wbs ? "mSBC" : "CVSD");
  knownHeadsetSet = parseAddress(VOICE_AGENT_HEADSET_ADDRESS, knownHeadset);
  Serial.println("Send p for JBL, s to scan, or p <MAC>. Defaulting to Arctis Nova 5 in two seconds.");
  startupChoiceAt = millis();
}

void loop() {
  pollSerial();
  if (bluetoothReady) {
    pollHeadset();
    pollSco();
  }
  if (bluetoothReady && !agentStarted) {
    portENTER_CRITICAL(&audioMux);
    const bool connected = audio;
    portEXIT_CRITICAL(&audioMux);
    if (connected) {
      agentStarted = true;
      reportHeap("Hands-free connected");
      if (!voice.begin()) Serial.println("Could not start the voice agent network task");
      reportHeap("Wi-Fi initialized");
    }
  }
  if (agentStarted) voice.pollWiFi();
  pollButton();
  reportMic();
  delay(5);
}
