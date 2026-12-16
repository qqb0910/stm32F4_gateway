#ifndef LED_H
#define LED_H

#include "main.h"
#include "gpio.h"

void Int_LED_Toggle(GPIO_TypeDef *GPIOx, uint16_t GPIO_Pin);

#endif
