#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"

typedef enum {
  BUTTON_MASUK,
  BUTTON_PULANG,
} button_id_t;

typedef struct {
  TickType_t pressed_at;
  bool active;
} button_hold_t;

void button_input_init(void);
bool button_input_pressed(button_id_t button);
bool button_input_held(button_id_t button, uint32_t duration_ms,
                       button_hold_t *hold);
