#ifndef MID_MODBUS_H
#define MID_MODBUS_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

/* ==================================================================
 *  Modbus RTU 主站（只做"读"）
 *
 *  位置：Middle 层，坐在 Mid_RS485 之上。
 *      App 采集  ->  Modbus（组帧/校验/解析）  ->  Mid_RS485（队列/互斥）  ->  RS485 驱动
 *
 *  一次读操作：
 *      组请求帧 -> 发出去 -> 等应答(带超时) -> 校验 CRC/地址/功能码 -> 取出寄存器值
 *      任何一步失败都会按 cfg->retry 重试，重试前清掉队列残留帧。
 *
 *  只支持：
 *      0x03 读保持寄存器
 *      0x04 读输入寄存器
 *  写操作、线圈/离散输入以后需要时再加。
 *
 *  用法：
 *      Modbus_Cfg_t cfg = { MID485_PORT_1, 0x01, 300, 2 };
 *      uint16_t regs[4];
 *      if (Modbus_ReadHoldingRegs(&cfg, 0x0000, 4, regs) == MODBUS_OK) { ... }
 *
 *  注意：
 *   1. 必须在任务里调用，不要在中断里用。
 *   2. 同一路 485 的 Modbus 调用要集中在同一个任务里。
 *   3. 内部有 256B 帧缓冲，调用任务栈 >= 1024 word。
 * ================================================================== */

/* ============================ 返回状态 ============================ */
typedef enum
{
  MODBUS_OK = 0,          /* 成功 */
  MODBUS_ERR_PARAM,       /* 参数非法（串口号/地址/数量/超时） */
  MODBUS_ERR_TIMEOUT,     /* 超时，重试用完 */
  MODBUS_ERR_FRAME,       /* 有应答但长度/字节数不对 */
  MODBUS_ERR_EXCEPTION    /* 从站返回异常码，用 Modbus_GetException() 取 */
} Modbus_Status_t;

/* ============================ 通信参数 ============================ */
typedef struct
{
  uint8_t  port;          /* MID485_PORT_1 / MID485_PORT_2 */
  uint8_t  slave;         /* 从站地址 1 ~ 247 */
  uint32_t timeout_ms;    /* 等应答超时，建议 100 ~ 500 */
  uint8_t  retry;         /* 失败重试次数，0 = 只发一次 */
} Modbus_Cfg_t;

/* ============================ 数量上限 ============================ */
#define MODBUS_MAX_READ_REGS     125U    /* 一次最多读 125 个寄存器 */

/* ============================ 对外接口 ============================ */

/* 上一次从站返回的异常码（0x01~0x0B），没有则返回 0 */
uint8_t Modbus_GetException(void);

/* 【推荐】设备文件直接用这个，一行搞定：
 *      Modbus_Read(总线, 从站地址, 功能码, 起始寄存器, 读几个, 结果buf)
 *   超时/重试自动取 Config/Gateway_Config.h 里对应总线的那一组。
 *   返回 MODBUS_OK 表示成功。
 */
Modbus_Status_t Modbus_Read(uint8_t bus, uint8_t slave, uint8_t func,
                            uint16_t addr, uint16_t num, uint16_t *regs);

/* 0x03 读保持寄存器：regs 长度至少 num */
Modbus_Status_t Modbus_ReadHoldingRegs(const Modbus_Cfg_t *cfg, uint16_t addr, uint16_t num, uint16_t *regs);

/* 0x04 读输入寄存器：同上 */
Modbus_Status_t Modbus_ReadInputRegs(const Modbus_Cfg_t *cfg, uint16_t addr, uint16_t num, uint16_t *regs);

/* CRC16（多项式 0xA001），调试或自己组帧时可用 */
uint16_t Modbus_CRC16(const uint8_t *data, uint16_t len);

#ifdef __cplusplus
}
#endif

#endif /* MID_MODBUS_H */
