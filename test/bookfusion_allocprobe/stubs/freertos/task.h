#pragma once
// FreeRTOS task API used by BookFusionSyncWorker, backed by std::thread in ProbeStubs.cpp.
#include <freertos/FreeRTOS.h>
typedef void (*TaskFunction_t)(void*);
typedef enum { eNoAction = 0, eSetBits, eIncrement, eSetValueWithOverwrite, eSetValueWithoutOverwrite } eNotifyAction;
TaskHandle_t xTaskCreateStatic(TaskFunction_t fn, const char* name, uint32_t depth, void* param, UBaseType_t prio,
                               StackType_t* stack, StaticTask_t* tcb);
TaskHandle_t xTaskCreateStaticPinnedToCore(TaskFunction_t fn, const char* name, uint32_t depth, void* param,
                                           UBaseType_t prio, StackType_t* stack, StaticTask_t* tcb, BaseType_t core);
BaseType_t xTaskNotify(TaskHandle_t task, uint32_t value, eNotifyAction action);
uint32_t ulTaskNotifyTake(BaseType_t clearOnExit, TickType_t wait);
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t task);
