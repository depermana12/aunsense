#pragma once

#include "lvgl.h"

#define PIN_LED 48 // built in esp32 s3 devboard
#define PIN_SPI_SCK 12
#define PIN_SPI_MOSI 11
#define PIN_SPI_MISO 13
#define PIN_LCD_CS 10
#define PIN_LCD_DC 9
#define PIN_LCD_RST 14
#define PIN_LCD_BL 21
#define PIN_BTN_IN 7
#define PIN_BTN_OUT 8
#define PIN_FP_TX 17 // to AS608 RX
#define PIN_FP_RX 18 // from AS608 TX
#define PIN_FP_WAKE 16
#define PIN_I2C_SDA 4
#define PIN_I2C_SCL 5
#define PIN_BUZZER 6

lv_display_t *board_display_init(void);
void board_led_init(void);
void board_led_set(uint8_t r, uint8_t g, uint8_t b);