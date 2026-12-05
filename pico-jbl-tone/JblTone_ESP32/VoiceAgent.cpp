#include "VoiceAgent.h"
#include "AgentTls.h"

#include <HTTPClient.h>
#include <WiFi.h>
#include <errno.h>
#include <limits.h>
#include <time.h>
#include "esp_random.h"

using namespace agent_pcm;

namespace {

constexpr uint32_t ReadyPollMs = 5000;
constexpr uint32_t IdleConnectionCheckMs = 1000;
constexpr uint32_t IdleConnectRetryMs = 5000;
constexpr uint32_t WiFiRetryMs = 20000;
constexpr uint16_t FirstFetchTimeoutMs = 60000;
constexpr uint16_t FrameTimeoutMs = 15000;
constexpr size_t ReplyBytes = ReplyFrames * FrameBytes;

bool clockReady() { return time(nullptr) >= 1700000000; }

void makeSession(char (&session)[37]) {
  uint8_t bytes[16];
  esp_fill_random(bytes, sizeof(bytes));
  bytes[6] = (bytes[6] & 0x0f) | 0x40;
  bytes[8] = (bytes[8] & 0x3f) | 0x80;
  snprintf(session, sizeof(session), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
           bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7],
           bytes[8], bytes[9], bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);
}

bool headerNumber(const String &value, int &result) {
  if (value.isEmpty()) return false;
  char *end;
  errno = 0;
  const long parsed = strtol(value.c_str(), &end, 10);
  if (errno == ERANGE || *end != '\0' || parsed < -1 || parsed >= INT_MAX) return false;
  result = static_cast<int>(parsed);
  return true;
}

class ResponseBody : public Stream {
 public:
  ResponseBody(uint8_t *bytes, size_t capacity) : bytes_(bytes), capacity_(capacity) {}

  size_t write(uint8_t byte) override { return write(&byte, 1); }
  size_t write(const uint8_t *data, size_t length) override {
    if (length > capacity_ - size) {
      overflow = true;
      return 0;
    }
    if (bytes_) memcpy(bytes_ + size, data, length);
    size += length;
    return length;
  }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }

  size_t size = 0;
  bool overflow = false;

 private:
  uint8_t *bytes_;
  size_t capacity_;
};

enum class RequestResult { Ok, Retry, Fatal };

struct ReplyBatch {
  bool ready = false;
  int last = -1;
  int count = 0;
  size_t bytes = 0;
};

}  // namespace

class WorkerClient {
 public:
  explicit WorkerClient(uint8_t *body) : body_(body) {}

  bool connected() {
    if (!tls_.connected()) return false;
    // Process TLS close notifications that arrive before the TCP socket closes.
    tls_.available();
    return tls_.connected();
  }

  bool connect() {
    if (!http_.begin(tls_, VOICE_AGENT_URL)) return false;
    http_.setReuse(true);
    http_.setConnectTimeout(8000);
    return http_.open();
  }

  RequestResult upload(const char *session, int frame, uint8_t *pcm, size_t size) {
    return request(true, session, frame, 0, pcm, size, false, nullptr);
  }

  RequestResult fetch(const char *session, int frame, size_t count, bool first, ReplyBatch &reply) {
    return request(false, session, frame, count, nullptr, 0, first, &reply);
  }

 private:
  RequestResult request(bool posting, const char *session, int frame, size_t count, uint8_t *pcm,
                        size_t size, bool first, ReplyBatch *reply) {
    String url = VOICE_AGENT_URL;
    if (url.endsWith("/")) url.remove(url.length() - 1);
    url += posting ? "/ingest/" : "/fetch/";
    url += session;
    url += "?frame=";
    url += frame;
    if (!posting) {
      url += "&count=";
      url += static_cast<unsigned>(count);
    }

    if (!http_.begin(tls_, url)) {
      Serial.println("Could not begin the Worker HTTPS request");
      return RequestResult::Fatal;
    }
    const char *headers[] = {"X-Ready", "X-Frame", "X-Count", "X-Last-Frame", "X-Error", "CF-Ray"};
    http_.collectHeaders(headers, sizeof(headers) / sizeof(headers[0]));
    http_.setReuse(true);
    http_.setConnectTimeout(8000);
    http_.setTimeout(first ? FirstFetchTimeoutMs : FrameTimeoutMs);
    http_.addHeader("Content-Type", "application/octet-stream");
    http_.addHeader("X-Device-Key", VOICE_AGENT_DEVICE_KEY);
    if (posting && !size) http_.addHeader("Content-Length", "0");

    const int status = posting ? http_.POST(pcm, size) : http_.GET();
    const int expected = posting ? 201 : 200;
    const String error = http_.header("X-Error");
    if (status != expected || !error.isEmpty()) {
      const String ray = http_.header("CF-Ray");
      if (status < 0) {
        Serial.printf("%s frame %d: %s\n", posting ? "Upload" : "Fetch", frame,
                      HTTPClient::errorToString(status).c_str());
      } else {
        Serial.printf("%s frame %d: HTTP %d, CF-Ray %s %s\n", posting ? "Upload" : "Fetch", frame,
                      status, ray.c_str(), error.c_str());
      }
      const bool retry = error.isEmpty() && (status < 0 || status == 408 || status == 429 || status >= 500);
      return close(retry ? RequestResult::Retry : RequestResult::Fatal);
    }

    if (reply) {
      const String ready = http_.header("X-Ready");
      reply->ready = ready.equalsIgnoreCase("true");
      if (reply->ready) {
        int echoed;
        if (!headerNumber(http_.header("X-Frame"), echoed) || echoed != frame ||
            !headerNumber(http_.header("X-Last-Frame"), reply->last)) {
          Serial.println("Worker returned invalid frame headers");
          return close(RequestResult::Fatal);
        }
        const String returned = http_.header("X-Count");
        if (returned.isEmpty()) reply->count = frame <= reply->last ? 1 : 0;
        else if (!headerNumber(returned, reply->count)) {
          Serial.println("Worker returned invalid X-Count");
          return close(RequestResult::Fatal);
        }
      } else if (!ready.equalsIgnoreCase("false")) {
        Serial.println("Worker returned invalid X-Ready");
        return close(RequestResult::Fatal);
      }
    }

    ResponseBody body(reply ? body_ : nullptr, reply ? count * FrameBytes : ReplyBytes);
    const int length = http_.getSize();
    int bytes = 0;
    if (reply && length > 0) {
      if (static_cast<size_t>(length) > count * FrameBytes) {
        Serial.println("Worker returned more data than requested");
        return close(RequestResult::Fatal);
      }
      // Read the normal Content-Length reply into the existing transfer buffer.
      body.size = http_.getStream().readBytes(body_, length);
      if (body.size != static_cast<size_t>(length)) {
        Serial.println("Incomplete PCM body from the Worker");
        return close(RequestResult::Retry);
      }
    } else if (length != 0) {
      bytes = http_.writeToStream(&body);
    }
    if (body.overflow) {
      Serial.println("Worker returned more data than requested");
      return close(RequestResult::Fatal);
    }
    if (bytes < 0) {
      Serial.printf("Reading Worker response: %s\n", HTTPClient::errorToString(bytes).c_str());
      return close(RequestResult::Retry);
    }
    if (reply) {
      reply->bytes = body.size;
      if (reply->ready ? !validReply(body.size, frame, reply->last, reply->count, count) : body.size != 0) {
        Serial.printf("Worker returned invalid PCM at reply frame %d\n", frame);
        return close(RequestResult::Fatal);
      }
    }
    http_.end();
    return RequestResult::Ok;
  }

  RequestResult close(RequestResult result) {
    http_.setReuse(false);
    http_.end();
    tls_.stop();
    return result;
  }

  class PersistentHttp : public HTTPClient {
   public:
    bool open() { return connect(); }
  };

  AgentTls tls_;
  PersistentHttp http_;
  uint8_t *body_;
};

bool VoiceAgent::begin() {
  const char *password = VOICE_AGENT_WIFI_PASSWORD[0] ? VOICE_AGENT_WIFI_PASSWORD : nullptr;
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  if (!WiFi.setSleep(false)) Serial.println("Could not disable Wi-Fi modem sleep");
  WiFi.setMinSecurity(password ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN);
  WiFi.setAutoReconnect(true);
  WiFi.begin(VOICE_AGENT_WIFI_SSID, password);
  wifiAttempt_ = millis();
  Serial.printf("Connecting to %s Wi-Fi %s\n", password ? "secured" : "open", VOICE_AGENT_WIFI_SSID);
  if (!VOICE_AGENT_DEVICE_KEY[0]) Serial.println("Add VOICE_AGENT_DEVICE_KEY to AgentSecrets.h for cloud tests.");
  return xTaskCreate(taskEntry, "voice_http", 8192, this, 1, &task_) == pdPASS;
}

void VoiceAgent::pollWiFi() {
  const bool connected = WiFi.status() == WL_CONNECTED;
  if (connected != wifiConnected_) {
    wifiConnected_ = connected;
    if (connected) {
      Serial.printf("Wi-Fi connected: %s\n", WiFi.localIP().toString().c_str());
      configTime(0, 0, "time.cloudflare.com", "pool.ntp.org");
    } else {
      Serial.println("Wi-Fi disconnected");
      wifiAttempt_ = millis();
    }
  }
  if (connected && !clockReported_ && clockReady()) {
    clockReported_ = true;
    Serial.println("TLS clock synchronized");
  }
  if (!connected && millis() - wifiAttempt_ >= WiFiRetryMs) {
    wifiAttempt_ = millis();
    Serial.printf("Wi-Fi status %d; retrying %s\n", static_cast<int>(WiFi.status()), VOICE_AGENT_WIFI_SSID);
    WiFi.reconnect();
  }
}

void VoiceAgent::audioConnected(bool connected) {
  portENTER_CRITICAL(&mux_);
  audioConnected_ = connected;
  if (!connected && phase_ != Phase::Idle) {
    captureError_ = CaptureError::Bluetooth;
    playing_ = false;
  }
  portEXIT_CRITICAL(&mux_);
}

void VoiceAgent::press() {
  if (!VOICE_AGENT_DEVICE_KEY[0] || strncmp(VOICE_AGENT_URL, "https://", 8) != 0) {
    Serial.println("Voice agent needs an HTTPS URL and device key");
    return;
  }
  if (!task_) {
    Serial.println("Connect a hands-free device and wait for the voice agent to start");
    return;
  }
  if (WiFi.status() != WL_CONNECTED || !clockReady()) {
    Serial.println("Wait for Wi-Fi and TLS clock synchronization");
    return;
  }
  portENTER_CRITICAL(&mux_);
  const bool connected = audioConnected_;
  const bool idle = phase_ == Phase::Idle;
  if (idle && connected) {
    pcm_.clear();
    playing_ = replyComplete_ = false;
    captureError_ = CaptureError::None;
    phase_ = Phase::Recording;
  }
  portEXIT_CRITICAL(&mux_);
  if (!idle) Serial.println("Voice agent is busy");
  else if (!connected) Serial.println("Connect a Bluetooth hands-free audio device first");
  else xTaskNotifyGive(task_);
}

void VoiceAgent::release() {
  portENTER_CRITICAL(&mux_);
  if (phase_ == Phase::Recording) phase_ = Phase::Finishing;
  portEXIT_CRITICAL(&mux_);
}

void VoiceAgent::capture(const uint8_t *pcm, size_t size) {
  if (!size) return;
  portENTER_CRITICAL(&mux_);
  if (phase_ == Phase::Recording && captureError_ == CaptureError::None) {
    if (size % sizeof(int16_t)) captureError_ = CaptureError::Format;
    else if (!pcm_.push(pcm, size)) captureError_ = CaptureError::Overflow;
  }
  portEXIT_CRITICAL(&mux_);
}

void VoiceAgent::render(uint8_t *pcm, size_t size) {
  portENTER_CRITICAL(&mux_);
  const size_t supplied = playing_ ? pcm_.pop(pcm, size) : 0;
  if (supplied < size && !replyComplete_) playing_ = false;
  portEXIT_CRITICAL(&mux_);
  if (supplied < size) memset(pcm + supplied, 0, size - supplied);
}

void VoiceAgent::taskEntry(void *arg) { static_cast<VoiceAgent *>(arg)->run(); }

void VoiceAgent::run() {
  while (WiFi.status() != WL_CONNECTED || !clockReady()) delay(100);
  WorkerClient worker(transfer_);
  if (worker.connect()) Serial.println("Worker HTTPS connected");
  uint32_t lastConnect = millis();
  for (;;) {
    if (!ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(IdleConnectionCheckMs))) {
      // Reopen idle sockets in the background so a handshake won't hold up the mic.
      if (WiFi.status() == WL_CONNECTED && !worker.connected() &&
          millis() - lastConnect >= IdleConnectRetryMs) {
        worker.connect();
        lastConnect = millis();
      }
      continue;
    }
    char session[37];
    makeSession(session);
    Serial.printf("Recording session %s\n", session);
    if (uploadRecording(worker, session) && fetchReply(worker, session)) Serial.println("Reply finished");
    portENTER_CRITICAL(&mux_);
    phase_ = Phase::Idle;
    playing_ = false;
    pcm_.clear();
    portEXIT_CRITICAL(&mux_);
  }
}

bool VoiceAgent::active() {
  portENTER_CRITICAL(&mux_);
  const CaptureError error = captureError_;
  portEXIT_CRITICAL(&mux_);
  if (error == CaptureError::Overflow) Serial.println("Recording upload queue filled; try a shorter recording");
  else if (error == CaptureError::Format) Serial.println("Bluetooth microphone sent an incomplete PCM sample");
  else if (error == CaptureError::Bluetooth) Serial.println("Bluetooth audio disconnected during the session");
  else if (WiFi.status() == WL_CONNECTED) return true;
  else Serial.println("Wi-Fi disconnected during the session");
  return false;
}

bool VoiceAgent::waitActive(uint32_t ms) {
  const uint32_t start = millis();
  while (active()) {
    const uint32_t elapsed = millis() - start;
    if (elapsed >= ms) return true;
    const uint32_t remaining = ms - elapsed;
    delay(remaining < 20 ? remaining : 20);
  }
  return false;
}

bool VoiceAgent::uploadRecording(WorkerClient &worker, const char *session) {
  auto upload = [&](int frame, size_t bytes) {
    for (unsigned attempt = 0; attempt < 3 && active(); ++attempt) {
      const auto result = worker.upload(session, frame, transfer_, bytes);
      if (result == RequestResult::Ok) return true;
      if (result == RequestResult::Fatal || attempt == 2 || !waitActive(250U << attempt)) return false;
    }
    return false;
  };

  int frame = 0;
  uint32_t uploadTime = 0;
  uint32_t slowestFrame = 0;
  while (active()) {
    portENTER_CRITICAL(&mux_);
    const bool released = phase_ == Phase::Finishing;
    const size_t bytes = released || pcm_.size() >= FrameBytes ? pcm_.pop(transfer_, FrameBytes) : 0;
    portEXIT_CRITICAL(&mux_);
    if (bytes) {
      const uint32_t started = millis();
      if (!upload(frame, bytes)) return false;
      const uint32_t elapsed = millis() - started;
      uploadTime += elapsed;
      if (elapsed > slowestFrame) slowestFrame = elapsed;
      ++frame;
    } else if (released) {
      break;
    } else {
      delay(5);
    }
  }
  if (!active()) return false;
  if (!frame) {
    Serial.println("No microphone samples recorded");
    return false;
  }
  if (!upload(-1, 0)) return false;
  Serial.printf("Uploaded %d frames and EOF; average frame upload %lu ms, slowest %lu ms; waiting for reply\n",
                frame, static_cast<unsigned long>(uploadTime / frame), static_cast<unsigned long>(slowestFrame));
  portENTER_CRITICAL(&mux_);
  phase_ = Phase::Reply;
  portEXIT_CRITICAL(&mux_);
  return true;
}

bool VoiceAgent::fetchReply(WorkerClient &worker, const char *session) {
  int next = 0;
  int last = -1;
  unsigned failures = 0;
  while (active()) {
    portENTER_CRITICAL(&mux_);
    const size_t freeFrames = (ReplyBytes - pcm_.size()) / FrameBytes;
    portEXIT_CRITICAL(&mux_);
    if (!freeFrames) {
      delay(5);
      continue;
    }
    const bool first = next == 0;
    const size_t remaining = first ? ReplyFrames : static_cast<size_t>(last - next + 1);
    const size_t count = freeFrames < remaining ? freeFrames : remaining;
    ReplyBatch batch;
    const auto result = worker.fetch(session, next, count, first, batch);
    if (result == RequestResult::Fatal) return false;
    if (result == RequestResult::Retry) {
      if (++failures == 3 || !waitActive(first ? ReadyPollMs : 250U << (failures - 1))) return false;
      continue;
    }
    failures = 0;
    if (!batch.ready) {
      if (!waitActive(first ? ReadyPollMs : 500)) return false;
      continue;
    }
    if (first) {
      last = batch.last;
      if (last == -1) {
        Serial.println("Worker returned an empty reply");
        return false;
      }
      Serial.printf("Reply ready: %d frames\n", last + 1);
    } else if (batch.last != last) {
      Serial.println("Worker changed X-Last-Frame during playback");
      return false;
    }
    next += batch.count;
    portENTER_CRITICAL(&mux_);
    const bool stored = batch.bytes <= ReplyBytes - pcm_.size() && pcm_.push(transfer_, batch.bytes);
    replyComplete_ = next > last;
    if (stored && (replyComplete_ || pcm_.size() == ReplyBytes)) playing_ = true;
    portEXIT_CRITICAL(&mux_);
    if (!stored) return false;
    if (next > last) break;
  }

  while (active()) {
    portENTER_CRITICAL(&mux_);
    const bool drained = pcm_.size() == 0;
    portEXIT_CRITICAL(&mux_);
    if (drained) return waitActive(35);  // Let the already queued SCO packets play.
    delay(5);
  }
  return false;
}
