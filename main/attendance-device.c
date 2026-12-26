#include "board.h"
#include "app_state.h"
#include "button_input.h"
#include "esp_heap_caps.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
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
#include <stdlib.h>
#include <time.h>

static const char *TAG = "main";
static const char *s_enrolling_name;

static const char *reset_reason_name(esp_reset_reason_t reason) {
  switch (reason) {
  case ESP_RST_POWERON: return "power-on";
  case ESP_RST_EXT: return "external";
  case ESP_RST_SW: return "software";
  case ESP_RST_PANIC: return "panic";
  case ESP_RST_INT_WDT: return "interrupt-watchdog";
  case ESP_RST_TASK_WDT: return "task-watchdog";
  case ESP_RST_WDT: return "watchdog";
  case ESP_RST_DEEPSLEEP: return "deep-sleep";
  case ESP_RST_BROWNOUT: return "brownout";
  case ESP_RST_SDIO: return "sdio";
  default: return "unknown";
  }
}

static void watchdog_feed(void) { ESP_ERROR_CHECK(esp_task_wdt_reset()); }

enum {
  HOLD_ADMIN_ERROR_MS = 1800,
  HOLD_ENROLL_NOTICE_MS = 1800,
  HOLD_ENROLL_RESULT_MS = 2000,
  HOLD_TEMPLATE_WARNING_MS = 1800,
  HOLD_CLOCK_ERROR_MS = 1800,
  HOLD_DUPLICATE_MS = 1800,
  HOLD_PUNCH_RESULT_MS = 3400,
  HOLD_SCAN_FAILURE_MS = 1800,
};

static bool enroll_say(const char *msg) {
  ui_enroll_prompt(s_enrolling_name, msg);
  return !button_input_pressed(BUTTON_PULANG);
}

static void enroll_event(unsigned capture, bool done) {
  if (done)
    ui_enroll_done();
  else
    ui_enroll_capture(capture);
}

static void fail(const char *title, const char *sub) {
  board_led_set(30, 0, 0);
  ui_result(UI_ERROR, title, "", sub);
}

// Single-threaded main scratch (128 entries do not fit the main task stack).
static roster_entry_t *entries_scratch(void) {
  static roster_entry_t *buf;
  if (!buf) {
    buf = heap_caps_malloc(sizeof(roster_entry_t) * 128,
                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf)
      buf = malloc(sizeof(roster_entry_t) * 128);
  }
  return buf;
}

static void drain_finger(void) {
  // A sensor communication/search error must not trap the UI here forever.
  // Let the next idle iteration redraw even if the finger state is unclear.
  for (int i = 0; i < 10; i++) {
    watchdog_feed();
    int id = fp_search();
    if (id == -1 || id < -1)
      return;
    vTaskDelay(pdMS_TO_TICKS(200));
  }
}

// Deletes templates for pending_delete rows, then persists the report.
// An already-empty slot counts as success. Rows with a queued report are
// excluded by roster_pending_deletes().
static void process_pending_deletes(void) {
  roster_entry_t *buf = entries_scratch();
  if (!buf)
    return;
  int n = roster_pending_deletes(buf, 128);
  for (int i = 0; i < n; i++) {
    fp_result_t present = fp_has(buf[i].slot);
    if (present == FP_ERROR) {
      fp_recover();
      continue;
    }
    fp_result_t deleted = present == FP_NO ? FP_NO : fp_delete(buf[i].slot);
    if (deleted == FP_ERROR) {
      fp_recover();
      continue;
    }
    bool ok = true; // confirmed absent, either before or after deletion
    if (!report_exists(buf[i].slot, buf[i].employee_id))
      report_add(buf[i].slot, buf[i].employee_id, REPORT_DELETED, ok);
    ESP_LOGI(TAG, "pending_delete slot=%d emp=%s ok=%d", buf[i].slot,
             buf[i].employee_id, ok);
  }
  if (n > 0) {
    net_kick_queue();
    net_refresh_ui_status();
  }
}

// A reboot between fp_enroll success and report_finish must not lose the
// report: resolve awaiting reports by probing the sensor at boot.
static void reconcile_awaiting_reports(void) {
  report_t buf[32];
  int n = report_awaiting(buf, 32);
  for (int i = 0; i < n; i++) {
    fp_result_t present = fp_has(buf[i].slot);
    if (present == FP_ERROR) {
      fp_recover();
      continue;
    }
    bool ok = buf[i].action == REPORT_ENROLLED ? present == FP_YES
                                                : present == FP_NO;
    if (report_finish(buf[i].slot, buf[i].action, ok))
      ESP_LOGI(TAG, "reconciled awaiting report slot=%d ok=%d", buf[i].slot,
               ok);
  }
}

// Once per roster version: log active rows whose template is missing from
// the sensor and surface the first one. Recovery is revoke + reassign.
static bool check_missing_active_templates(roster_entry_t *first_missing) {
  static uint32_t seen_version = UINT32_MAX;
  uint32_t v = roster_version();
  if (v == seen_version)
    return false;
  roster_entry_t *buf = entries_scratch();
  if (!buf)
    return false;
  int n = roster_active(buf, 128);
  bool any = false;
  bool sensor_error = false;
  for (int i = 0; i < n; i++) {
    fp_result_t present = fp_has(buf[i].slot);
    if (present == FP_ERROR) {
      sensor_error = true;
      continue;
    }
    if (present == FP_NO) {
      ESP_LOGW(TAG,
               "active template missing slot=%d emp=%s; recovery: revoke + "
               "reassign in Aunex",
               buf[i].slot, buf[i].employee_id);
      if (!any)
        *first_missing = buf[i];
      any = true;
    }
  }
  if (sensor_error) {
    fp_recover();
    return false;
  }
  seen_version = v;
  return any;
}

static bool any_active_admin_template(bool *sensor_error) {
  *sensor_error = false;
  roster_entry_t *buf = entries_scratch();
  if (!buf)
    return false;
  int n = roster_active(buf, 128);
  for (int i = 0; i < n; i++) {
    if (!buf[i].is_admin)
      continue;
    fp_result_t present = fp_has(buf[i].slot);
    if (present == FP_ERROR) {
      *sensor_error = true;
      continue;
    }
    if (present == FP_YES)
      return true;
  }
  return false;
}

// Bootstrap applies when no active admin has a template in the sensor
// (cleared/replaced sensor must not lock us out), while an admin is
// pending_enroll. In bootstrap only pending admin rows are listed.
static bool enrollment_bootstrapping(void) {
  bool sensor_error = false;
  bool active_admin = any_active_admin_template(&sensor_error);
  if (sensor_error)
    fp_recover();
  return !sensor_error && !active_admin && roster_has_pending_admin();
}

static bool admin_gate(void) {
  ui_message("Tempelkan Jari Admin", "Enroll Sidik Jari");
  for (int waited = 0; waited < 300; waited++) {
    watchdog_feed();
    if (button_input_pressed(BUTTON_PULANG)) {
      vTaskDelay(pdMS_TO_TICKS(120));
      return false;
    }
    int id = fp_search();
    if (id == -2) {
      fp_recover();
      fail("Sensor Error", "Coba Lagi");
      vTaskDelay(pdMS_TO_TICKS(HOLD_ADMIN_ERROR_MS));
      return false;
    }
    if (id >= 0) {
      roster_entry_t entry;
      if (roster_find_by_slot((uint16_t)id, &entry) && entry.is_admin &&
          entry.status == ROSTER_ACTIVE)
        return true;
      fail("Bukan Admin", "Hanya Admin Perangkat");
      vTaskDelay(pdMS_TO_TICKS(HOLD_ADMIN_ERROR_MS));
      return false;
    }
    vTaskDelay(pdMS_TO_TICKS(100));
  }
  fail("Waktu Habis", "Coba Lagi");
  vTaskDelay(pdMS_TO_TICKS(HOLD_ADMIN_ERROR_MS));
  return false;
}

static void enrollment_menu(void) {
  roster_entry_t *buf = entries_scratch();
  if (!buf)
    return;
  bool bootstrap = enrollment_bootstrapping();
  bool admins_only = bootstrap;
  if (roster_pending_enroll(buf, 128, admins_only) == 0) {
    ui_message("Tidak Ada Enrollment", "");
    vTaskDelay(pdMS_TO_TICKS(HOLD_ENROLL_NOTICE_MS));
    return;
  }
  if (bootstrap) {
    ui_message("Mode Admin Pertama", "Enroll Admin Pertama");
    vTaskDelay(pdMS_TO_TICKS(HOLD_ENROLL_NOTICE_MS));
  } else if (!admin_gate()) {
    return;
  }

  int idx = 0;
  TickType_t last_activity = xTaskGetTickCount();
  while (1) {
    int n = roster_pending_enroll(buf, 128, admins_only);
    if (n == 0) {
      ui_message("Selesai", "Tidak Ada Enrollment");
      vTaskDelay(pdMS_TO_TICKS(HOLD_ENROLL_NOTICE_MS));
      return;
    }
    if (idx >= n)
      idx = n - 1;
    if (idx < 0)
      idx = 0;
    roster_entry_t *e = &buf[idx];
    ui_menu(e->display_name, e->employee_id, e->slot, idx + 1, n);
    last_activity = xTaskGetTickCount();

    bool selected = false;
    while (1) {
      if (button_input_pressed(BUTTON_PULANG)) {
        last_activity = xTaskGetTickCount();
        vTaskDelay(pdMS_TO_TICKS(120));
        return;
      }
      if (button_input_pressed(BUTTON_MASUK)) {
        TickType_t start = xTaskGetTickCount();
        last_activity = start;
        bool sel = false;
        while (button_input_pressed(BUTTON_MASUK)) {
          watchdog_feed();
          if (xTaskGetTickCount() - start >= pdMS_TO_TICKS(1000)) {
            sel = true;
            break;
          }
          vTaskDelay(pdMS_TO_TICKS(50));
        }
        if (sel) {
          selected = true;
          break;
        }
        idx = (idx + 1) % n; // tap Masuk = next
        vTaskDelay(pdMS_TO_TICKS(120));
        break;
      }
      if (xTaskGetTickCount() - last_activity >= pdMS_TO_TICKS(30000)) {
        ui_message("Waktu Habis", "Menu Ditutup");
        vTaskDelay(pdMS_TO_TICKS(HOLD_ENROLL_NOTICE_MS));
        return;
      }
      watchdog_feed();
      vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (!selected)
      continue;

    // Persist the awaiting report BEFORE enrolling; the template is saved
    // in the sensor by fp_enroll, then the report is finished (persisted
    // ready) before it can be sent. A reboot in between is reconciled at
    // boot by probing the sensor. Rows with a queued report are excluded
    // from the next listing.
    fp_result_t present = fp_has(e->slot);
    if (present == FP_ERROR ||
        (present == FP_YES && fp_delete(e->slot) != FP_YES)) {
      fp_recover();
      fail("Sensor Error", "Enrollment Ditunda");
      vTaskDelay(pdMS_TO_TICKS(HOLD_ENROLL_RESULT_MS));
      continue;
    }
    if (!report_begin_enroll(e->slot, e->employee_id)) {
      fail("Gagal Menyimpan", "Coba Lagi");
      vTaskDelay(pdMS_TO_TICKS(HOLD_ENROLL_RESULT_MS));
      continue;
    }
    s_enrolling_name = e->display_name;
    bool ok = fp_enroll_with_events(e->slot, enroll_say, enroll_event);
    report_finish(e->slot, REPORT_ENROLLED, ok);
    net_kick_queue();
    net_refresh_ui_status();
    if (!ok)
      ui_result(UI_ERROR, "Enroll Gagal", "", "Coba Lagi");
    vTaskDelay(pdMS_TO_TICKS(HOLD_ENROLL_RESULT_MS));
  }
}

static uint32_t clock_flow(int slot) {
  if (!timekeeper_is_valid()) {
    fail("Waktu Belum Sinkron", "Menunggu SNTP");
    return HOLD_CLOCK_ERROR_MS;
  }
  roster_entry_t entry;
  if (!roster_find_by_slot((uint16_t)slot, &entry) ||
      entry.status != ROSTER_ACTIVE) {
    fail("Tidak Terdaftar", "Hubungi Admin");
    return HOLD_CLOCK_ERROR_MS;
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
    return HOLD_DUPLICATE_MS;
  }

  board_led_set(0, 0, 30);
  ui_confirm(name, entry.employee_id, type == EV_IN);
  for (int i = 0; i < 30; i++) {
    watchdog_feed();
    if (button_input_pressed(BUTTON_MASUK)) {
      type = EV_IN;
      break;
    }
    if (button_input_pressed(BUTTON_PULANG)) {
      type = EV_OUT;
      break;
    }
    ui_progress(100 - i * 100 / 30);
    vTaskDelay(pdMS_TO_TICKS(100));
  }

  if (storage_add(entry.employee_id, (uint16_t)slot, type)) {
    board_led_set(0, 30, 0);
    ui_punch_result(type == EV_IN, name, entry.employee_id, hm);
    net_kick_queue();
    net_refresh_ui_status();
    return HOLD_PUNCH_RESULT_MS;
  } else {
    fail("Gagal Menyimpan", "Hubungi Admin");
    return HOLD_CLOCK_ERROR_MS;
  }
}

void app_main(void) {
  esp_reset_reason_t reason = esp_reset_reason();
  ESP_LOGW(TAG, "reset_reason=%s code=%d", reset_reason_name(reason), reason);
  assert(board_display_init());
  board_led_init();
  ui_init();
  ESP_ERROR_CHECK(esp_task_wdt_add(NULL));

  button_input_init();
  ESP_ERROR_CHECK(storage_init());
  ESP_ERROR_CHECK(roster_init());

  if (timekeeper_init("") != ESP_OK) {
    // Keep running: punches stay blocked until SNTP sets a valid time.
    ESP_LOGW(TAG, "RTC invalid at boot; waiting for SNTP");
  }
  app_state_t state = app_state_transition(
      APP_STATE_BOOT, fp_init() == ESP_OK ? APP_EVENT_READY : APP_EVENT_SENSOR_ERROR);
  if (state == APP_STATE_SENSOR_RECOVERY)
    fail("Sensor Error", "Periksa Kabel AS608");
  ESP_ERROR_CHECK(net_init());

  int matched_slot = -1;
  while (1) {
    watchdog_feed();
    if (state == APP_STATE_SENSOR_RECOVERY) {
      if (fp_recover() != ESP_OK) {
        fail("Sensor Error", "Reconectando AS608");
        vTaskDelay(pdMS_TO_TICKS(1000));
        continue;
      }
      state = app_state_transition(state, APP_EVENT_READY);
      reconcile_awaiting_reports();
    }
    if (state == APP_STATE_IDLE) {
      board_led_set(0, 0, 0);
      reconcile_awaiting_reports();
      process_pending_deletes();

      roster_entry_t missing;
      if (check_missing_active_templates(&missing)) {
        char sub[64];
        snprintf(sub, sizeof(sub), "Slot %d - Perbaiki Di Aunex", missing.slot);
        board_led_set(30, 20, 0);
        ui_result(UI_WARN, "Template Hilang", "", sub);
        vTaskDelay(pdMS_TO_TICKS(HOLD_TEMPLATE_WARNING_MS));
        drain_finger();
        continue;
      }

      ui_idle();
      button_hold_t enroll_hold = {0};
      button_hold_t info_hold = {0};
      while (1) {
        watchdog_feed();
        if (button_input_held(BUTTON_PULANG, 3000, &info_hold)) {
          state = app_state_transition(state, APP_EVENT_INFO_REQUEST);
          break;
        }
        if (button_input_held(BUTTON_MASUK, 3000, &enroll_hold)) {
          state = app_state_transition(state, APP_EVENT_ENROLL_REQUEST);
          break;
        }
        int id = fp_search_detected(ui_scanning);
        if (id >= 0) {
          matched_slot = id;
          state = app_state_transition(state, APP_EVENT_FINGER_MATCHED);
          break;
        }
        if (id == -2) {
          fail("Sensor Error", "Reconectando AS608");
          state = app_state_transition(state, APP_EVENT_SENSOR_ERROR);
          break;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
      }
      continue;
    }
    if (state == APP_STATE_DEVICE_INFO) {
      ui_device_info(esp_app_get_description()->version);
      vTaskDelay(pdMS_TO_TICKS(5000));
      state = app_state_transition(state, APP_EVENT_FINISHED);
      continue;
    }
    if (state == APP_STATE_ENROLLMENT) {
      enrollment_menu();
      vTaskDelay(pdMS_TO_TICKS(500));
      ui_idle();
      drain_finger();
      state = app_state_transition(state, APP_EVENT_FINISHED);
      continue;
    }
    if (state == APP_STATE_ATTENDANCE) {
      uint32_t hold_ms = clock_flow(matched_slot);
      vTaskDelay(pdMS_TO_TICKS(hold_ms));
      drain_finger();
      state = app_state_transition(state, APP_EVENT_FINISHED);
      continue;
    }
  }
}
