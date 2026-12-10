#include "../VoiceReplay/VoiceReplay.h"
#include <cassert>
#include <cstdio>
int main() {
  VoiceReplay voice;
  for (int i=0;i<800;i++) voice.input(0);
  assert(voice.state() == VoiceReplay::Listening);
  for (int i=0;i<800;i++) voice.input(50);
  assert(voice.state() == VoiceReplay::Listening);
  for (int i=0;i<800;i++) voice.input(1000);
  assert(voice.state() == VoiceReplay::Recording);
  for (int i=0;i<7999;i++) voice.input(2345);
  assert(voice.state() == VoiceReplay::Recording);
  voice.input(2345);
  assert(voice.state() == VoiceReplay::Playing);
  for (int i=0;i<8000;i++) { int16_t v=0; assert(voice.next(v)); assert(v==2345); voice.input(9999); }
  assert(voice.state() == VoiceReplay::Listening);
  int16_t v; assert(!voice.next(v));
  voice.reset(); assert(voice.state() == VoiceReplay::Listening);
  std::puts("Voice trigger, one second recording, replay, suppression passed");
}
