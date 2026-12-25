#include "board.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "fingerprint.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "storage.h"
#include <assert.h>
#include <stdio.h>

static lv_obj_t *label;

static void say(const char *msg) {
  ESP_LOGI("app", "%s", msg);
  lvgl_port_lock(0);
  lv_label_set_text(label, msg);
  lvgl_port_unlock();
}

static void clock_flow(int slot) {
  ev_type_t type = storage_suggest(slot);
  char msg[64];

  for (int i = 0; i < 30; i++) { // 3 seconds to override
    if (i == 0) {
      snprintf(msg, sizeof(msg), "Slot %d - %s", slot,
               type == EV_IN ? "Masuk" : "Pulang");
      say(msg);
    }
    if (gpio_get_level(PIN_BTN_IN) == 0) {
      type = EV_IN;
      break;
    }
    if (gpio_get_level(PIN_BTN_OUT) == 0) {
      type = EV_OUT;
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(100));
  }

  if (storage_add(slot, type)) {
    snprintf(msg, sizeof(msg), "%s Berhasil",
             type == EV_IN ? "Masuk" : "Pulang");
    say(msg);
  } else {
    say("Gagal Menyimpan");
  }
  ESP_LOGI("app", "Total event: %d", storage_total());
}

void app_main(void) {
  assert(board_display_init());

  lvgl_port_lock(0);
  lv_obj_t *scr = lv_screen_active();
  lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);
  label = lv_label_create(scr);
  lv_obj_set_style_text_color(label, lv_color_hex(0xF5F5F4), 0);
  lv_obj_center(label);
  lvgl_port_unlock();

  gpio_config_t btn = {
      .pin_bit_mask = (1ULL << PIN_BTN_IN) | (1ULL << PIN_BTN_OUT),
      .mode = GPIO_MODE_INPUT,
      .pull_up_en = GPIO_PULLUP_ENABLE,
  };
  ESP_ERROR_CHECK(gpio_config(&btn));
  ESP_ERROR_CHECK(storage_init());

  if (fp_init() != ESP_OK) {
    say("Sensor Tidak Terdeteksi");
    return;
  }

  while (1) {
    say("Tempelkan Jari Anda");
    int id = -1;
    while (id == -1) {
      // both buttons together = enroll
      if (!gpio_get_level(PIN_BTN_IN) && !gpio_get_level(PIN_BTN_OUT)) {
        int slot = fp_count();
        say(slot >= 0 && fp_enroll(slot, say) ? "Enroll Berhasil"
                                              : "Enroll Gagal");
        vTaskDelay(pdMS_TO_TICKS(2000));
        say("Tempelkan Jari Anda");
      }
      id = fp_search();
      vTaskDelay(pdMS_TO_TICKS(100));
    }

    if (id >= 0)
      clock_flow(id);
    else
      say("Tidak Dikenali");

    vTaskDelay(pdMS_TO_TICKS(1500));
    while (fp_search() != -1)
      vTaskDelay(pdMS_TO_TICKS(200)); // wait for finger lift
  }
}