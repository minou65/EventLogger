#pragma once

#include <mutex>

using SemaphoreHandle_t = std::mutex*;
static const int portMAX_DELAY = 0;
inline SemaphoreHandle_t xSemaphoreCreateMutex() { return new std::mutex(); }
inline void vSemaphoreDelete(SemaphoreHandle_t mutex) { delete mutex; }
inline void xSemaphoreTake(SemaphoreHandle_t mutex, int) { mutex->lock(); }
inline void xSemaphoreGive(SemaphoreHandle_t mutex) { mutex->unlock(); }
