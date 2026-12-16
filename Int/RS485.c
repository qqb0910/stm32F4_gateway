#include "RS485.h"
#include "Gateway_Config.h"   /* 波特率 / 校验位 / 停止位 */
#include "usart.h"
#include <string.h>

/* ==================================================================
 *  阅读顺序（从上往下看就行）：
 *    ① 私有宏 / 变量 / 前向声明
 *    ② 对外接口        <-- 主流程在这里：初始化、发送、查询、周期保护
 *    ③ HAL 中断回调    <-- 中断自动调用，平时不用看
 *    ④ 内部工具函数
 *    ⑤ 弱函数默认实现  <-- 会被 Middle 层重写
 * ================================================================== */

/* ========================== ① 私有宏 / 变量 ========================== */

/* 方向控制：高电平发送，低电平接收 */
#define RS485_DE_TX(p) HAL_GPIO_WritePin((p)->de_port, (p)->de_pin, GPIO_PIN_SET)
#define RS485_DE_RX(p) HAL_GPIO_WritePin((p)->de_port, (p)->de_pin, GPIO_PIN_RESET)

RS485_Port_t g_rs485[RS485_PORT_NUM];

/* 内部函数前向声明，实现在 ④ */
static RS485_Port_t *RS485_GetPort(UART_HandleTypeDef *huart);
static void RS485_StartRx(RS485_Port_t *port);

/* ============================ ② 对外接口 ============================ */

/* ---------- 2.1 初始化：两路都先置成接收态，再开 DMA 接收 ---------- */
void RS485_Init(void)
{
    uint8_t i;

    memset(g_rs485, 0, sizeof(g_rs485));

    /* 串口与 DE 引脚是硬件固定映射：
     *   第1路 USART2(PD5/PD6) DE=PD7   第2路 UART5(PC12/PD2) DE=PD0
     * 波特率/校验位/停止位在 Config/Gateway_Config.h 第一段配置 */
    g_rs485[RS485_PORT_1].huart   = &huart2;
    g_rs485[RS485_PORT_1].de_port = TR485_1_GPIO_Port;
    g_rs485[RS485_PORT_1].de_pin  = TR485_1_Pin;

    g_rs485[RS485_PORT_2].huart   = &huart5;
    g_rs485[RS485_PORT_2].de_port = TR485_2_GPIO_Port;
    g_rs485[RS485_PORT_2].de_pin  = TR485_2_Pin;

    /* 按配置初始化两路串口（内部会重新 HAL_UART_Init 并挂上接收） */
    (void)RS485_SetUartParam(RS485_PORT_1, RS485_1_BAUD, RS485_1_PARITY,
                             (RS485_1_STOP == 2) ? RS485_STOP_2 : RS485_STOP_1);
    (void)RS485_SetUartParam(RS485_PORT_2, RS485_2_BAUD, RS485_2_PARITY,
                             (RS485_2_STOP == 2) ? RS485_STOP_2 : RS485_STOP_1);

    for (i = 0U; i < RS485_PORT_NUM; i++)
    {
        RS485_DE_RX(&g_rs485[i]);
    }
}

/* ---------- 2.2 发送一帧（四步走） ----------
 *   1) 停掉接收，避免发送期间收到自己切换方向的毛刺
 *   2) 把数据拷进内部缓冲，调用者的 buf 可以直接复用
 *   3) 拉高 DE，切到发送
 *   4) 启动 DMA 发送，剩下的交给 TC 中断（见 3.1）
 */
HAL_StatusTypeDef RS485_Send(RS485_Port_t *port, const uint8_t *data, uint16_t len)
{
    if ((port == NULL) || (port->huart == NULL) || (data == NULL) ||
        (len == 0U) || (len > RS485_TX_BUF_SIZE))
    {
        return HAL_ERROR;
    }

    if (port->tx_busy != 0U)
    {
        return HAL_BUSY;
    }

    (void)HAL_UART_AbortReceive(port->huart); /* 1) 停接收 */
    memcpy(port->tx_buf, data, len);          /* 2) 拷进内部缓冲 */

    /* 发送超时：11bit/字节（起始+8数据+停止） + 5ms 余量 */
    port->tx_timeout_ms = ((uint32_t)len * 11U * 1000U) / port->baud + 5U;
    port->tx_start_ms = HAL_GetTick();
    port->tx_busy = 1U;

    RS485_DE_TX(port); /* 3) 切发送 */

    if (HAL_UART_Transmit_DMA(port->huart, port->tx_buf, len) != HAL_OK)
    { /* 4) 启动失败要回滚 */
        RS485_DE_RX(port);
        port->tx_busy = 0U;
        RS485_StartRx(port);
        return HAL_ERROR;
    }

    return HAL_OK;
}

/* ---------- 2.3 是否正在发送 ---------- */
uint8_t RS485_IsTxBusy(const RS485_Port_t *port)
{
    return (port != NULL) ? port->tx_busy : 0U;
}

/* ---------- 2.4 周期保护：超时就强制把 DE 拉回接收 ----------
 *   正常情况下永远不会触发；只在 TC 中断丢失这种极端情况兜底。 */
void RS485_Poll(void)
{
    uint32_t now = HAL_GetTick();
    uint8_t i;

    for (i = 0U; i < RS485_PORT_NUM; i++)
    {
        RS485_Port_t *p = &g_rs485[i];

        if ((p->tx_busy != 0U) && ((now - p->tx_start_ms) > p->tx_timeout_ms))
        {
            (void)HAL_UART_AbortTransmit(p->huart);
            RS485_DE_RX(p);
            p->tx_busy = 0U;
            RS485_StartRx(p);
        }
    }
}

/* ---------- 2.5 按配置修改串口参数并重新初始化 ----------
 *   开机时调一次就够，之后不需要再动。
 *   注意 8E1/8O1 时 HAL 要求 WordLength = 9B，这里统一处理。 */
HAL_StatusTypeDef RS485_SetUartParam(uint8_t port, uint32_t baud, uint8_t parity, uint8_t stopbits)
{
    UART_HandleTypeDef *huart;

    if (port >= RS485_PORT_NUM)
    {
        return HAL_ERROR;
    }

    huart = g_rs485[port].huart;

    (void)HAL_UART_AbortReceive(huart); /* 先停掉旧的接收 */

    huart->Init.BaudRate = baud;

    if (parity == RS485_PARITY_EVEN)
    {
        huart->Init.Parity = UART_PARITY_EVEN;
        huart->Init.WordLength = UART_WORDLENGTH_9B;
    }
    else if (parity == RS485_PARITY_ODD)
    {
        huart->Init.Parity = UART_PARITY_ODD;
        huart->Init.WordLength = UART_WORDLENGTH_9B;
    }
    else
    {
        huart->Init.Parity = UART_PARITY_NONE;
        huart->Init.WordLength = UART_WORDLENGTH_8B;
    }

    huart->Init.StopBits = (stopbits == RS485_STOP_2) ? UART_STOPBITS_2 : UART_STOPBITS_1;
    huart->Init.Mode = UART_MODE_TX_RX;
    huart->Init.HwFlowCtl = UART_HWCONTROL_NONE;
    huart->Init.OverSampling = UART_OVERSAMPLING_16;

    if (HAL_UART_Init(huart) != HAL_OK)
    {
        return HAL_ERROR;
    }

    g_rs485[port].baud = baud;     /* 发送超时按新波特率算 */
    RS485_StartRx(&g_rs485[port]); /* 重新挂接收 */

    return HAL_OK;
}

/* ========================== ③ HAL 中断回调 ========================== */

/* ---------- 3.1 发送完成（TC 中断）----------
 *   走的是 UART 的 TC 中断，此时最后一个停止位已经完整移出，
 *   这一刻切回接收最安全（挂 DMA 完成中断会截断停止位）。 */
void HAL_UART_TxCpltCallback(UART_HandleTypeDef *huart)
{
    RS485_Port_t *p = RS485_GetPort(huart);

    if (p == NULL)
    {
        return; /* 不是 485 口（例如调试串口），放过 */
    }

    RS485_DE_RX(p);
    p->tx_busy = 0U;
    RS485_StartRx(p);
}

/* ---------- 3.2 收到一帧（IDLE 空闲中断 或 缓冲填满）---------- */
void HAL_UARTEx_RxEventCallback(UART_HandleTypeDef *huart, uint16_t Size)
{
    RS485_Port_t *p = RS485_GetPort(huart);

    if ((p == NULL) || (Size == 0U) || (Size > RS485_RX_BUF_SIZE))
    {
        return;
    }

    RS485_RxCallback(p, p->rx_buf, Size); /* 把数据交给上层 */
    RS485_StartRx(p);                     /* 重新武装接收 */
}

/* ---------- 3.3 总线噪声导致的错误（ORE/FE/NE/PE）----------
 *   不清理标志并重挂接收的话，这一路会永久收不到数据。 */
void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart)
{
    RS485_Port_t *p = RS485_GetPort(huart);

    if (p == NULL)
    {
        return;
    }

    __HAL_UART_CLEAR_OREFLAG(huart);
    __HAL_UART_CLEAR_NEFLAG(huart);
    __HAL_UART_CLEAR_FEFLAG(huart);
    __HAL_UART_CLEAR_PEFLAG(huart);

    RS485_DE_RX(p);
    p->tx_busy = 0U;
    RS485_StartRx(p);
}

/* ========================== ④ 内部工具函数 ========================== */

/* ---------- 4.1 按串口句柄反查端口对象 ---------- */
static RS485_Port_t *RS485_GetPort(UART_HandleTypeDef *huart)
{
    uint8_t i;

    for (i = 0U; i < RS485_PORT_NUM; i++)
    {
        if (g_rs485[i].huart == huart)
        {
            return &g_rs485[i];
        }
    }
    return NULL;
}

/* ---------- 4.2 挂上 DMA 空闲接收 ----------
 *   关掉半满(HT)中断，否则一帧会被拆成两段回调。 */
static void RS485_StartRx(RS485_Port_t *p)
{
    if (p->huart->RxState != HAL_UART_STATE_READY)
    {
        (void)HAL_UART_AbortReceive(p->huart); /* 兜底：上次 DMA 还没停 */
    }

    if (HAL_UARTEx_ReceiveToIdle_DMA(p->huart, p->rx_buf, RS485_RX_BUF_SIZE) == HAL_OK)
    {
        if (p->huart->hdmarx != NULL)
        {
            __HAL_DMA_DISABLE_IT(p->huart->hdmarx, DMA_IT_HT);
        }
    }
}

/* ====================== ⑤ 弱函数默认实现 ======================
 *   由 Middle 层重写成"把数据放进队列"；
 *   如果没人重写，就是下面这个空函数，不会报错。 */
__weak void RS485_RxCallback(RS485_Port_t *port, const uint8_t *data, uint16_t len)
{
    (void)port;
    (void)data;
    (void)len;
}
