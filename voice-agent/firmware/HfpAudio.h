#pragma once

#include "esp_err.h"
#include "esp_hf_ag_api.h"

class VoiceAgent;

// PCM path between the HFP SCO link and the voice agent. Converts 16 kHz mSBC
// audio to and from the agent's 8 kHz format.
namespace hfp_audio {

// Creates the outgoing buffer and the playback timer.
bool begin(VoiceAgent &voice);
esp_err_t registerCallbacks();
// Starts or stops the audio path for a new HFP audio state.
void setState(esp_hf_audio_state_t state);
bool active();

}  // namespace hfp_audio
