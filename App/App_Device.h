/* ==================================================================
 * 文件：App/App_Device.h
 * 作用：设备层对外接口（所有设备都在 App_Device.c 一个文件里）
 * ================================================================== */
#ifndef APP_DEVICE_H
#define APP_DEVICE_H

#include <stdint.h>

/* 初始化（创建互斥量，清零变量） */
void Dev_Init(void);

/* 采集任务调用：遍历所有设备，到采集周期就去读寄存器并解析 */
void Dev_PollAll(void);

/* 设备数量 */
uint8_t Dev_Count(void);

/* 上报任务调用：取第 idx 台设备最新采集值，组 JSON 到 buf
 * 返回该设备的发布主题；失败返回 NULL
 * 内部加锁，保证拿到的是"最近一次完整采集"的数据 */
const char *Dev_GetJson(uint8_t idx, char *buf, uint16_t size);

/* 下发消息分发：每台设备自己判断是不是发给它的 */
void Dev_OnMessage(const char *topic, const char *payload, uint16_t len);

/* 是否有设备读取异常（给指示灯用） */
int8_t Dev_HasErr(void);

#endif /* APP_DEVICE_H */
