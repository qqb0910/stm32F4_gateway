#ifndef MID_RS485_H
#define MID_RS485_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"
#include "FreeRTOS.h"

/* ==================================================================
 *  RS485 中间层：驱动和业务之间的"收件箱"
 *
 *  为什么要有这一层：
 *    - 中断里收到数据不能直接给业务用（业务可能还在睡觉、或者处理很慢）
 *    - 所以中断只负责"放进队列"，业务想用时再"从队列取"
 *    - 同时加一把互斥锁，防止两个任务同时发同一路 485
 *
 *  三条链路：
 *    收：中断 -> RS485_RxCallback -> 队列 -> Mid485_Read   （业务取）
 *    发：Mid485_Write -> 互斥锁 -> RS485_Send -> 驱动发送
 *    保护：Mid485_Poll -> RS485_Poll                       （10ms 一次）
 *
 *  用法：
 *      Mid485_Write(MID485_PORT_1, req, sizeof(req));
 *      n = Mid485_Read(MID485_PORT_1, buf, sizeof(buf), 100);
 *
 *  注意：调用 Mid485_Read() 的任务栈要给 768 word（内部有 512B 缓冲）。
 * ================================================================== */

/* ============================ 端口编号 ============================ */
#define MID485_PORT_NUM        2U
#define MID485_PORT_1          0U   /* U3: USART2 + TR485_1 */
#define MID485_PORT_2          1U   /* U5: UART5  + TR485_2 */

/* ============================ 参数配置 ============================ */
#define MID485_FRAME_MAX       512U /* 单帧最大字节数，与驱动接收缓冲一致 */
#define MID485_QUEUE_LEN       4U   /* 每路缓存的帧数 */
#define MID485_MUTEX_WAIT_MS   100U /* 等待发送权的最长时间 */
#define MID485_WRITE_WAIT_MS   100U /* 等待上一帧物理发完的最长时间 */

/* ============================ 对外接口 ============================ */

/* 初始化：建队列和互斥锁，然后启动驱动层收发。
   在 UART 初始化之后、vTaskStartScheduler() 之前调用。 */
void Mid485_Init(void);

/* 按配置修改一路串口的波特率/校验位/停止位并重新初始化，自动重启接收。
   开机时在 Mid485_Init() 之后调用一次即可。
   parity  : 0 = 无校验(8N1/8N2)，1 = 偶校验(8E1)，2 = 奇校验(8O1)
   stopbits: 0 = 1 位停止位，1 = 2 位停止位
   偶/奇校验时内部自动切到 9 位字长。 */
HAL_StatusTypeDef Mid485_SetBusParam(uint8_t port, uint32_t baud, uint8_t parity, uint8_t stopbits);

/* 发一帧（任务上下文，内部带互斥保护） */
HAL_StatusTypeDef Mid485_Write(uint8_t port, const uint8_t *data, uint16_t len);

/* 取一帧（任务上下文）。返回实际字节数，0 表示超时没收到。
   帧比 size 长时按 size 截断。 */
uint16_t Mid485_Read(uint8_t port, uint8_t *buf, uint16_t size, TickType_t timeout);

/* 周期保护：发送超时恢复，建议 10ms 调一次 */
void Mid485_Poll(void);

#ifdef __cplusplus
}
#endif

#endif /* MID_RS485_H */
