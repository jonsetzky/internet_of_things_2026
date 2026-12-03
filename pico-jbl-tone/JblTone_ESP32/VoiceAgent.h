#pragma once

#include <Arduino.h>
#include "AgentConfig.h"
#include "AgentPcm.h"

class WorkerClient;

class VoiceAgent {
 public:
  bool begin();
  void pollWiFi();
  void audioConnected(bool connected);
  void press();
  void release();
  void capture(const uint8_t *pcm, size_t size);
  void render(uint8_t *pcm, size_t size);

 private:
  static_assert(VOICE_AGENT_CAPTURE_FRAMES >= agent_pcm::ReplyFrames,
                "The shared PCM buffer must hold the full reply buffer");
  enum class Phase : uint8_t { Idle, Recording, Finishing, Reply };
  enum class CaptureError : uint8_t { None, Overflow, Format, Bluetooth };

  static void taskEntry(void *arg);
  void run();
  bool active();
  bool waitActive(uint32_t ms);
  bool uploadRecording(WorkerClient &worker, const char *session);
  bool fetchReply(WorkerClient &worker, const char *session);

  TaskHandle_t task_ = nullptr;
  portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
  Phase phase_ = Phase::Idle;
  CaptureError captureError_ = CaptureError::None;
  bool audioConnected_ = false;
  bool playing_ = false;
  bool replyComplete_ = false;
  bool wifiConnected_ = false;
  bool clockReported_ = false;
  uint32_t wifiAttempt_ = 0;
  // Recording and reply playback occur in different phases.
  agent_pcm::Fifo<VOICE_AGENT_CAPTURE_FRAMES * agent_pcm::FrameBytes> pcm_;
  uint8_t transfer_[agent_pcm::ReplyFrames * agent_pcm::FrameBytes];
};
