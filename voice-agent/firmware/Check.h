#pragma once

#include <Arduino.h>
#include "esp_err.h"

// Logs a failed ESP-IDF call and reports whether it succeeded.
inline bool check(const char *action, esp_err_t result) {
  if (result == ESP_OK) return true;
  Serial.printf("%s: %s\n", action, esp_err_to_name(result));
  return false;
}
