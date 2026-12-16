/* ==================================================================
 * 文件：Config/Gateway_Config.h
 * 作用：工程全部配置，只改这一个文件
 *
 *   一、串口 / RS485     二、以太网        三、MQTT       四、周期
 *
 * 每个宏只在这里定义一次，别的文件只引用、不再重复定义。
 *
 * 日志：没有额外开关，只由 Com/Com_Debug.h 的 DEBUG_ENABLE 控制
 *       1 = 全打印，0 = 全不打印
 *
 * 任务参数（优先级/栈）在 App/App_Task.c 里，跟任务写在一起。
 * ================================================================== */
#ifndef GATEWAY_CONFIG_H
#define GATEWAY_CONFIG_H

#include "main.h"
#include "usart.h"

/* ==================================================================
 *  一、串口 / RS485
 *      手册 8N1 -> PARITY 0, STOP 1
 *      手册 8E1 -> PARITY 1, STOP 1
 *      手册 8O1 -> PARITY 2, STOP 1
 *      硬件：第1路 USART2(PD5/PD6) DE=PD7   第2路 UART5(PC12/PD2) DE=PD0
 * ================================================================== */

/* 第 1 路 */
#define RS485_1_BAUD        9600      /* 波特率 */
#define RS485_1_PARITY      0         /* 0=无 1=偶 2=奇 */
#define RS485_1_STOP        1         /* 1 或 2 */
#define RS485_1_TIMEOUT     300       /* 等从站回复，毫秒 */
#define RS485_1_RETRY       2         /* 失败重发次数 */

/* 第 2 路 */
#define RS485_2_BAUD        9600
#define RS485_2_PARITY      0
#define RS485_2_STOP        1
#define RS485_2_TIMEOUT     500       /* 超时，需满足第四段的周期约束 */
#define RS485_2_RETRY       2

/* ==================================================================
 *  二、以太网（静态 IP，不用 DHCP）
 * ================================================================== */
#define NET_MAC             { 0x00, 0x08, 0xDC, 0x11, 0x22, 0x33 }
#define NET_IP              { 192, 168, 2, 177 }
#define NET_MASK            { 255, 255, 255, 0 }
#define NET_GW              { 192, 168, 2, 1 }

/* ==================================================================
 *  三、MQTT（W5500 不解析域名，服务器必须填 IP）
 * ================================================================== */
#define MQTT_SERVER_IP      { 39, 105, 142, 58 }
#define MQTT_SERVER_PORT    1883
#define MQTT_CLIENT_ID      "gw_xauat_001"
#define MQTT_USER           "xauat"
#define MQTT_PASS           "123456"

/* 订阅主题表：一个主题占一行，想订几个加几个；最后必须保留 NULL 结尾。
 * 例：{"test_QQB_W5500", "push_message/TH", NULL} */
#define MQTT_SUB_TOPICS \
    { \
        "test_QQB_W5500", \
        "TH", \
        NULL \
    }

#define MQTT_PUB_TOPIC      "push_message"      /* 发布：默认上报主题 */

#define MQTT_KEEPALIVE      30                  /* 保活秒数 */
#define MQTT_RECONNECT_MS   3000                /* 重连起始间隔，失败翻倍，最大 60s */
#define MQTT_TX_BUF         2560
#define MQTT_RX_BUF         2048

/* ==================================================================
 *  四、周期
 *      采集：多久读一次寄存器，每台设备各一个
 *      上报：多久组一次 JSON 发出去，全局一个
 *      两个互不影响
 *
 *  ★ 约束：采集周期必须大于"一次最坏事务时间"，否则设备离线时
 *    会连续占着总线不放、日志也会连刷。计算公式：
 *
 *        采集周期  >  TIMEOUT × (RETRY + 1)
 *
 *    当前第 2 路：500 × (2+1) = 1500ms < 5000ms，满足。
 *    改超时或重试次数时，记得回来核对这里是否还够。
 * ================================================================== */
#define TH_PERIOD_MS        5000     /* 温湿度：采集周期 */
/* #define M1_PERIOD_MS     2000 */  /* 第二台设备：照这个加，同样要满足上式 */

#define REPORT_PERIOD_MS    30000    /* 所有设备：一轮上报周期；每台之间的间隔自动 = 该值 / 设备数 */

#endif /* GATEWAY_CONFIG_H */
