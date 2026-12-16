/*
 * FreeRTOS Kernel V11.3.1 - FreeRTOSConfig.h
 * MCU : STM32F407ZGT6 (Cortex-M4F)
 * Port: ARM_CM4F (ARMCC V5.06 / AC5)
 * HAL 时基: TIM7  ->  SysTick 归 FreeRTOS 专用
 */

#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

/* 内核源码不含 CMSIS 头文件，必须自己声明；port.c 通过
   configCPU_CLOCK_HZ 使用 SystemCoreClock */
#include <stdint.h>
extern uint32_t SystemCoreClock;

/*==================== 调度器基础 ====================*/
#define configUSE_PREEMPTION                     1
#define configUSE_PORT_OPTIMISED_TASK_SELECTION  1
#define configUSE_TICKLESS_IDLE                  0
#define configUSE_TIME_SLICING                   1
#define configCPU_CLOCK_HZ                       ( SystemCoreClock )
#define configTICK_RATE_HZ                       ( ( TickType_t ) 1000 )
#define configMAX_PRIORITIES                     ( 7 )
#define configMINIMAL_STACK_SIZE                 ( ( uint16_t ) 128 )   /* 单位: word */
#define configMAX_TASK_NAME_LEN                  ( 16 )
#define configUSE_16_BIT_TICKS                   0
#define configIDLE_SHOULD_YIELD                  1
#define configUSE_TASK_NOTIFICATIONS             1
#define configTASK_NOTIFICATION_ARRAY_ENTRIES    1

/*==================== 同步 / 通信 ====================*/
#define configUSE_MUTEXES                        1
#define configUSE_RECURSIVE_MUTEXES              1
#define configUSE_COUNTING_SEMAPHORES            1
#define configUSE_QUEUE_SETS                     0
#define configQUEUE_REGISTRY_SIZE                8
#define configUSE_NEWLIB_REENTRANT               0

/*==================== 内存管理 (heap_4.c) ====================*/
#define configSUPPORT_STATIC_ALLOCATION          0
#define configSUPPORT_DYNAMIC_ALLOCATION         1
#define configTOTAL_HEAP_SIZE                    ( ( size_t ) ( 75 * 1024 ) )
#define configAPPLICATION_ALLOCATED_HEAP         0
#define configSTACK_DEPTH_TYPE                   uint16_t

/*==================== 钩子 ====================*/
#define configUSE_IDLE_HOOK                      0
#define configUSE_TICK_HOOK                      0
#define configUSE_DAEMON_TASK_STARTUP_HOOK       0
#define configUSE_MALLOC_FAILED_HOOK             0   /* 置1需实现 vApplicationMallocFailedHook() */
#define configCHECK_FOR_STACK_OVERFLOW           0   /* 建议2，但需实现 vApplicationStackOverflowHook() */

/*==================== 统计 / 调试 ====================*/
#define configGENERATE_RUN_TIME_STATS            0
#define configUSE_TRACE_FACILITY                 0
#define configUSE_STATS_FORMATTING_FUNCTIONS     0
#define configRECORD_STACK_HIGH_ADDRESS          1
#define configUSE_APPLICATION_TASK_TAG           0

/*==================== 软件定时器 ====================*/
#define configUSE_TIMERS                         1
#define configTIMER_TASK_PRIORITY                ( configMAX_PRIORITIES - 1 )
#define configTIMER_QUEUE_LENGTH                 10
#define configTIMER_TASK_STACK_DEPTH             ( configMINIMAL_STACK_SIZE * 2 )

/*==================== API 裁剪 ====================*/
#define INCLUDE_vTaskPrioritySet                 1
#define INCLUDE_uxTaskPriorityGet                1
#define INCLUDE_vTaskDelete                      1
#define INCLUDE_vTaskSuspend                     1
#define INCLUDE_vTaskDelayUntil                  1
#define INCLUDE_vTaskDelay                       1
#define INCLUDE_xTaskGetSchedulerState           1
#define INCLUDE_xTaskGetCurrentTaskHandle        1
#define INCLUDE_uxTaskGetStackHighWaterMark      1
#define INCLUDE_xTaskGetIdleTaskHandle           1
#define INCLUDE_eTaskGetState                    1
#define INCLUDE_xTimerPendFunctionCall           1
#define INCLUDE_xTaskAbortDelay                  1

/*==================== Cortex-M 中断优先级 ====================*/
#ifdef __NVIC_PRIO_BITS
    #define configPRIO_BITS                      __NVIC_PRIO_BITS
#else
    #define configPRIO_BITS                      4
#endif

#define configLIBRARY_LOWEST_INTERRUPT_PRIORITY        15
#define configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY   5

#define configKERNEL_INTERRUPT_PRIORITY   ( configLIBRARY_LOWEST_INTERRUPT_PRIORITY << ( 8 - configPRIO_BITS ) )
/* 优先级数值 < 5 的 ISR 里绝对不能调用任何 FromISR / RTOS API */
#define configMAX_SYSCALL_INTERRUPT_PRIORITY ( configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY << ( 8 - configPRIO_BITS ) )

/*==================== 断言 ====================*/
#define configASSERT( x )   do { if( ( x ) == 0 ) { taskDISABLE_INTERRUPTS(); for( ;; ); } } while( 0 )

/*==================== 内核中断向量映射 ====================*/
#define vPortSVCHandler      SVC_Handler
#define xPortPendSVHandler   PendSV_Handler
#define xPortSysTickHandler  SysTick_Handler

#endif /* FREERTOS_CONFIG_H */
