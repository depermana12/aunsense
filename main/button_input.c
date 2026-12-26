#include "button_input.h"
#include "board.h"
#include "driver/gpio.h"
#include "esp_err.h"

static int pin_for(button_id_t button) {
  return button == BUTTON_MASUK ? PIN_BTN_IN : PIN_BTN_OUT;
}

void button_input_init(void) {
  const gpio_config_t cfg = {
      .pin_bit_mask = (1ULL << PIN_BTN_IN) | (1ULL << PIN_BTN_OUT),
      .mode = GPIO_MODE_INPUT,
      .pull_up_en = GPIO_PULLUP_ENABLE,
  };
  ESP_ERROR_CHECK(gpio_config(&cfg));
}

bool button_input_pressed(button_id_t button) {
  return gpio_get_level(pin_for(button)) == 0;
}

bool button_input_held(button_id_t button, uint32_t duration_ms,
                       button_hold_t *hold) {
  if (!button_input_pressed(button)) {
    hold->active = false;
    return false;
  }
  TickType_t now = xTaskGetTickCount();
  if (!hold->active) {
    hold->pressed_at = now;
    hold->active = true;
  }
  return now - hold->pressed_at >= pdMS_TO_TICKS(duration_ms);
}
