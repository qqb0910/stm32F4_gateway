/* ==================================================================
 * 文件：App/App_Device.c
 * 作用：所有 RS485 设备都在这一个文件里
 *
 * ==================================================================
 *  本文件分成三段，改东西前先看这里：
 *
 *  ┌─ 第一段 ─────────────────────────────────────────────────────┐
 *  │ 框架代码：不要改（设备表结构、加锁宏、错误标记宏）           │
 *  ├─ 第二段 ─────────────────────────────────────────────────────┤
 *  │ 你的设备：可以改（参数、变量、Poll、Json、Msg、设备表）       │
 *  ├─ 第三段 ─────────────────────────────────────────────────────┤
 *  │ 框架代码：不要改（对外 6 个接口：Init/Count/PollAll/...      │
 *  └─────────────────────────────────────────────────────────────┘
 *
 * ==================================================================
 *  加一台设备只要动第二段的两处：
 *   1) 复制"设备 1"那一整块，改成设备 2
 *   2) 在 g_devs[] 里加一行
 *  第一段和第三段一个字都不用碰。
 *
 * ==================================================================
 *  三个设备函数的分工（第二段里写）：
 *    Poll()  采集：读寄存器 + 换算，只更新变量，不发送
 *            由采集任务按 TH_PERIOD_MS 周期调用
 *    Json()  组包：把变量当前值组成 JSON
 *            由上报任务按 REPORT_PERIOD_MS 周期调用
 *    Msg()   下发：处理服务端消息（不需要就填 NULL）
 *
 *  因为 Json() 每次现取现组，所以上报的一定是最近一次采集的值。
 *
 * ==================================================================
 *  日志只由 Com/Com_Debug.h 的 DEBUG_ENABLE 控制
 * ================================================================== */
#include "App_Device.h"
#include "Gateway_Config.h"
#include "Mid_Modbus.h"
#include "Com_Debug.h"

#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"

/* ###############################################################
 * #
 * #   第一段：框架代码 —— 不要修改
 * #
 * ############################################################### */

/* 设备表的结构：每台设备一行
 * poll/json 必须实现，msg 可以为 NULL */
typedef struct
{
    const char *name;                                                  /* 日志用，纯 ASCII */
    const char *topic;                                                 /* 上报主题 */
    uint8_t bus;                                                       /* 总线 1 / 2 */
    uint8_t addr;                                                      /* 从站地址 */
    uint32_t period_ms;                                                /* 采集周期 */
    void (*poll)(void);                                                /* 采集 + 解析 */
    void (*json)(char *buf, uint16_t size);                            /* 组 JSON */
    void (*msg)(const char *topic, const char *payload, uint16_t len); /* 可为 NULL */
} Dev_t;

/* 变量读写锁：采集任务写、上报任务读，防止读到改了一半的数 */
static SemaphoreHandle_t s_lock = NULL;

#define DEV_LOCK()                                       \
    do                                                   \
    {                                                    \
        if (s_lock != NULL)                              \
        {                                                \
            (void)xSemaphoreTake(s_lock, portMAX_DELAY); \
        }                                                \
    } while (0)
#define DEV_UNLOCK()                      \
    do                                    \
    {                                     \
        if (s_lock != NULL)               \
        {                                 \
            (void)xSemaphoreGive(s_lock); \
        }                                 \
    } while (0)

/* 错误标记：改为函数实现（见第三段），每台设备一个标志，
 * 大小跟随设备表，没有数量上限，带越界保护。
 * 设备段用法不变：DEV_SET_ERR(idx, err) */
static void Dev_SetErr(uint8_t idx, uint8_t err);
#define DEV_SET_ERR(idx, err) Dev_SetErr((idx), (err))

/* ###############################################################
 * #
 * #   第二段：你的设备 —— 可以随便改
 * #
 * ############################################################### */

/* ==================================================================
 *  设备 1：温湿度
 * ================================================================== */

/* ---------- 1.1 参数 ---------- */
#define TH_BUS 2      /* 挂第几路：1 或 2 */
#define TH_ADDR 0x02  /* 从站地址 */
#define TH_FUNC 0x03  /* 0x03 保持寄存器 / 0x04 输入寄存器 */
#define TH_REG 0x0000 /* 起始寄存器 */
#define TH_NUM 2      /* 一次读几个 */
/* 采集周期 TH_PERIOD_MS 在 Gateway_Config.h，和上报周期放在一起 */

/* 设备索引：和 g_devs[] 里的行号对应，从 0 开始 */
#define IDX_TH 0U

/* ---------- 1.2 变量 ---------- */
static float g_th_temp = 0.0f;   /* 温度 */
static float g_th_humi = 0.0f;   /* 湿度 */
static uint8_t g_th_online = 0U; /* 1 = 在线，0 = 读失败 */

/* ---------- 1.3 采集：读寄存器 + 换算 ----------
 * 只更新变量，不发送
 * 由采集任务按 TH_PERIOD_MS 调用
 * 这个函数要改（换寄存器、换算系数、设备就改这里）
 * -------------------------------------------------- */
static void TH_Poll(void)
{
    uint16_t regs[TH_NUM] = {0};
    Modbus_Status_t st;

    st = Modbus_Read(TH_BUS, TH_ADDR, TH_FUNC, TH_REG, TH_NUM, regs);

    if (st != MODBUS_OK)
    {
        DEV_LOCK();
        g_th_online = 0U; /* 保留上次的值，标记离线 */
        DEV_UNLOCK();

        DEV_SET_ERR(IDX_TH, 1U);
        debug_printf("[TH ] read fail, err=%d (addr/baud/parity/A-B)", (int)st);
        return;
    }

    DEV_LOCK();
    g_th_temp = (float)regs[0] / 10.0f; /* 换算成实际温度 */
    g_th_humi = (float)regs[1] / 10.0f; /* 换算成实际湿度 */
    g_th_online = 1U;
    DEV_UNLOCK();

    DEV_SET_ERR(IDX_TH, 0U);
    debug_printf("[TH ] temp=%.1f humi=%.1f", (double)g_th_temp, (double)g_th_humi);
}

/* ---------- 1.4 组包：变量 -> JSON ----------
 * 加锁读取，保证是一组完整数据
 * 由上报任务按 REPORT_PERIOD_MS 调用
 * 上报格式不满意就改这个函数
 * -------------------------------------------------- */
static void TH_Json(char *buf, uint16_t size)
{
    DEV_LOCK();

    if (g_th_online != 0U)
    {
        (void)snprintf(buf, size,
                       "{\"dev\":\"TH\",\"online\":1,\"temp\":%.1f,\"humi\":%.1f}",
                       (double)g_th_temp, (double)g_th_humi);
    }
    else
    {
        (void)snprintf(buf, size, "{\"dev\":\"TH\",\"online\":0}");
    }

    DEV_UNLOCK();
}

/* ---------- 1.5 下发解析 ----------
 * 不需要处理下发，就把设备表里这一项写成 NULL
 * -------------------------------------------------- */
static void TH_Msg(const char *topic, const char *payload, uint16_t len)
{
    if (strstr(topic, "TH") == NULL)
    {
        return; /* 不是发给本设备的，跳过 */
    }

    debug_printf("[TH ] rx %u bytes: %.*s", (unsigned)len, (int)len, payload);

    /* 在这里自己解析，比如收到 {"cmd":"xxx"} 后改自己的变量 */
}

/* ==================================================================
 *  设备 2：电表（模板，取消注释即可用）
 * ------------------------------------------------------------------
 *#define M1_BUS          1
 *#define M1_ADDR         0x01
 *#define M1_FUNC         0x03
 *#define M1_REG          0x0000
 *#define M1_NUM          2
 *#define IDX_M1          1U
 *
 * static float g_m1_volt = 0.0f;
 * static float g_m1_curr = 0.0f;
 *
 * static void M1_Poll(void)
 * {
 *     uint16_t regs[M1_NUM] = {0};
 *
 *     if (Modbus_Read(M1_BUS, M1_ADDR, M1_FUNC, M1_REG, M1_NUM, regs) != MODBUS_OK)
 *     {
 *         DEV_SET_ERR(IDX_M1, 1U);
 *         debug_printf("[M1 ] read fail");
 *         return;
 *     }
 *
 *     DEV_LOCK();
 *     g_m1_volt = (float)regs[0] / 10.0f;
 *     g_m1_curr = (float)regs[1] / 100.0f;
 *     DEV_UNLOCK();
 *
 *     DEV_SET_ERR(IDX_M1, 0U);
 *     debug_printf("[M1 ] volt=%.1f curr=%.2f", (double)g_m1_volt, (double)g_m1_curr);
 * }
 *
 * static void M1_Json(char *buf, uint16_t size)
 * {
 *     DEV_LOCK();
 *     (void)snprintf(buf, size, "{\"dev\":\"M1\",\"volt\":%.1f,\"curr\":%.2f}",
 *                    (double)g_m1_volt, (double)g_m1_curr);
 *     DEV_UNLOCK();
 * }
 *
 * 然后到 Gateway_Config.h 加一行：
 *     #define M1_PERIOD_MS    2000
 * ================================================================== */

/* ==================================================================
 *  设备表：每加一台设备，就在下面加一行（顺序 = IDX_xxx 的编号）
 * ================================================================== */
static const Dev_t g_devs[] =
    {
        /*  名字   上报主题           总线 地址  采集周期     采集      组包     下发   */
        {"TH", MQTT_PUB_TOPIC, 2, 0x02, TH_PERIOD_MS, TH_Poll, TH_Json, TH_Msg},

        /* 电表加在这里：
         * { "M1", MQTT_PUB_TOPIC, 1, 0x01, M1_PERIOD_MS, M1_Poll, M1_Json, NULL },
         */
};

/* ###############################################################
 * #
 * #   第三段：框架代码 —— 不要修改
 * #
 * ############################################################### */

#define DEV_NUM ((uint8_t)(sizeof(g_devs) / sizeof(g_devs[0])))

/* 每台设备一个错误标志，大小跟随设备表，不再需要 DEV_MAX 上限 */
static uint8_t s_err_flag[DEV_NUM];

/* 设置 / 清除某台设备的读取错误标志（给 WORK 指示灯用）。
 * 带越界保护，idx 写错也不会踩内存。 */
static void Dev_SetErr(uint8_t idx, uint8_t err)
{
    if (idx < DEV_NUM)
    {
        s_err_flag[idx] = (err != 0U) ? 1U : 0U;
    }
}

/* 初始化：建互斥量。启动时调用一次 */
void Dev_Init(void)
{
    s_lock = xSemaphoreCreateMutex();
    memset(s_err_flag, 0, sizeof(s_err_flag));

    configASSERT(s_lock != NULL);

    debug_printf("[DEV] %u device(s) registered", (unsigned)DEV_NUM);
}

/* 设备数量 */
uint8_t Dev_Count(void)
{
    return DEV_NUM;
}

/* 采集：遍历所有设备，谁的采集周期到了就去读谁 */
void Dev_PollAll(void)
{
    static TickType_t last[DEV_NUM];
    TickType_t now = xTaskGetTickCount();
    uint8_t i;

    for (i = 0U; i < DEV_NUM; i++)
    {
        if ((now - last[i]) >= pdMS_TO_TICKS(g_devs[i].period_ms))
        {
            last[i] = now; /* 先记时间，避免读得慢导致连读 */
            g_devs[i].poll();
        }
    }
}

/* 取第 idx 台设备的最新数据，组 JSON 到 buf，返回上报主题 */
const char *Dev_GetJson(uint8_t idx, char *buf, uint16_t size)
{
    if ((idx >= DEV_NUM) || (buf == NULL) || (size == 0U))
    {
        return NULL;
    }

    g_devs[idx].json(buf, size);
    return g_devs[idx].topic;
}

/* 下发消息分发给各设备（各设备自己判断是不是发给它的） */
void Dev_OnMessage(const char *topic, const char *payload, uint16_t len)
{
    uint8_t i;

    for (i = 0U; i < DEV_NUM; i++)
    {
        if (g_devs[i].msg != NULL)
        {
            g_devs[i].msg(topic, payload, len);
        }
    }
}

/* 是否有设备读取异常 */
int8_t Dev_HasErr(void)
{
    uint8_t i;

    for (i = 0U; i < DEV_NUM; i++)
    {
        if (s_err_flag[i] != 0U)
        {
            return 1;
        }
    }
    return 0;
}
