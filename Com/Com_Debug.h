#ifndef COM_DEBUG_H
#define COM_DEBUG_H

#include "usart.h"
#include <stdio.h>

/*
 * 日志总开关：
 * 1：打开日志
 * 0：关闭日志
 */
#define DEBUG_ENABLE 1

#if DEBUG_ENABLE

/*
 * format 必须是字符串字面量，例如：
 * debug_printf("count = %d", count);
 */
#define debug_printf(format, ...)                \
    printf("[FILE:%s] [LINE:%d] " format "\r\n", \
           __FILE__, __LINE__, ##__VA_ARGS__)

#else

/* 关闭日志时，整条语句展开为空，不参与编译和参数求值 */
#define debug_printf(...) ((void)0)

#endif

#endif /* __COM_DEBUG_H */
