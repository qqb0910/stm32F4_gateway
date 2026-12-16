#include "Mid_RS485.h"
#include "RS485.h"

#include "queue.h"
#include "semphr.h"
#include "task.h"

#include <string.h>

/* ==================================================================
 *  阅读顺序：
 *    ① 私有类型 / 变量 / 前向声明
 *    ② 对外接口        <-- 初始化、写、读、周期保护、串口参数
 *    ③ 驱动回调重写    <-- 中断里把数据塞进队列
 *    ④ 内部工具函数
 * ================================================================== */

/* ========================== ① 私有类型 / 变量 ========================== */

/* 队列里存的东西：长度 + 一帧数据（定长，不存指针，避免缓冲被覆盖） */
typedef struct
{
  uint16_t len;
  uint8_t  data[MID485_FRAME_MAX];
} Mid485_Frame_t;

static QueueHandle_t     s_rx_q[MID485_PORT_NUM];       /* 每路一个收件箱 */
static SemaphoreHandle_t s_tx_mutex[MID485_PORT_NUM];   /* 每路一把发送锁 */

/* 中断里组装帧用的静态缓冲。
 * 不能放在函数里做局部变量，否则中断会用掉 512 字节任务栈。 */
static Mid485_Frame_t    s_isr_frame[MID485_PORT_NUM];

/* 内部函数前向声明，实现在 ④ */
static uint8_t Mid485_Index(const RS485_Port_t *port);

/* ============================ ② 对外接口 ============================ */

/* ---------- 2.1 初始化：先建收件箱，再启动驱动 ----------
 *   顺序不能反：驱动一启动就可能来中断，中断要用到队列。 */
void Mid485_Init(void)
{
  uint8_t i;

  memset(s_isr_frame, 0, sizeof(s_isr_frame));

  for (i = 0U; i < MID485_PORT_NUM; i++)
  {
    s_rx_q[i]     = xQueueCreate(MID485_QUEUE_LEN, sizeof(Mid485_Frame_t));
    s_tx_mutex[i] = xSemaphoreCreateMutex();

    configASSERT(s_rx_q[i] != NULL);        /* 堆不够会停在这里 */
    configASSERT(s_tx_mutex[i] != NULL);
  }

  RS485_Init();                             /* 驱动层：绑定串口/DE，启动接收 */
}

/* ---------- 2.2 写一帧（三步） ----------
 *   1) 拿发送锁，保证同一时刻只有一个任务在操作这一路
 *   2) 等上一帧物理发完（正常几毫秒）
 *   3) 交给驱动层发送
 */
HAL_StatusTypeDef Mid485_Write(uint8_t port, const uint8_t *data, uint16_t len)
{
  TickType_t start;
  HAL_StatusTypeDef st;

  if ((port >= MID485_PORT_NUM) || (data == NULL) || (len == 0U))
  {
    return HAL_ERROR;
  }

  if (xSemaphoreTake(s_tx_mutex[port], pdMS_TO_TICKS(MID485_MUTEX_WAIT_MS)) != pdTRUE)
  {
    return HAL_BUSY;                        /* 1) 抢不到发送权 */
  }

  start = xTaskGetTickCount();
  while (RS485_IsTxBusy(&g_rs485[port]) != 0U)
  {                                         /* 2) 等上一帧发完 */
    if ((xTaskGetTickCount() - start) > pdMS_TO_TICKS(MID485_WRITE_WAIT_MS))
    {
      (void)xSemaphoreGive(s_tx_mutex[port]);
      return HAL_BUSY;
    }
    vTaskDelay(1);
  }

  st = RS485_Send(&g_rs485[port], data, len);   /* 3) 交给驱动 */

  (void)xSemaphoreGive(s_tx_mutex[port]);
  return st;
}

/* ---------- 2.3 读一帧 ----------
 *   从收件箱取；timeout 是"等多久"，取不到就返回 0。 */
uint16_t Mid485_Read(uint8_t port, uint8_t *buf, uint16_t size, TickType_t timeout)
{
  Mid485_Frame_t frame;

  if ((port >= MID485_PORT_NUM) || (buf == NULL) || (size == 0U))
  {
    return 0U;
  }

  if (xQueueReceive(s_rx_q[port], &frame, timeout) != pdTRUE)
  {
    return 0U;                              /* 超时没收到 */
  }

  if (frame.len > size)
  {
    frame.len = size;                       /* 比用户缓冲长就截断 */
  }

  memcpy(buf, frame.data, frame.len);
  return frame.len;
}

/* ---------- 2.4 周期保护 ---------- */
void Mid485_Poll(void)
{
  RS485_Poll();
}

/* ---------- 2.5 按配置修改串口参数（开机调一次） ---------- */
HAL_StatusTypeDef Mid485_SetBusParam(uint8_t port, uint32_t baud, uint8_t parity, uint8_t stopbits)
{
  if (port >= MID485_PORT_NUM)
  {
    return HAL_ERROR;
  }

  return RS485_SetUartParam(port, baud, parity, stopbits);
}

/* ====================== ③ 驱动回调重写（中断上下文） ======================
 *   驱动层收到一帧就会调到这里，这里只做一件小事：
 *   把数据拷到静态缓冲，然后丢进队列，然后让出中断。 */

void RS485_RxCallback(RS485_Port_t *port, const uint8_t *data, uint16_t len)
{
  Mid485_Frame_t *frame;
  BaseType_t      woken = pdFALSE;
  uint8_t         idx;

  idx = Mid485_Index(port);
  if (idx >= MID485_PORT_NUM)
  {
    return;
  }

  /* 调度器还没启动之前不投递，避免访问未初始化的任务结构 */
  if (xTaskGetSchedulerState() != taskSCHEDULER_RUNNING)
  {
    return;
  }

  if (len > MID485_FRAME_MAX)
  {
    len = MID485_FRAME_MAX;
  }

  frame      = &s_isr_frame[idx];
  frame->len = len;
  memcpy(frame->data, data, len);

  (void)xQueueSendFromISR(s_rx_q[idx], frame, &woken);   /* 队列满就丢帧 */

  portYIELD_FROM_ISR(woken);
}

/* ========================== ④ 内部工具函数 ========================== */

/* 驱动端口对象 -> 端口编号 */
static uint8_t Mid485_Index(const RS485_Port_t *port)
{
  uint8_t i;

  for (i = 0U; i < MID485_PORT_NUM; i++)
  {
    if (port == &g_rs485[i])
    {
      return i;
    }
  }
  return (uint8_t)MID485_PORT_NUM;
}
