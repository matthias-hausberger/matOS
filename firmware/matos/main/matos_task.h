#pragma once

#include <stdint.h>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// Where a task's stack may live (ESP32-S3 rule: flash writes disable the cache, so PSRAM is unreachable meanwhile):
//   matos_task_start_psram()  -> stack in PSRAM. The task must NEVER write flash (NVS, OTA, partitions) itself.
//                                NVS writes via matos_config_* are safe: they hop to an internal-stack task automatically.
//   static internal stack     -> for tasks that write flash directly (OTA install worker); declare it in .bss.
// The TCB must always be static (internal RAM), supplied by the caller.
static inline TaskHandle_t matos_task_start_psram(TaskFunction_t fn, const char *name, uint32_t stack_bytes, void *arg,
                                                  UBaseType_t prio, StaticTask_t *tcb) {
    StackType_t *stack = (StackType_t *)heap_caps_malloc(stack_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!stack) return NULL;
    TaskHandle_t h = xTaskCreateStatic(fn, name, stack_bytes / sizeof(StackType_t), arg, prio, stack, tcb);
    if (!h) heap_caps_free(stack);
    return h;
}
