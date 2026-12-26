#include "fingerprint.h"
#include "board.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <string.h>

#define PORT UART_NUM_1
#define TAG "fingerprint"

static SemaphoreHandle_t s_lock;
static int s_last_confirmation_code = -2;
static bool s_uart_ready;

static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

// Kirim perintah, kembalikan confirmation code (0 = OK, -1 = tidak ada respons)
static int xfer(const uint8_t *cmd, size_t n, uint8_t *data, size_t data_len) {
  uint8_t tx[32] = {0xEF, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0x01, 0, n + 2};
  uint16_t sum = 0x01 + n + 2;
  memcpy(&tx[9], cmd, n);
  for (size_t i = 0; i < n; i++)
    sum += cmd[i];
  tx[9 + n] = sum >> 8;
  tx[10 + n] = sum & 0xFF;

  uart_flush_input(PORT);
  uart_write_bytes(PORT, tx, n + 11);

  uint8_t h[9], body[40];
  if (uart_read_bytes(PORT, h, 9, pdMS_TO_TICKS(1000)) != 9) {
    s_last_confirmation_code = -1;
    return -1;
  }
  int len = (h[7] << 8) | h[8];
  if (h[0] != 0xEF || h[1] != 0x01 || h[6] != 0x07 || len < 3 ||
      len > (int)sizeof(body)) {
    s_last_confirmation_code = -1;
    return -1;
  }
  if (uart_read_bytes(PORT, body, len, pdMS_TO_TICKS(1000)) != len) {
    s_last_confirmation_code = -1;
    return -1;
  }

  uint16_t check = 0x07 + h[7] + h[8];
  for (int i = 0; i < len - 2; i++)
    check += body[i];
  if (check != ((body[len - 2] << 8) | body[len - 1])) {
    s_last_confirmation_code = -1;
    return -1;
  }

  if (data && (int)data_len <= len - 3)
    memcpy(data, &body[1], data_len);
  s_last_confirmation_code = body[0];
  return s_last_confirmation_code;
}

#define CMD(data, len, ...)                                                    \
  xfer((const uint8_t[]){__VA_ARGS__}, sizeof((uint8_t[]){__VA_ARGS__}), data, \
       len)

esp_err_t fp_init(void) {
  if (!s_lock) {
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock)
      return ESP_ERR_NO_MEM;
  }
  if (s_uart_ready)
    return fp_recover();
  const uart_config_t cfg = {
      .baud_rate = 57600,
      .data_bits = UART_DATA_8_BITS,
      .parity = UART_PARITY_DISABLE,
      .stop_bits = UART_STOP_BITS_1,
      .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
      .source_clk = UART_SCLK_DEFAULT,
  };
  ESP_ERROR_CHECK(uart_driver_install(PORT, 512, 0, 0, NULL, 0));
  ESP_ERROR_CHECK(uart_param_config(PORT, &cfg));
  ESP_ERROR_CHECK(uart_set_pin(PORT, PIN_FP_TX, PIN_FP_RX, UART_PIN_NO_CHANGE,
                               UART_PIN_NO_CHANGE));
  s_uart_ready = true;
  vTaskDelay(pdMS_TO_TICKS(500)); // tunggu sensor siap
  return fp_recover();
}

esp_err_t fp_recover(void) {
  if (!s_lock || !s_uart_ready)
    return ESP_ERR_INVALID_STATE;
  lock();
  esp_err_t result = ESP_FAIL;
  for (int attempt = 0; attempt < 3; attempt++) {
    uart_flush_input(PORT);
    if (CMD(NULL, 0, 0x13, 0, 0, 0, 0) == 0) {
      result = ESP_OK;
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(150));
  }
  unlock();
  return result;
}

int fp_count(void) {
  lock();
  uint8_t d[2];
  int n = CMD(d, 2, 0x1D) == 0 ? (d[0] << 8) | d[1] : -1;
  unlock();
  return n;
}

int fp_search_detected(void (*on_detected)(void)) {
  lock();
  int r = CMD(NULL, 0, 0x01);
  if (r == 0x02) {
    unlock();
    return -1;
  }
  if (r != 0) {
    unlock();
    return -2;
  }
  if (on_detected)
    on_detected();
  if (CMD(NULL, 0, 0x02, 1) != 0) {
    unlock();
    return -2;
  }
  uint8_t d[4];
  int id = CMD(d, 4, 0x04, 1, 0, 0, 0, 127) != 0 ? -2 : (d[0] << 8) | d[1];
  unlock();
  return id;
}

int fp_search(void) { return fp_search_detected(NULL); }

fp_result_t fp_has(int slot) {
  if (slot < 0 || slot > 127)
    return FP_ERROR;
  lock();
  // ReadIndexTable reports occupancy independently from transport and sensor
  // errors. Bit zero of each byte is the lowest numbered slot in that byte.
  uint8_t table[32] = {0};
  int code = CMD(table, sizeof(table), 0x1F, 0);
  unlock();
  if (code != 0)
    return FP_ERROR;
  return (table[slot / 8] & (1u << (slot % 8))) ? FP_YES : FP_NO;
}

fp_result_t fp_delete(int slot) {
  fp_result_t present = fp_has(slot);
  if (present != FP_YES)
    return present;
  lock();
  bool ok = CMD(NULL, 0, 0x0C, slot >> 8, slot & 0xFF) == 0;
  unlock();
  fp_result_t after = fp_has(slot);
  if (after == FP_NO)
    return FP_YES;
  if (after == FP_ERROR || !ok)
    return FP_ERROR;
  return FP_ERROR;
}

bool fp_clear_all(void) {
  lock();
  bool ok = CMD(NULL, 0, 0x0D) == 0;
  unlock();
  return ok;
}

static bool wait_finger(bool present) {
  for (int i = 0; i < 100; i++) {
    ESP_ERROR_CHECK(esp_task_wdt_reset());
    int r = CMD(NULL, 0, 0x01);
    if (present ? r == 0 : r == 0x02)
      return true;
    vTaskDelay(pdMS_TO_TICKS(100));
  }
  return false;
}

bool fp_enroll_with_events(int slot, bool (*say)(const char *msg),
                           fp_enroll_event_cb_t on_event) {
  lock();
  bool ok = false;
  const char *failed_step = NULL;
#define ENROLL_CHECK(step, expression)                                        \
  do {                                                                         \
    s_last_confirmation_code = -2;                                             \
    if (!(expression)) {                                                       \
      failed_step = step;                                                     \
      goto enroll_done;                                                        \
    }                                                                          \
  } while (0)

  ENROLL_CHECK("prompt_first", say("Tempelkan Jari"));
  ENROLL_CHECK("detect_first", wait_finger(true));
  ENROLL_CHECK("capture_first", CMD(NULL, 0, 0x02, 1) == 0);
  if (on_event)
    on_event(1, false);
  ENROLL_CHECK("prompt_release_first", say("Lepaskan Jari"));
  ENROLL_CHECK("release_first", wait_finger(false));
  ENROLL_CHECK("prompt_second", say("Tempelkan Lagi"));
  ENROLL_CHECK("detect_second", wait_finger(true));
  ENROLL_CHECK("capture_second", CMD(NULL, 0, 0x02, 2) == 0);
  if (on_event)
    on_event(2, false);
  ENROLL_CHECK("create_model", CMD(NULL, 0, 0x05) == 0);
  ENROLL_CHECK("store_template", CMD(NULL, 0, 0x06, 1, slot >> 8,
                                      slot & 0xFF) == 0);
  ok = true;
  if (on_event)
    on_event(2, true);

enroll_done:
  if (failed_step) {
    if (s_last_confirmation_code >= 0)
      ESP_LOGW(TAG, "enroll slot=%d failed step=%s confirmation=0x%02x", slot,
               failed_step, s_last_confirmation_code);
    else if (s_last_confirmation_code == -1)
      ESP_LOGW(TAG,
               "enroll slot=%d failed step=%s confirmation=unavailable "
               "(UART/packet error)",
               slot, failed_step);
    else
      ESP_LOGW(TAG, "enroll slot=%d failed step=%s confirmation=not-issued",
               slot, failed_step);
  }
#undef ENROLL_CHECK
  unlock();
  return ok;
}

bool fp_enroll(int slot, bool (*say)(const char *msg)) {
  return fp_enroll_with_events(slot, say, NULL);
}
