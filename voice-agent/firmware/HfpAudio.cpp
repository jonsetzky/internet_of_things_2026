#include "HfpAudio.h"

#include <Arduino.h>
#include "esp_timer.h"
#include "freertos/stream_buffer.h"
#include "Check.h"
#include "VoiceAgent.h"

// IDF 6.1 keeps the PCM callbacks used by Espressif's HFP AG example.
extern "C" esp_err_t esp_hf_ag_register_data_callback(void (*receive)(const uint8_t *, uint32_t),
                                                      uint32_t (*send)(uint8_t *, uint32_t));
extern "C" void esp_hf_ag_outgoing_data_ready(void);

namespace {

constexpr size_t TickSamples = 30;
constexpr uint32_t AudioTickUs = 3750;

VoiceAgent *voice = nullptr;
portMUX_TYPE audioMux = portMUX_INITIALIZER_UNLOCKED;
StreamBufferHandle_t sco = nullptr;
esp_timer_handle_t audioTimer = nullptr;
bool audio = false;
bool wideband = false;
bool halfSample = false;
int16_t previousSample = 0;

int16_t sampleAt(const uint8_t *pcm) {
  return static_cast<int16_t>(static_cast<uint16_t>(pcm[0]) | (static_cast<uint16_t>(pcm[1]) << 8));
}

void incoming(const uint8_t *data, uint32_t size) {
  portENTER_CRITICAL(&audioMux);
  const bool wide = wideband;
  portEXIT_CRITICAL(&audioMux);
  if (!wide || size % sizeof(int16_t)) {
    voice->capture(data, size);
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
      } else {
        previousSample = sample;
      }
      halfSample = !halfSample;
    }
    portEXIT_CRITICAL(&audioMux);
    if (written) voice->capture(reinterpret_cast<const uint8_t *>(mono), written * sizeof(int16_t));
  }
}

uint32_t outgoing(uint8_t *data, uint32_t size) {
  if (xStreamBufferBytesAvailable(sco) >= size) return xStreamBufferReceive(sco, data, size, 0);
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
    voice->render(reinterpret_cast<uint8_t *>(mono), sizeof(mono));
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

}  // namespace

namespace hfp_audio {

bool begin(VoiceAgent &agent) {
  voice = &agent;
  sco = xStreamBufferCreate(960, 1);
  esp_timer_create_args_t args = {};
  args.callback = generate;
  args.name = "sco_audio";
  return sco && check("Create SCO timer", esp_timer_create(&args, &audioTimer));
}

esp_err_t registerCallbacks() { return esp_hf_ag_register_data_callback(incoming, outgoing); }

void setState(esp_hf_audio_state_t state) {
  const bool wide = state == ESP_HF_AUDIO_STATE_CONNECTED_MSBC;
  const bool active = wide || state == ESP_HF_AUDIO_STATE_CONNECTED;
  portENTER_CRITICAL(&audioMux);
  const bool previous = audio;
  const bool changed = previous != active || (active && wideband != wide);
  portEXIT_CRITICAL(&audioMux);
  if (!changed) return;

  if (previous) esp_timer_stop(audioTimer);
  voice->audioConnected(false);
  xStreamBufferReset(sco);
  portENTER_CRITICAL(&audioMux);
  audio = active;
  wideband = wide;
  halfSample = false;
  portEXIT_CRITICAL(&audioMux);

  if (active && check("Start SCO audio timer", esp_timer_start_periodic(audioTimer, AudioTickUs))) {
    voice->audioConnected(true);
    Serial.printf("Hands-free audio ready (%s). Hold BOOT to talk.\n", wide ? "mSBC, 16 kHz" : "CVSD, 8 kHz");
  } else {
    portENTER_CRITICAL(&audioMux);
    audio = false;
    portEXIT_CRITICAL(&audioMux);
  }
}

bool active() {
  portENTER_CRITICAL(&audioMux);
  const bool connected = audio;
  portEXIT_CRITICAL(&audioMux);
  return connected;
}

}  // namespace hfp_audio
