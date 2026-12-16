#include "Com_Debug.h"

/* 重定向 printf 的底层字符输出函数 */
int fputc(int ch, FILE *f)
{
    (void)f;

    HAL_UART_Transmit(&huart1, (uint8_t *)&ch, 1, HAL_MAX_DELAY);

    return ch;
}
