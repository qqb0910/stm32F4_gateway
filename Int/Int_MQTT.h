/* ==================================================================
 * 文件：Int/Int_MQTT.h
 * 作用：MQTT 客户端接口（只负责字节收发与单次连接动作）
 *       重连策略在 App/App_Task.c 的网络任务里
 *
 * 设计说明：
 *   本层不保存"重连状态机"，每次调用都是独立动作，失败返回 -1，
 *   由 App/App_Task.c 的网络任务决定退避多久、重试几次。
 *   这样上层换策略不用动这里，本层也可以脱离 FreeRTOS 单测。
 * ================================================================== */
#ifndef INT_MQTT_H
#define INT_MQTT_H

#include <stdint.h>

#include "spi.h"
#include "wizchip_conf.h"
#include "socket.h"
#include "MQTTClient.h"
#include "MQTTPacket.h"
#include "MQTTSubscribe.h"
#include "Com_Debug.h"

/* 注册下行消息回调（订阅时使用），必须在 Connect 之前调用 */
void Int_Mqtt_SetCallback(messageHandler cb);

/* 建立一次完整连接：TCP 连接 -> MQTT CONNECT -> SUBSCRIBE
 * 返回 0 成功，-1 失败（失败时内部已关闭 socket，可直接重试） */
int8_t Int_Mqtt_Connect(void);

/* 主动断开：发 DISCONNECT + 关闭 socket */
void Int_Mqtt_Disconnect(void);

/* 发布一条消息（QoS0）。返回 0 成功，-1 失败 */
int8_t Int_Mqtt_Publish(const char *topic, const uint8_t *payload, uint16_t len);

/* 收包与心跳（内部会先判断 socket 是否还活着）
 * 返回 0 正常，-1 表示连接已断开，需要重连 */
int8_t Int_Mqtt_Yield(uint16_t ms);

/* 当前是否处于已连接状态 */
uint8_t Int_Mqtt_IsOnline(void);

#endif /* INT_MQTT_H */
