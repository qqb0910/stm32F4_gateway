/* ==================================================================
 * 文件：Int/Int_MQTT.c
 * 作用：MQTT 客户端（W5500 + MQTTPacket + Paho 精简客户端）
 *
 * 服务器、账号、主题全部在 Config/Gateway_Config.h 第三段。
 * 本层只做字节收发，重连策略在 App/App_MqttTask.c。
 * ================================================================== */
#include "Int_MQTT.h"
#include "Int_Net.h"
#include "Gateway_Config.h"

#include <string.h>

static Network s_network;
static MQTTClient s_client;
static uint8_t s_txbuf[MQTT_TX_BUF];
static uint8_t s_rxbuf[MQTT_RX_BUF];
static uint8_t s_online = 0U;
static messageHandler s_handler = NULL;

/* 订阅主题表（来自 Gateway_Config.h，NULL 结尾） */
static const char *s_sub_topics[] = MQTT_SUB_TOPICS;

/* ---------------- 关闭 socket ---------------- */
static void Mqtt_SocketClose(void)
{
    uint8_t sn = 2U; /* W5500 的 socket 编号：固定用 2 号（0~7 任选，这里约定成 2） */

    s_online = 0U;

    if (getSn_SR(sn) != SOCK_CLOSED)
    {
        (void)disconnect(sn); /* 先断开 TCP，再关闭 socket，避免留下残留连接 */
        (void)close(sn);
    }
}

void Int_Mqtt_SetCallback(messageHandler cb)
{
    s_handler = cb;
}

/* ---------------- 建立连接 ---------------- */
int8_t Int_Mqtt_Connect(void)
{
    MQTTPacket_connectData opts = MQTTPacket_connectData_initializer;
    uint8_t ip[4] = MQTT_SERVER_IP;
    int rc;

    Int_Net_Lock(); /* 建连过程独占 SPI，避免和其他网络访问交错 */

    s_online = 0U;
    Mqtt_SocketClose(); /* 先清掉上次可能残留的连接，从干净状态开始 */

    /* 1) TCP：先建一条到服务器的 TCP 连接（W5500 的 socket 层，还不是 MQTT） */
    NewNetwork(&s_network, 2);
    if (ConnectNetwork(&s_network, ip, MQTT_SERVER_PORT) != SOCK_OK)
    {
        Mqtt_SocketClose();
        Int_Net_Unlock();
        debug_printf("[MQTT] tcp fail %u.%u.%u.%u:%u",
                     (unsigned)ip[0], (unsigned)ip[1], (unsigned)ip[2], (unsigned)ip[3],
                     (unsigned)MQTT_SERVER_PORT);
        return -1;
    }

    /* 2) 客户端对象：把 MQTT 协议栈和 TCP 连接、收发缓冲绑在一起 */
    MQTTClientInit(&s_client, &s_network, 5000,
                   s_txbuf, sizeof(s_txbuf),
                   s_rxbuf, sizeof(s_rxbuf));

    opts.MQTTVersion = 4;
    opts.clientID.cstring = MQTT_CLIENT_ID;
    opts.keepAliveInterval = MQTT_KEEPALIVE;
    opts.cleansession = 1;
    opts.username.cstring = MQTT_USER;
    opts.password.cstring = MQTT_PASS;

    /* 3) CONNECT：按 MQTT 协议登录，账号/密码/保活时间在此提交给服务器 */
    rc = MQTTConnect(&s_client, &opts);
    if (rc != SUCCESSS)
    {
        Mqtt_SocketClose();
        Int_Net_Unlock();
        debug_printf("[MQTT] login fail rc=%d", rc);
        return -1;
    }

    /* 4) SUBSCRIBE：逐个订阅主题表里的所有主题，消息统一回到 s_handler */
    if (s_handler != NULL)
    {
        uint8_t i;

        for (i = 0U; s_sub_topics[i] != NULL; i++)
        {
            rc = MQTTSubscribe(&s_client, s_sub_topics[i], QOS0, s_handler);
            if (rc != SUCCESSS)
            {
                Mqtt_SocketClose();
                Int_Net_Unlock();
                debug_printf("[MQTT] sub fail %s rc=%d", s_sub_topics[i], rc);
                return -1;
            }
            debug_printf("[MQTT] sub ok %s", s_sub_topics[i]);
        }
    }

    s_online = 1U;

    Int_Net_Unlock();
    return 0;
}

/* ---------------- 主动断开 ---------------- */
void Int_Mqtt_Disconnect(void)
{
    Int_Net_Lock();

    if (s_online != 0U)
    {
        (void)MQTTDisconnect(&s_client);
    }
    Mqtt_SocketClose();

    Int_Net_Unlock();
}

/* ---------------- 发布 ---------------- */
int8_t Int_Mqtt_Publish(const char *topic, const uint8_t *payload, uint16_t len)
{
    MQTTMessage msg;
    int rc;

    if ((topic == NULL) || (payload == NULL) || (len == 0U) || (s_online == 0U))
    {
        return -1;
    }

    memset(&msg, 0, sizeof(msg));
    msg.qos = QOS0;
    msg.payload = (void *)payload;
    msg.payloadlen = (size_t)len;

    Int_Net_Lock();
    rc = MQTTPublish(&s_client, topic, &msg);
    if (rc != SUCCESSS)
    {
        s_online = 0U; /* 发失败按断线处理 */
    }
    Int_Net_Unlock();

    return (rc == SUCCESSS) ? 0 : -1;
}

/* ---------------- 收包 / 心跳 ---------------- */
int8_t Int_Mqtt_Yield(uint16_t ms)
{
    uint8_t sr;

    if (s_online == 0U)
    {
        return -1; /* 没连上就直接返回，让上层去重连 */
    }

    Int_Net_Lock();

    sr = getSn_SR(2U);
    if (sr != SOCK_ESTABLISHED)
    {
        /* 底层 TCP 已不是"连接已建立"状态，说明链路断了，置离线 */
        Int_Net_Unlock();
        debug_printf("[MQTT] socket=%u, link lost", (unsigned)sr);
        s_online = 0U;
        return -1;
    }

    /* 喂一次 MQTT 协议栈：顺带完成收消息和心跳保活计时。
     * 收包失败（如收到超长报文被主动断开）时返回 -1，让上层重连。 */
    if (MQTTYield(&s_client, (int)ms) != SUCCESSS)
    {
        Int_Net_Unlock();
        s_online = 0U;
        return -1;
    }

    Int_Net_Unlock();
    return 0;
}

uint8_t Int_Mqtt_IsOnline(void)
{
    return s_online;
}
