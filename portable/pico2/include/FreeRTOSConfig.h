#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

#include <stdint.h>
#include <stdlib.h>

/* Upstream ARM_CM33_NTZ, running on core 0 in the SDK's secure Arm build. */
#define configENABLE_FPU                       1
#define configENABLE_MPU                       0
#define configENABLE_TRUSTZONE                 0
#define configRUN_FREERTOS_SECURE_ONLY         1
#define configMAX_SYSCALL_INTERRUPT_PRIORITY   0x40
#define configKERNEL_INTERRUPT_PRIORITY        0xff
extern uint32_t pico2_sys_hz;
#define configCPU_CLOCK_HZ                     pico2_sys_hz

/* Match the SDK startup vector table. USB uses the SDK's default IRQ priority (0x80). */
#define SVC_Handler                            isr_svcall
#define PendSV_Handler                         isr_pendsv
#define SysTick_Handler                        isr_systick

#define configUSE_PREEMPTION                   1
#define configUSE_IDLE_HOOK                    0
#define configUSE_TICK_HOOK                    0
#define configMAX_PRIORITIES                   6
#define configMINIMAL_STACK_SIZE               128
#define configTICK_TYPE_WIDTH_IN_BITS          TICK_TYPE_WIDTH_32_BITS
#define configTICK_RATE_HZ                     1000

/* lwIP's sys_arch and TinyUSB's OSAL use queues and mutexes. Per-task newlib
 * state keeps lwIP's socket errno independent of other tasks. */
#define configUSE_MUTEXES                      1
#define configUSE_RECURSIVE_MUTEXES            1
#define configUSE_COUNTING_SEMAPHORES          1
#define configUSE_NEWLIB_REENTRANT             1

extern uint64_t platform_now_us(void);
#define configGENERATE_RUN_TIME_STATS          1
#define configRUN_TIME_COUNTER_TYPE            uint64_t
#define portCONFIGURE_TIMER_FOR_RUN_TIME_STATS()
#define portGET_RUN_TIME_COUNTER_VALUE()       platform_now_us()
#define INCLUDE_xTaskGetIdleTaskHandle         1
#define INCLUDE_vTaskDelay                     1
#define INCLUDE_vTaskDelete                    1
#define INCLUDE_vTaskSuspend                   1
#define INCLUDE_xTaskGetSchedulerState         1
#define INCLUDE_uxTaskGetStackHighWaterMark    1

#define configASSERT(x) do { if (!(x)) abort(); } while (0)
#define configCHECK_FOR_STACK_OVERFLOW          2

#endif
