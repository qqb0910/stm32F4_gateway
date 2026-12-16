/* ==================================================================
 * 文件：App/App_Task.c
 * 作用：三个任务 + 启动入口
 *
 *   任务1 采集：RS485 读寄存器 + 解析 -> 更新变量（不发送）
 *   任务2 网络：W5500 / MQTT 连接、重连、收发字节
 *   任务3 上报：定时组 JSON 发出、处理下发、指示灯
 *
 * 任务间只有两个队列：
 *   s_q_pub : 上报任务 -> 网络任务   （要发出的 JSON）
 *   s_q_rx  : 网络任务 -> 上报任务   （收到的下发消息）
 *
 * 数据一致性：
 *   上报任务每次组包都从 App_Device.c 的变量现取现组，
 *   所以发出去的一定是"最近一次采集到的值"，不会发历史缓存。
 * ================================================================== */
#include "App_Task.h"

#include "Gateway_Config.h"
#include "App_Device.h"
#include "Int_Net.h"
#include "Int_MQTT.h"
#include "Mid_RS485.h"
#include "Led.h"
#include "Com_Debug.h"

#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"

#include "iwdg.h"

#include <string.h>

/* ==================================================================
 *  一、任务参数（只在这里定义一次，配置里不再重复）
 * ================================================================== */

/* ---------------- RS485 采集任务 ---------------- */
void App_Collect_Task(void *pvParameters);
#define App_Collect_Task_Name       "App_Collect"
#define App_Collect_STACK_DEPTH     1024    /* 栈深度，单位 word */
#define App_Collect_TASK_PRIORITY   2       /* 优先级，数值越大越高 */
#define App_Collect_SCAN_MS         20      /* 扫描各设备采集周期的间隔 */

/* ---------------- 网络任务 ---------------- */
void App_Net_Task(void *pvParameters);
#define App_Net_Task_Name           "App_Net"
#define App_Net_STACK_DEPTH         2048    /* 8KB：网络栈 + 回调 Mqtt_OnMessage 各有一个 Msg_t，需放下两个 */
#define App_Net_TASK_PRIORITY       3
#define App_Net_WAIT_MS             30      /* 等发送队列的最长时间 */

/* ---------------- 上报任务 ---------------- */
void App_Report_Task(void *pvParameters);
#define App_Report_Task_Name        "App_Report"
#define App_Report_STACK_DEPTH      2048    /* 8KB：json[MSG_PAY_LEN] + Msg_t 都在本任务栈上 */
#define App_Report_TASK_PRIORITY    4
#define App_Report_TICK_MS          50      /* 本任务节拍 */

/* ---------------- 指示灯 ---------------- */
#define LED_BLINK_MS                500     /* 正常慢闪 */
#define LED_FAST_MS                 100     /* 异常快闪 */

/* ==================================================================
 *  二、队列与内部工具
 * ================================================================== */
#define MSG_TOPIC_LEN   48U         /* 主题最大长度 */
#define MSG_PAY_LEN     2048U       /* 报文最大长度（单条 JSON 上限）：须 < MQTT_TX_BUF - 主题 - 协议头，且受上报任务栈约束 */
#define Q_PUB_LEN       4U          /* 待发送队列深度：逐台上报、队列常空，4 足够 */
#define Q_RX_LEN        2U          /* 已接收队列深度 */

typedef struct
{
    char     topic[MSG_TOPIC_LEN];
    char     payload[MSG_PAY_LEN];
    uint16_t len;
} Msg_t;

static QueueHandle_t s_q_pub = NULL;    /* 上报任务 -> 网络任务 */
static QueueHandle_t s_q_rx  = NULL;    /* 网络任务 -> 上报任务 */

/* 连上 MQTT 后立刻补一轮上报 */
static volatile uint8_t s_report_req = 1U;

/* 指示灯闪烁计数器 */
static uint8_t s_work_cnt = 0U;
static uint8_t s_net_cnt  = 0U;

/* 看门狗心跳：三个任务各自定期递增。
 * 上报任务检测到三个心跳都在变化才喂狗；任一任务卡死心跳停更 → 停止喂狗 → 看门狗复位。 */
static volatile uint32_t s_hb_collect = 0U;
static volatile uint32_t s_hb_net     = 0U;
static volatile uint32_t s_hb_report  = 0U;

/* ------------------------------------------------------------------
 * Pub_SendLatest —— 把一包放进发送队列
 * 队列满时丢掉最旧的一包、换成这一包，保证发出去的是最新数据
 * ------------------------------------------------------------------ */
static void Pub_SendLatest(const Msg_t *m)
{
    Msg_t drop;

    if (xQueueSend(s_q_pub, m, 0) != pdTRUE)
    {
        (void)xQueueReceive(s_q_pub, &drop, 0);     /* 丢掉最旧的一包 */
        (void)xQueueSend(s_q_pub, m, 0);            /* 换成最新的 */
    }
}

/* ------------------------------------------------------------------
 * Mqtt_OnMessage —— MQTT 收到消息的回调
 * 运行在网络任务的 MQTTYield 里，只做拷贝和投递，不做业务
 * ------------------------------------------------------------------ */
static void Mqtt_OnMessage(MessageData *msg_data)
{
    MQTTMessage *msg;
    MQTTString  *tp;
    static Msg_t m; /* static：回调在网络任务栈上执行，避免大对象反复占栈导致溢出 */
    uint16_t     n;

    if ((msg_data == NULL) || (msg_data->message == NULL))
    {
        return;
    }

    msg = (MQTTMessage *)msg_data->message;
    tp  = msg_data->topicName;

    /* 主题转成 C 字符串。
     * 注意：Paho 库解析收到的报文时（readMQTTLenString）cstring 恒为 NULL，
     * 主题实际放在 lenstring 里，所以这里必须优先用 lenstring 取，
     * 否则主题永远是空字符串，设备的 strstr 过滤永远匹配不上 */
    if ((tp != NULL) && (tp->lenstring.data != NULL) && (tp->lenstring.len > 0))
    {
        n = (uint16_t)tp->lenstring.len;
        if (n >= MSG_TOPIC_LEN)
        {
            n = (uint16_t)(MSG_TOPIC_LEN - 1U);
        }
        memcpy(m.topic, tp->lenstring.data, n);
        m.topic[n] = '\0';
    }
    else if ((tp != NULL) && (tp->cstring != NULL))
    {
        n = (uint16_t)strlen(tp->cstring);
        if (n >= MSG_TOPIC_LEN)
        {
            n = (uint16_t)(MSG_TOPIC_LEN - 1U);
        }
        memcpy(m.topic, tp->cstring, n);
        m.topic[n] = '\0';
    }
    else
    {
        m.topic[0] = '\0';
    }

    /* 报文拷贝一份，交给上报任务去解析 */
    n = (uint16_t)msg->payloadlen;
    if (n >= MSG_PAY_LEN)
    {
        n = (uint16_t)(MSG_PAY_LEN - 1U);
    }
    memcpy(m.payload, msg->payload, n);
    m.payload[n] = '\0';
    m.len = n;

    (void)xQueueSend(s_q_rx, &m, 0);        /* 队列满就丢，不阻塞网络 */
}

/* ------------------------------------------------------------------
 * Led_Service —— 两个指示灯
 *   WORK：正常慢闪 LED_BLINK_MS，异常快闪 LED_FAST_MS
 *   NET ：网线断=灭，有网无MQTT=慢闪，全部就绪=常亮
 * ------------------------------------------------------------------ */
static void Led_Service(void)
{
    uint8_t err = 0U;
    uint8_t div;

    if ((Int_Net_LinkCached() == 0U) ||
        (Int_Mqtt_IsOnline() == 0U) ||
        (Dev_HasErr() != 0))
    {
        err = 1U;
    }

    /* WORK 灯 */
    div = (err != 0U) ? (uint8_t)(LED_FAST_MS / App_Report_TICK_MS)
                      : (uint8_t)(LED_BLINK_MS / App_Report_TICK_MS);
    if (div == 0U)
    {
        div = 1U;
    }

    s_work_cnt++;
    if (s_work_cnt >= div)
    {
        s_work_cnt = 0U;
        Int_LED_Toggle(WORK_GPIO_Port, WORK_Pin);
    }

    /* NET 灯 */
    if (Int_Net_LinkCached() == 0U)
    {
        s_net_cnt = 0U;
        HAL_GPIO_WritePin(NET_GPIO_Port, NET_Pin, GPIO_PIN_RESET);
    }
    else if (Int_Mqtt_IsOnline() == 0U)
    {
        div = (uint8_t)(LED_BLINK_MS / App_Report_TICK_MS);
        if (div == 0U)
        {
            div = 1U;
        }

        s_net_cnt++;
        if (s_net_cnt >= div)
        {
            s_net_cnt = 0U;
            Int_LED_Toggle(NET_GPIO_Port, NET_Pin);
        }
    }
    else
    {
        s_net_cnt = 0U;
        HAL_GPIO_WritePin(NET_GPIO_Port, NET_Pin, GPIO_PIN_SET);
    }
}

/* ==================================================================
 *  三、任务实现
 * ================================================================== */

/* ------------------------------------------------------------------
 * 采集任务
 *   只做一件事：到点就让大家去读寄存器，读到的值写进变量
 *   不发送、不组包、不碰网络
 * ------------------------------------------------------------------ */
void App_Collect_Task(void *pvParameters)
{
    (void)pvParameters;

    vTaskDelay(pdMS_TO_TICKS(1000));        /* 等系统起来 */

    for (;;)
    {
        /* DE 卡死兜底：TC 中断万一丢了，靠它把方向脚拉回接收，
         * 不调用的话这一路 RS485 会永久不再响应 */
        Mid485_Poll();

        Dev_PollAll();                      /* 到各自周期的设备会被读取 */

        s_hb_collect++;                     /* 采集任务心跳 */
        vTaskDelay(pdMS_TO_TICKS(App_Collect_SCAN_MS));
    }
}

/* 带心跳的延时：把长延时拆成 100ms 小段，每段递增网络任务心跳。
 * 否则 MQTT 重连退避最长 60s 期间心跳停更，会被看门狗当成卡死而复位。 */
static void Net_DelayWithHeartbeat(uint32_t ms)
{
    while (ms > 0U)
    {
        uint32_t step = (ms > 100U) ? 100U : ms;
        s_hb_net++;
        vTaskDelay(pdMS_TO_TICKS(step));
        ms -= step;
    }
}

/* ------------------------------------------------------------------
 * 网络任务
 *   只做网络：链路检测、连接、重连、发队列里的包、收消息
 *   阻塞等队列，让低优先级任务有机会运行
 * ------------------------------------------------------------------ */
void App_Net_Task(void *pvParameters)
{
    uint32_t backoff   = MQTT_RECONNECT_MS;
    uint8_t  last_link = 0xFFU;
    uint8_t  link;
    Msg_t    m;

    (void)pvParameters;

    Int_Mqtt_SetCallback(Mqtt_OnMessage);

    vTaskDelay(pdMS_TO_TICKS(500));
    Int_Net_Init();                         /* W5500 复位 + 静态 IP */

    for (;;)
    {
        s_hb_net++;                     /* 网络任务心跳 */

        /* ---------- 网线状态变化时打印一次 ---------- */
        link = Int_Net_LinkIsUp();
        if (link != last_link)
        {
            if (link != 0U)
            {
                debug_printf("[NET] link UP");
            }
            else
            {
                debug_printf("[NET] link DOWN, mqtt closed");
            }
            last_link = link;
        }

        if (link == 0U)
        {
            /* 链路断了就主动断开 MQTT，让状态清零：
             * 否则 IsOnline 仍为 1，上报任务会一直往队列投包，白丢数据 */
            if (Int_Mqtt_IsOnline() != 0U)
            {
                Int_Mqtt_Disconnect();
            }

            Net_DelayWithHeartbeat(500U);
            continue;
        }

        /* ---------- 没连上就重连（间隔翻倍，封顶 60s） ---------- */
        if (Int_Mqtt_IsOnline() == 0U)
        {
            if (Int_Mqtt_Connect() != 0)
            {
                debug_printf("[NET] mqtt connect fail, wait %ums", (unsigned)backoff);
                Net_DelayWithHeartbeat(backoff);
                backoff = (backoff * 2U > 60000U) ? 60000U : (backoff * 2U);
                continue;
            }

            debug_printf("[NET] mqtt connected");

            backoff = MQTT_RECONNECT_MS;
            (void)xQueueReset(s_q_pub);     /* 丢掉断线期间积压的旧包 */
            s_report_req = 1U;              /* 连上立刻补一轮最新数据 */
        }

        /* ---------- 发一包 ---------- */
        if (xQueueReceive(s_q_pub, &m, pdMS_TO_TICKS(App_Net_WAIT_MS)) == pdTRUE)
        {
            if (Int_Mqtt_Publish(m.topic, (const uint8_t *)m.payload, m.len) != 0)
            {
                debug_printf("[NET] pub fail");
            }
            else
            {
                debug_printf("[NET] pub %s", m.payload);
            }
        }

        /* ---------- 收消息 + 保活心跳 ---------- */
        if (Int_Mqtt_Yield(10U) < 0)
        {
            debug_printf("[NET] mqtt lost, reconnecting");
            Int_Mqtt_Disconnect();
        }
    }
}

/* ------------------------------------------------------------------
 * 上报任务
 *   逐台上报：每台间隔 = 上报周期 / 设备数，一轮正好 REPORT_PERIOD_MS 发完；
 *   同时处理下发消息、刷指示灯
 * ------------------------------------------------------------------ */
void App_Report_Task(void *pvParameters)
{
    TickType_t last_one = 0U;
    char       json[MSG_PAY_LEN];
    Msg_t      m;
    uint8_t    idx = 0U;        /* 本轮上报到第几台设备 */
    uint16_t   len;
    uint32_t   wd_last_c = 0U;  /* 看门狗：上次看到的各任务心跳值 */
    uint32_t   wd_last_n = 0U;
    uint32_t   wd_last_r = 0U;

    (void)pvParameters;

    for (;;)
    {
        TickType_t now = xTaskGetTickCount();
        uint8_t    devn = Dev_Count();
        uint32_t   gap;

        s_hb_report++;          /* 上报任务心跳 */

        /* 每台间隔 = 上报周期 / 设备数，保证一轮正好 REPORT_PERIOD_MS 发完：
         *   1 台  -> 30s 发一次
         *   30 台 -> 每 1s 发一台，30s 轮一圈
         * 队列有空位才投（发完上一包才继续），实现"发一台、清一台"。
         * 刚连上时 s_report_req=1，立即发第一台。 */
        gap = (devn > 0U) ? ((uint32_t)REPORT_PERIOD_MS / devn) : (uint32_t)REPORT_PERIOD_MS;
        if (gap < App_Report_TICK_MS)
        {
            gap = App_Report_TICK_MS;
        }

        if ((devn > 0U) && (Int_Mqtt_IsOnline() != 0U) &&
            ((s_report_req != 0U) || ((now - last_one) >= pdMS_TO_TICKS(gap))) &&
            (uxQueueSpacesAvailable(s_q_pub) > 0U))
        {
            /* 现取现组：拿到的就是最近一次采集的值 */
            const char *topic = Dev_GetJson(idx, json, (uint16_t)sizeof(json));

            if (topic != NULL)
            {
                len = (uint16_t)strlen(json);
                if (len < MSG_PAY_LEN)
                {
                    strncpy(m.topic, topic, MSG_TOPIC_LEN - 1U);
                    m.topic[MSG_TOPIC_LEN - 1U] = '\0';
                    memcpy(m.payload, json, len);
                    m.payload[len] = '\0';
                    m.len = len;

                    Pub_SendLatest(&m);
                }
            }

            s_report_req = 0U;                          /* 连上后第一包已补，清标志 */
            idx = (uint8_t)((idx + 1U) % devn);          /* 轮到下一台 */
            last_one = now;
        }

        /* ---------- 处理收到的下发消息 ---------- */
        while (xQueueReceive(s_q_rx, &m, 0) == pdTRUE)
        {
            Dev_OnMessage(m.topic, m.payload, m.len);
        }

        /* ---------- 看门狗：三个任务心跳都在变化才喂，任一卡死就停喂 → 复位 ---------- */
        if ((s_hb_collect != wd_last_c) &&
            (s_hb_net     != wd_last_n) &&
            (s_hb_report  != wd_last_r))
        {
            (void)HAL_IWDG_Refresh(&hiwdg);
            wd_last_c = s_hb_collect;
            wd_last_n = s_hb_net;
            wd_last_r = s_hb_report;
        }

        /* ---------- 指示灯 ---------- */
        Led_Service();

        vTaskDelay(pdMS_TO_TICKS(App_Report_TICK_MS));
    }
}

/* ==================================================================
 *  四、启动入口
 * ================================================================== */
void App_Task_Init(void)
{
    /* ① 底层驱动 */
    Int_Net_LockInit();         /* W5500 的 SPI 互斥量 */
    Mid485_Init();              /* RS485：按配置设波特率/校验/停止位 */

    /* ② 设备变量与互斥 */
    Dev_Init();

    /* ③ 任务间队列 */
    s_q_pub = xQueueCreate(Q_PUB_LEN, sizeof(Msg_t));
    s_q_rx  = xQueueCreate(Q_RX_LEN,  sizeof(Msg_t));
    configASSERT(s_q_pub != NULL);
    configASSERT(s_q_rx != NULL);

    /* ④ 创建三个任务 */
    xTaskCreate(App_Collect_Task, App_Collect_Task_Name,
                App_Collect_STACK_DEPTH, NULL, App_Collect_TASK_PRIORITY, NULL);

    xTaskCreate(App_Net_Task, App_Net_Task_Name,
                App_Net_STACK_DEPTH, NULL, App_Net_TASK_PRIORITY, NULL);

    xTaskCreate(App_Report_Task, App_Report_Task_Name,
                App_Report_STACK_DEPTH, NULL, App_Report_TASK_PRIORITY, NULL);

    debug_printf("[SYS] boot ok, dev=%u, heap=%u",
                 (unsigned)Dev_Count(),
                 (unsigned)xPortGetFreeHeapSize());

    /* ⑤ 启动调度器前先喂一次狗，避免初始化阶段（任务还没跑起来）超时 */
    (void)HAL_IWDG_Refresh(&hiwdg);
    vTaskStartScheduler();

    debug_printf("[SYS] scheduler start failed, check heap");
    while (1)
    {
    }
}
