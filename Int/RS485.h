#ifndef RS485_H
#define RS485_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

/* ==================================================================
 *  RS485 驱动层：只管"电平和 DMA"，不懂任何协议
 *
 *  硬件（NSI83085 隔离收发器）：
 *      DE = 1, /RE = 1  -->  发送
 *      DE = 0, /RE = 0  -->  接收
 *  两路：
 *      第 1 路  USART2 (PD5/PD6)   DE = TR485_1 (PD7)
 *      第 2 路  UART5  (PC12/PD2)  DE = TR485_2 (PD0)
 *
 *  发送一帧：拉高 DE -> DMA 搬运 -> 最后一位发完(TC 中断) -> 拉低 DE -> 重开接收
 *  接收一帧：数据进 DMA 缓冲 -> 总线安静 1 字节(IDLE 中断) -> 交给上层回调
 *
 *  使用约束：
 *   1. RS485_Send() 只能在任务里调用，不要在中断里调用。
 *   2. 本文件不依赖 FreeRTOS，可以单独拿去做裸机测试。
 *   3. 上层通过重写 RS485_RxCallback() 取走收到的数据（见文件末尾）。
 * ================================================================== */

/* ============================ 端口编号 ============================ */
#define RS485_PORT_NUM      2U
#define RS485_PORT_1        0U   /* U3: USART2 + TR485_1 */
#define RS485_PORT_2        1U   /* U5: UART5  + TR485_2 */

#define RS485_RX_BUF_SIZE   512U /* 单帧最大长度 */
#define RS485_TX_BUF_SIZE   512U

/* 串口参数取值（给配置表用，避免直接写 UART_PARITY_xx 这种 HAL 常量） */
#define RS485_PARITY_NONE   0U
#define RS485_PARITY_EVEN   1U
#define RS485_PARITY_ODD    2U
#define RS485_STOP_1        0U
#define RS485_STOP_2        1U

/* ============================ 端口对象 ============================ */
typedef struct
{
  UART_HandleTypeDef *huart;          /* 绑定的串口 */
  GPIO_TypeDef       *de_port;        /* 方向引脚端口 */
  uint16_t            de_pin;         /* 方向引脚号 */
  uint32_t            baud;           /* 波特率，用于计算发送超时 */

  volatile uint8_t    tx_busy;        /* 1 = 正在发送 */
  uint32_t            tx_start_ms;    /* 发送起始时刻 */
  uint32_t            tx_timeout_ms;  /* 发送超时门限 */

  uint8_t             rx_buf[RS485_RX_BUF_SIZE];
  uint8_t             tx_buf[RS485_TX_BUF_SIZE];
} RS485_Port_t;

extern RS485_Port_t g_rs485[RS485_PORT_NUM];

/* ============================ 对外接口 ============================ */

/* 初始化：绑定串口和方向引脚，拉低 DE（接收态），启动 DMA 接收 */
void RS485_Init(void);

/* 发送一帧（任务上下文）。数据先拷进内部缓冲，函数返回后 data 可立即复用。
   返回 HAL_BUSY 表示上一帧还没发完。 */
HAL_StatusTypeDef RS485_Send(RS485_Port_t *port, const uint8_t *data, uint16_t len);

/* 是否正在发送 */
uint8_t RS485_IsTxBusy(const RS485_Port_t *port);

/* 周期保护：TC 中断万一丢失，靠它把 DE 拉回来。建议 10ms 调一次 */
void RS485_Poll(void);

/* 修改串口参数并重新初始化（开机时按配置表调用一次即可）。
   parity  : RS485_PARITY_NONE / RS485_PARITY_EVEN / RS485_PARITY_ODD
   stopbits: RS485_STOP_1 / RS485_STOP_2
   内部会处理 8E1 需要的 9 位字长，并重新启动接收。 */
HAL_StatusTypeDef RS485_SetUartParam(uint8_t port, uint32_t baud, uint8_t parity, uint8_t stopbits);

/* ====================== 上层重写的回调（弱函数） ======================
   中断上下文，禁止阻塞、禁止调用 RS485_Send / HAL_Delay。
   data 指向内部接收缓冲，只在回调执行期间有效，要保存请自己拷贝。 */
void RS485_RxCallback(RS485_Port_t *port, const uint8_t *data, uint16_t len);

#ifdef __cplusplus
}
#endif

#endif /* RS485_H */
