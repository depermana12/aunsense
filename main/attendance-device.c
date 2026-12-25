#include "board.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "fingerprint.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "storage.h"
#include "timekeeper.h"
#include <assert.h>
#include <stdio.h>
#include <time.h>

// Set once to the current WIB time, flash, then change back to "" and flash
// again
#define RTC_SET ""

static lv_obj_t *label;

static void say(const char *msg) {
  ESP_LOGI("app", "%s", msg);
  lvgl_port_lock(0);
  lv_label_set_text(label, msg);
  lvgl_port_unlock();
}

static bool pressed(int pin) { return gpio_get_level(pin) == 0; }

static void clock_flow(int slot) {
  time_t now = time(NULL);
  ev_type_t type = storage_suggest(slot, now);
  if (type == EV_NONE) {
    board_led_set(30, 20, 0);
    say("Sudah Tercatat");
    return;
  }

  char msg[64], hm[8];
  struct tm t;
  localtime_r(&now, &t);
  strftime(hm, sizeof(hm), "%H:%M", &t);

  board_led_set(0, 0, 30);
  snprintf(msg, sizeof(msg), "Slot %d - %s\n%s", slot,
           type == EV_IN ? "Masuk" : "Pulang", hm);
  say(msg);
  for (int i = 0; i < 30; i++) {
    if (pressed(PIN_BTN_IN)) {
      type = EV_IN;
      break;
    }
    if (pressed(PIN_BTN_OUT)) {
      type = EV_OUT;
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(100));
  }

  bool ok = storage_add(slot, type);
  board_led_set(ok ? 0 : 30, ok ? 30 : 0, 0);
  snprintf(msg, sizeof(msg), "%s %s\n%s", type == EV_IN ? "Masuk" : "Pulang",
           ok ? "Berhasil" : "Gagal", hm);
  say(msg);
}

void app_main(void) {
  assert(board_display_init());
  board_led_init();

  lvgl_port_lock(0);
  lv_obj_t *scr = lv_screen_active();
  lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);
  label = lv_label_create(scr);
  lv_obj_set_style_text_color(label, lv_color_hex(0xF5F5F4), 0);
  lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_center(label);
  lvgl_port_unlock();

  const gpio_config_t btn = {
      .pin_bit_mask = (1ULL << PIN_BTN_IN) | (1ULL << PIN_BTN_OUT),
      .mode = GPIO_MODE_INPUT,
      .pull_up_en = GPIO_PULLUP_ENABLE,
  };
  ESP_ERROR_CHECK(gpio_config(&btn));
  ESP_ERROR_CHECK(storage_init());

  if (timekeeper_init(RTC_SET) != ESP_OK) {
    board_led_set(30, 0, 0);
    say("Jam Belum Diset");
    return;
  }
  if (fp_init() != ESP_OK) {
    board_led_set(30, 0, 0);
    say("Sensor Tidak Terdeteksi");
    return;
  }

  while (1) {
    board_led_set(0, 0, 0);
    say("Tempelkan Jari Anda");
    int id = -1;
    while (id == -1) {
      if (pressed(PIN_BTN_IN) && pressed(PIN_BTN_OUT)) { // enroll
        int slot = fp_count();
        say(slot >= 0 && fp_enroll(slot, say) ? "Enroll Berhasil"
                                              : "Enroll Gagal");
        vTaskDelay(pdMS_TO_TICKS(2000));
        say("Tempelkan Jari Anda");
      }
      id = fp_search();
      vTaskDelay(pdMS_TO_TICKS(100));
    }

    if (id >= 0) {
      clock_flow(id);
    } else {
      board_led_set(30, 0, 0);
      say("Tidak Dikenali");
    }
    vTaskDelay(pdMS_TO_TICKS(1500));
    while (fp_search() != -1)
      vTaskDelay(pdMS_TO_TICKS(200));
  }
}