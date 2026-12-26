#include "board.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "fingerprint.h"
#include "net.h"
#include "roster.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "storage.h"
#include "timekeeper.h"
#include "ui.h"
#include <assert.h>
#include <stdio.h>
#include <time.h>

static const char *TAG = "main";

static bool pressed(int pin) { return gpio_get_level(pin) == 0; }

static bool enroll_say(const char *msg) {
  ui_message(msg, "Enroll Sidik Jari");
  return !pressed(PIN_BTN_OUT);
}

static void fail(const char *title, const char *sub) {
  board_led_set(30, 0, 0);
  ui_result(UI_ERROR, title, "", sub);
}

static void clock_flow(int slot) {
  if (!timekeeper_is_valid()) {
    fail("Waktu Belum Sinkron", "Menunggu SNTP");
    return;
  }
  roster_entry_t entry;
  if (!roster_find_by_slot((uint16_t)slot, &entry) ||
      entry.status != ROSTER_ACTIVE) {
    fail("Tidak Terdaftar", "Hubungi Admin");
    return;
  }
  time_t now = time(NULL);
  ev_type_t type = storage_suggest(entry.employee_id, now);
  char hm[8];
  struct tm t;
  localtime_r(&now, &t);
  strftime(hm, sizeof(hm), "%H:%M", &t);
  const char *name = entry.display_name;

  if (type == EV_NONE) {
    board_led_set(30, 20, 0);
    ui_result(UI_WARN, "Sudah Tercatat", "", "Coba Lagi Dalam 2 Menit");
    return;
  }

  board_led_set(0, 0, 30);
  ui_confirm(name, hm, type == EV_IN);
  for (int i = 0; i < 30; i++) {
    if (pressed(PIN_BTN_IN)) {
      type = EV_IN;
      break;
    }
    if (pressed(PIN_BTN_OUT)) {
      type = EV_OUT;
      break;
    }
    ui_progress(100 - i * 100 / 30);
    vTaskDelay(pdMS_TO_TICKS(100));
  }

  if (storage_add(entry.employee_id, (uint16_t)slot, type)) {
    board_led_set(0, 30, 0);
    ui_result(UI_OK, type == EV_IN ? "Berhasil Masuk" : "Berhasil Pulang", hm,
              name);
    net_kick();
    net_refresh_ui_status();
  } else {
    fail("Gagal Menyimpan", "Hubungi Admin");
  }
}

void app_main(void) {
  assert(board_display_init());
  board_led_init();
  ui_init();

  const gpio_config_t btn = {
      .pin_bit_mask = (1ULL << PIN_BTN_IN) | (1ULL << PIN_BTN_OUT),
      .mode = GPIO_MODE_INPUT,
      .pull_up_en = GPIO_PULLUP_ENABLE,
  };
  ESP_ERROR_CHECK(gpio_config(&btn));
  ESP_ERROR_CHECK(storage_init());
  ESP_ERROR_CHECK(roster_init());

  if (timekeeper_init("") != ESP_OK) {
    // Keep running: punches stay blocked until SNTP sets a valid time.
    ESP_LOGW(TAG, "RTC invalid at boot; waiting for SNTP");
  }
  if (fp_init() != ESP_OK) {
    fail("Sensor Error", "Periksa Kabel AS608");
    return;
  }
  ESP_ERROR_CHECK(net_init());

  while (1) {
    board_led_set(0, 0, 0);
    ui_idle();
    int id = -1;
    while (id == -1) {
      if (pressed(PIN_BTN_IN) && pressed(PIN_BTN_OUT)) {
        int slot = fp_count();
        bool ok = slot >= 0 && fp_enroll(slot, enroll_say);
        ui_result(ok ? UI_OK : UI_ERROR,
                  ok ? "Enroll Berhasil" : "Enroll Gagal", "", "");
        vTaskDelay(pdMS_TO_TICKS(2000));
        ui_idle();
      }
      id = fp_search();
      vTaskDelay(pdMS_TO_TICKS(100));
    }

    if (id >= 0)
      clock_flow(id);
    else
      fail("Jari Tidak Dikenali", "Bersihkan Jari, Lalu Coba Lagi");

    vTaskDelay(pdMS_TO_TICKS(1800));
    while (fp_search() != -1)
      vTaskDelay(pdMS_TO_TICKS(200));
  }
}