#pragma once

#include <NetworkClient.h>
#define ENABLE_DEBUG
#define ENABLE_ERROR_STRING
#include <ESP_SSLClient.h>
#include <errno.h>
#include <esp_heap_caps.h>
#include <lwip/sockets.h>
#include <time.h>
#include "AgentTrust.h"

// Let Arduino's HTTPClient keep its persistent connection and HTTP parser.
class AgentTls : public NetworkClient {
 public:
  AgentTls() {
    tls_.setClient(&socket_);
    // Fit a two-frame reply and send a full microphone frame with its headers in one record.
    tls_.setBufferSizes(4608, 2304);
    tls_.setCACert(AgentTrustPem);
    tls_.setSession(&session_);
    tls_.setDebugLevel(2);
    tls_.setSSLVersion(BR_TLS12, BR_TLS12);
    tls_.setHandshakeTimeout(12);
  }

  int connect(const char *host, uint16_t port) override { return connect(host, port, 8000); }

  int connect(const char *host, uint16_t port, int32_t timeout) override {
    // A new handshake needs a new TCP socket if the previous TLS session closed.
    stop();
    socket_.setConnectionTimeout(timeout > 0 ? timeout : 8000);
    tls_.setX509Time(static_cast<uint32_t>(time(nullptr)));
    const int result = tls_.connect(host, port, timeout);
    if (!result) {
      char detail[128] = {};
      const int error = tls_.getLastSSLError(detail, sizeof(detail));
      constexpr uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
      Serial.printf("TLS connect %s:%u failed (%d %s); free heap %u, largest block %u\n",
                    host, static_cast<unsigned>(port), error, error == -1000 ? "out of memory" : detail,
                    static_cast<unsigned>(heap_caps_get_free_size(caps)),
                    static_cast<unsigned>(heap_caps_get_largest_free_block(caps)));
    }
    return result;
  }

  // HTTPS is always opened by hostname so the certificate identity can be checked.
  int connect(IPAddress, uint16_t) override { return 0; }
  int connect(IPAddress, uint16_t, int32_t) override { return 0; }

  size_t write(uint8_t value) override { return write(&value, 1); }
  size_t write(const uint8_t *bytes, size_t length) override {
    const size_t written = tls_.write(bytes, length);
    if (!written && length) setWriteError();
    return written;
  }
  int available() override { return tls_.available(); }
  int read() override { return tls_.read(); }
  int read(uint8_t *bytes, size_t length) override {
    const int result = tls_.read(bytes, length);
    return result < 0 && tls_.connected() ? 0 : result;
  }
  int peek() override { return tls_.peek(); }
  uint8_t connected() override { return tls_.connected(); }
  void stop() override {
    socket_.stop();
    tls_.stop();
  }
  int fd() const override { return socket_.fd(); }

 private:
  class TlsSocket : public NetworkClient {
   public:
    int connect(const char *host, uint16_t port) override {
      const int result = NetworkClient::connect(host, port);
      if (result) setNoDelay(true);
      return result;
    }

    int read(uint8_t *bytes, size_t length) override {
      // BearSSL supplies a destination buffer, so read directly into it.
      const int result = recv(fd(), bytes, length, MSG_DONTWAIT);
      if (result >= 0) return result;
      const int error = errno;
      if (error == EAGAIN || error == EWOULDBLOCK) return 0;
      Serial.printf("Worker TCP receive failed (%d)\n", error);
      return -1;
    }
  };

  TlsSocket socket_;
  BearSSL_Session session_;
  ESP_SSLClient tls_;
};
