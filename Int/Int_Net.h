/* ==================================================================
 * 文件：Int/Int_Net.h
 * 作用：W5500 以太网初始化 + 链路状态检测 + SPI 访问互斥
 *
 * 为什么要互斥：
 *   W5500 是 SPI 器件，MQTT 任务和网络监控任务都会访问它。
 *   所有 W5500 寄存器读写必须串行化，否则会出现偶发的
 *   "读到半个寄存器" 导致协议解析错乱。
 * ================================================================== */
#ifndef INT_NET_H
#define INT_NET_H

#include <stdint.h>

/* 创建 SPI 访问互斥量（必须在任何网络操作之前调用） */
void Int_Net_LockInit(void);

/* 上锁 / 解锁（Int_MQTT.c 内部已自动使用，业务层一般不需要调用） */
void Int_Net_Lock(void);
void Int_Net_Unlock(void);

/* 初始化 W5500：硬件复位、注册 SPI 回调、分配 socket 缓冲、设置静态 IP */
void Int_Net_Init(void);

/* 网线状态：1 = 已连接，0 = 断开（真实读 W5500 的 PHYCFGR 寄存器）
 * 注意：内部有 SPI 访问，只在网络监控任务里周期调用 */
uint8_t Int_Net_LinkIsUp(void);

/* 网线状态缓存：返回上一次 LinkIsUp() 的结果，不碰 SPI。
 * 其他任务（MQTT / 系统巡检）用这个，避免和 SPI 互斥量抢锁。 */
uint8_t Int_Net_LinkCached(void);

#endif /* INT_NET_H */
