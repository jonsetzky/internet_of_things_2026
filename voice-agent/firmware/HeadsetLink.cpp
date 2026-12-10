#include "HeadsetLink.h"

#include <Arduino.h>
#include <ctype.h>
#include "AgentConfig.h"
#include "Check.h"
#include "HfpAudio.h"

namespace {

constexpr uint32_t CallIndicatorDelayMs = 350;
constexpr uint32_t AudioRequestDelayMs = 250;
constexpr uint32_t AudioRetryDelayMs = 900;
constexpr uint32_t AudioConnectTimeoutMs = 6000;
constexpr uint32_t StartupChoiceMs = 2000;
constexpr uint32_t HeadsetSearchIntervalMs = 15000;
constexpr uint8_t MaxAudioAttempts = 3;
constexpr char HeadsetName[] = VOICE_AGENT_HEADSET_NAME;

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

void chooseHeadset(bool preferKnown) {
  startupChoicePending = false;
  manualConnectPending = false;
  autoHeadset = true;
  tryKnownHeadset = preferKnown;
  nextHeadsetAttempt = millis();
}

void pollHeadset() {
  const uint32_t now = millis();
  if (startupChoicePending && now - startupChoiceAt >= StartupChoiceMs) {
    Serial.printf("Selecting %s by default\n", HeadsetName);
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

}  // namespace

namespace headset {

void onHfp(esp_hf_cb_event_t event, esp_hf_cb_param_t *param) {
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
      hfp_audio::setState(ESP_HF_AUDIO_STATE_DISCONNECTED);
    }
  } else if (event == ESP_HF_AUDIO_STATE_EVT) {
    Serial.printf("HFP audio state: %d\n", param->audio_stat.state);
    updateScoState(param->audio_stat.state);
    hfp_audio::setState(param->audio_stat.state);
  } else if (event == ESP_HF_BCS_RESPONSE_EVT) {
    Serial.printf("HFP negotiated codec: %d\n", param->bcs_rep.mode);
  }
}

void onGap(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param) {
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
    if (wasScanning && !found) Serial.printf("%s not found. Put it in Bluetooth pairing mode.\n", HeadsetName);
  }
}

void start() {
  knownHeadsetSet = parseAddress(VOICE_AGENT_HEADSET_ADDRESS, knownHeadset);
  Serial.printf("Send p for JBL, s to scan, or p <MAC>. Defaulting to %s in two seconds.\n", HeadsetName);
  startupChoiceAt = millis();
}

void poll() {
  pollHeadset();
  pollSco();
}

void scan() { chooseHeadset(false); }

void connect(const esp_bd_addr_t &peer) {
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

void retryAudio() {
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

}  // namespace headset
