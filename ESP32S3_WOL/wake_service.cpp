#include "wake_service.h"

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

namespace {
SemaphoreHandle_t requesterLock = nullptr;  // serialises requesters
portMUX_TYPE stateLock = portMUX_INITIALIZER_UNLOCKED;
uint32_t requestSeq = 0;   // incremented by a requester
uint32_t handledSeq = 0;   // set to requestSeq by loopTask when it has answered
WakeResult lastResult = {WAKE_NO_REPLY, 0};
}  // namespace

void wakeServiceInit() {
  if (requesterLock == nullptr) requesterLock = xSemaphoreCreateMutex();
}

WakeResult wakeServiceRequest(uint32_t timeoutMs) {
  WakeResult none = {WAKE_NO_REPLY, 0};
  if (requesterLock == nullptr) return none;
  if (xSemaphoreTake(requesterLock, pdMS_TO_TICKS(timeoutMs + 500)) != pdTRUE) return none;

  portENTER_CRITICAL(&stateLock);
  const uint32_t id = ++requestSeq;
  portEXIT_CRITICAL(&stateLock);

  WakeResult result = none;
  const uint32_t start = millis();
  for (;;) {
    portENTER_CRITICAL(&stateLock);
    const bool done = (handledSeq == id);
    if (done) result = lastResult;
    portEXIT_CRITICAL(&stateLock);
    if (done || static_cast<uint32_t>(millis() - start) >= timeoutMs) break;
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  xSemaphoreGive(requesterLock);
  return result;
}

bool wakeServicePending() {
  portENTER_CRITICAL(&stateLock);
  const bool pending = (handledSeq != requestSeq);
  portEXIT_CRITICAL(&stateLock);
  return pending;
}

void wakeServiceComplete(const WakeResult& result) {
  portENTER_CRITICAL(&stateLock);
  lastResult = result;
  handledSeq = requestSeq;
  portEXIT_CRITICAL(&stateLock);
}
