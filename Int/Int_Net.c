/* ==================================================================
 * 文件：Int/Int_Net.c
 * 作用：W5500 初始化 / 链路检测 / SPI 互斥
 *
 * IP、掩码、网关、MAC 全在 Config/Gateway_Config.h 的第二段。
 * 链路状态取自 W5500 的 PHYCFGR 寄存器 bit0（LNK）。
 * ================================================================== */
#include "Int_Net.h"
#include "Gateway_Config.h"
#include "Com_Debug.h"

#include "main.h"
#include "spi.h"
#include "wizchip_conf.h"
#include "socket.h"

#include "FreeRTOS.h"
#include "semphr.h"

/* ---------------- SPI 访问互斥 ---------------- */
static SemaphoreHandle_t s_spi_mutex = NULL;

void Int_Net_LockInit(void)
{
    if (s_spi_mutex == NULL)
    {
        s_spi_mutex = xSemaphoreCreateMutex();
        configASSERT(s_spi_mutex != NULL);
    }
}

void Int_Net_Lock(void)
{
    if (s_spi_mutex != NULL)
    {
        (void)xSemaphoreTake(s_spi_mutex, portMAX_DELAY);
    }
}

void Int_Net_Unlock(void)
{
    if (s_spi_mutex != NULL)
    {
        (void)xSemaphoreGive(s_spi_mutex);
    }
}

/* ---------------- 硬件复位 ---------------- */
static void Net_HardwareReset(void)
{
    HAL_GPIO_WritePin(W5500_RST_GPIO_Port, W5500_RST_Pin, GPIO_PIN_RESET);
    HAL_Delay(10);
    HAL_GPIO_WritePin(W5500_RST_GPIO_Port, W5500_RST_Pin, GPIO_PIN_SET);
    HAL_Delay(50);
}

/* ---------------- 初始化 ---------------- */
void Int_Net_Init(void)
{
    /* socket 缓冲各 2KB */
    uint8_t txsize[8] = { 2, 2, 2, 2, 2, 2, 2, 2 };
    uint8_t rxsize[8] = { 2, 2, 2, 2, 2, 2, 2, 2 };

    uint8_t mac[6] = NET_MAC;
    uint8_t ip[4]  = NET_IP;
    uint8_t sub[4] = NET_MASK;
    uint8_t gw[4]  = NET_GW;

    Int_Net_Lock();

    Net_HardwareReset();
    use_register_function();
    wizchip_init(txsize, rxsize);

    setSHAR(mac);
    setGAR(gw);
    setSUBR(sub);
    setSIPR(ip);

    Int_Net_Unlock();

    debug_printf("[NET] w5500 ok, ip=%u.%u.%u.%u",
                 (unsigned)ip[0], (unsigned)ip[1], (unsigned)ip[2], (unsigned)ip[3]);
}

/* ---------------- 链路检测 ---------------- */
static volatile uint8_t s_link_cache = 0U;

uint8_t Int_Net_LinkIsUp(void)
{
    uint8_t up;

    Int_Net_Lock();
    up = ((getPHYCFGR() & PHYCFGR_LNK_ON) != 0U) ? 1U : 0U;
    s_link_cache = up;
    Int_Net_Unlock();

    return up;
}

uint8_t Int_Net_LinkCached(void)
{
    return s_link_cache;
}
