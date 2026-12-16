#include "Mid_Modbus.h"
#include "Mid_RS485.h"
#include "Com_Debug.h"
#include "Gateway_Config.h"     /* 超时 / 重试 / 总线配置 */

#include "FreeRTOS.h"
#include "task.h"

#include <stdio.h>
#include <string.h>

/* ==================================================================
 *  阅读顺序：
 *    ① 私有变量 / 前向声明
 *    ② 对外接口        读保持寄存器 / 读输入寄存器
 *    ③ 内部工具        报文打印、CRC、清残留、组请求帧、一次事务
 * ================================================================== */

/* ========================== ① 私有变量 / 前向声明 ========================== */

#define MODBUS_MAX_RSP      256U    /* 响应帧最大长度 */
#define MODBUS_MAX_ADDR     247U    /* 从站地址上限 */
#define MODBUS_MIN_RSP      5U      /* 最短响应：地址+功能码+异常码+CRC */

static uint8_t s_exception;         /* 最近一次从站返回的异常码 */

static void            Modbus_Flush(uint8_t port);
static void            Modbus_BuildRead(const Modbus_Cfg_t *cfg, uint8_t func,
                                        uint16_t addr, uint16_t num, uint8_t *req);
static void            Modbus_AppendCRC(uint8_t *frame, uint16_t len);
static Modbus_Status_t Modbus_Transact(const Modbus_Cfg_t *cfg,
                                       const uint8_t *req, uint16_t req_len,
                                       uint8_t *rsp, uint16_t rsp_size, uint16_t *rsp_len);
static Modbus_Status_t Modbus_ReadRegs(const Modbus_Cfg_t *cfg, uint8_t func,
                                       uint16_t addr, uint16_t num, uint16_t *regs);

/* ============================ ② 对外接口 ============================ */

uint8_t Modbus_GetException(void)
{
  return s_exception;
}

/* ---------- 一步到位读寄存器（设备文件直接用这个） ----------
 *   bus  : 1 / 2，对应 Gateway_Config.h 里的 RS485_1_xxx / RS485_2_xxx
 *   func : 0x03 读保持寄存器 / 0x04 读输入寄存器
 *   超时和重试自动取对应总线的配置，不用自己传。
 */
Modbus_Status_t Modbus_Read(uint8_t bus, uint8_t slave, uint8_t func,
                            uint16_t addr, uint16_t num, uint16_t *regs)
{
  Modbus_Cfg_t cfg;

  if (bus == 1U)
  {
    cfg.port       = MID485_PORT_1;
    cfg.timeout_ms = (uint32_t)RS485_1_TIMEOUT;
    cfg.retry      = (uint8_t)RS485_1_RETRY;
  }
  else if (bus == 2U)
  {
    cfg.port       = MID485_PORT_2;
    cfg.timeout_ms = (uint32_t)RS485_2_TIMEOUT;
    cfg.retry      = (uint8_t)RS485_2_RETRY;
  }
  else
  {
    return MODBUS_ERR_PARAM;
  }

  cfg.slave = slave;

  if (func == 0x04U)
  {
    return Modbus_ReadInputRegs(&cfg, addr, num, regs);
  }

  return Modbus_ReadHoldingRegs(&cfg, addr, num, regs);
}

/* ---------- 0x03 读保持寄存器 ---------- */
Modbus_Status_t Modbus_ReadHoldingRegs(const Modbus_Cfg_t *cfg, uint16_t addr, uint16_t num, uint16_t *regs)
{
  return Modbus_ReadRegs(cfg, 0x03U, addr, num, regs);
}

/* ---------- 0x04 读输入寄存器 ---------- */
Modbus_Status_t Modbus_ReadInputRegs(const Modbus_Cfg_t *cfg, uint16_t addr, uint16_t num, uint16_t *regs)
{
  return Modbus_ReadRegs(cfg, 0x04U, addr, num, regs);
}

/* ============================ ③ 内部工具 ============================ */

/* ---------- 3.0 打印一帧报文：TX(8): 02 03 00 00 00 02 C4 0B ----------
 * 没有独立开关，只由 Com/Com_Debug.h 的 DEBUG_ENABLE 控制：
 *   DEBUG_ENABLE = 1 -> 打印（含 TX/RX 完整十六进制）
 *   DEBUG_ENABLE = 0 -> 整条语句不参与编译
 */
static void Modbus_Dump(const char *tag, const uint8_t *buf, uint16_t len)
{
  char     s[96];
  uint16_t i;
  uint16_t pos = 0U;

  s[0] = '\0';

  for (i = 0U; (i < len) && (pos < (uint16_t)(sizeof(s) - 4U)); i++)
  {
    pos += (uint16_t)snprintf(&s[pos], sizeof(s) - pos, "%02X ", (unsigned)buf[i]);
  }

  debug_printf("%s(%u): %s", tag, (unsigned)len, s);
}

/* ---------- 3.1 CRC16：Modbus 多项式 0xA001 ---------- */
uint16_t Modbus_CRC16(const uint8_t *data, uint16_t len)
{
  uint16_t crc = 0xFFFFU;
  uint16_t i;
  uint8_t  j;

  for (i = 0U; i < len; i++)
  {
    crc ^= (uint16_t)data[i];

    for (j = 0U; j < 8U; j++)
    {
      if ((crc & 0x0001U) != 0U)
      {
        crc = (uint16_t)((crc >> 1) ^ 0xA001U);
      }
      else
      {
        crc = (uint16_t)(crc >> 1);
      }
    }
  }

  return crc;
}

/* ---------- 3.2 把 CRC 追加到帧尾（低字节在前） ---------- */
static void Modbus_AppendCRC(uint8_t *frame, uint16_t len)
{
  uint16_t crc = Modbus_CRC16(frame, len);

  frame[len]      = (uint8_t)(crc & 0xFFU);
  frame[len + 1U] = (uint8_t)(crc >> 8);
}

/* ---------- 3.3 清空接收队列里的残留帧（重试前必须做） ---------- */
static void Modbus_Flush(uint8_t port)
{
  uint8_t tmp[8];
  uint8_t guard = 0U;

  while ((Mid485_Read(port, tmp, (uint16_t)sizeof(tmp), 0) > 0U) && (guard < 16U))
  {
    guard++;
  }
}

/* ---------- 3.4 组 8 字节读请求帧 ---------- */
static void Modbus_BuildRead(const Modbus_Cfg_t *cfg, uint8_t func,
                             uint16_t addr, uint16_t num, uint8_t *req)
{
  req[0] = cfg->slave;
  req[1] = func;
  req[2] = (uint8_t)(addr >> 8);
  req[3] = (uint8_t)(addr & 0xFFU);
  req[4] = (uint8_t)(num >> 8);
  req[5] = (uint8_t)(num & 0xFFU);

  Modbus_AppendCRC(req, 6U);
}

/* ---------- 3.5 一次完整事务：发请求 -> 等应答 -> 校验 ----------
 *   返回 MODBUS_OK 表示拿到了一帧合法响应；
 *   出错会按 cfg->retry 重试，全部失败返回 MODBUS_ERR_TIMEOUT。 */
static Modbus_Status_t Modbus_Transact(const Modbus_Cfg_t *cfg,
                                       const uint8_t *req, uint16_t req_len,
                                       uint8_t *rsp, uint16_t rsp_size, uint16_t *rsp_len)
{
  uint8_t  attempt;
  uint16_t n;
  uint16_t crc;

  if ((cfg == NULL) || (req == NULL) || (rsp == NULL) || (rsp_len == NULL) ||
      (cfg->port >= MID485_PORT_NUM) || (cfg->slave == 0U) ||
      (cfg->slave > MODBUS_MAX_ADDR) || (cfg->timeout_ms == 0U))
  {
    return MODBUS_ERR_PARAM;
  }

  s_exception = 0U;

  for (attempt = 0U; attempt <= cfg->retry; attempt++)
  {
    Modbus_Flush(cfg->port);            /* 清掉上一次的残留，避免错帧 */

    Modbus_Dump("TX", req, req_len);    /* 打印发送的完整报文 */

    if (Mid485_Write(cfg->port, req, req_len) != HAL_OK)
    {
      continue;                         /* 发送通道忙，重试 */
    }

    n = Mid485_Read(cfg->port, rsp, rsp_size, pdMS_TO_TICKS(cfg->timeout_ms));

    if (n > 0U)
    {
      Modbus_Dump("RX", rsp, n);        /* 打印收到的完整报文 */
    }
    else
    {
      debug_printf("RX timeout");
    }

    if (n < MODBUS_MIN_RSP)
    {
      continue;                         /* 超时，或帧太短 */
    }

    /* CRC 校验 */
    crc = Modbus_CRC16(rsp, (uint16_t)(n - 2U));
    if ((rsp[n - 2U] != (uint8_t)(crc & 0xFFU)) || (rsp[n - 1U] != (uint8_t)(crc >> 8)))
    {
      continue;
    }

    /* 从站地址必须对得上 */
    if (rsp[0] != cfg->slave)
    {
      continue;
    }

    /* 从站返回异常：功能码最高位置 1 */
    if (rsp[1] == (uint8_t)(req[1] | 0x80U))
    {
      s_exception = rsp[2];
      *rsp_len = n;
      return MODBUS_ERR_EXCEPTION;
    }

    /* 功能码必须对得上 */
    if (rsp[1] != req[1])
    {
      continue;
    }

    *rsp_len = n;
    return MODBUS_OK;
  }

  return MODBUS_ERR_TIMEOUT;
}

/* ---------- 3.6 读寄存器（0x03 / 0x04 共用） ---------- */
static Modbus_Status_t Modbus_ReadRegs(const Modbus_Cfg_t *cfg, uint8_t func,
                                       uint16_t addr, uint16_t num, uint16_t *regs)
{
  uint8_t  req[8];
  uint8_t  rsp[MODBUS_MAX_RSP];
  uint16_t rsp_len = 0U;
  uint16_t bytes;
  uint16_t i;
  Modbus_Status_t st;

  if ((cfg == NULL) || (regs == NULL) || (num == 0U) || (num > MODBUS_MAX_READ_REGS))
  {
    return MODBUS_ERR_PARAM;
  }

  Modbus_BuildRead(cfg, func, addr, num, req);

  st = Modbus_Transact(cfg, req, 8U, rsp, sizeof(rsp), &rsp_len);
  if (st != MODBUS_OK)
  {
    return st;
  }

  bytes = (uint16_t)(num * 2U);
  if ((rsp[2] != (uint8_t)bytes) || (rsp_len != (uint16_t)(5U + bytes)))
  {
    return MODBUS_ERR_FRAME;
  }

  for (i = 0U; i < num; i++)
  {
    regs[i] = (uint16_t)(((uint16_t)rsp[3U + i * 2U] << 8) | (uint16_t)rsp[4U + i * 2U]);
  }

  return MODBUS_OK;
}
