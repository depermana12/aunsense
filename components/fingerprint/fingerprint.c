#include "fingerprint.h"
#include "board.h"
#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <string.h>

#define PORT UART_NUM_1

static SemaphoreHandle_t s_lock;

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
  if (uart_read_bytes(PORT, h, 9, pdMS_TO_TICKS(1000)) != 9)
    return -1;
  int len = (h[7] << 8) | h[8];
  if (h[0] != 0xEF || h[1] != 0x01 || h[6] != 0x07 || len < 3 ||
      len > (int)sizeof(body))
    return -1;
  if (uart_read_bytes(PORT, body, len, pdMS_TO_TICKS(1000)) != len)
    return -1;

  uint16_t check = 0x07 + h[7] + h[8];
  for (int i = 0; i < len - 2; i++)
    check += body[i];
  if (check != ((body[len - 2] << 8) | body[len - 1]))
    return -1;

  if (data && (int)data_len <= len - 3)
    memcpy(data, &body[1], data_len);
  return body[0];
}

#define CMD(data, len, ...)                                                    \
  xfer((const uint8_t[]){__VA_ARGS__}, sizeof((uint8_t[]){__VA_ARGS__}), data, \
       len)

esp_err_t fp_init(void) {
  s_lock = xSemaphoreCreateMutex();
  if (!s_lock)
    return ESP_ERR_NO_MEM;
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
  vTaskDelay(pdMS_TO_TICKS(500)); // tunggu sensor siap
  return CMD(NULL, 0, 0x13, 0, 0, 0, 0) == 0 ? ESP_OK : ESP_FAIL;
}

int fp_count(void) {
  lock();
  uint8_t d[2];
  int n = CMD(d, 2, 0x1D) == 0 ? (d[0] << 8) | d[1] : -1;
  unlock();
  return n;
}

int fp_search(void) {
  lock();
  int r = CMD(NULL, 0, 0x01);
  if (r == 0x02) {
    unlock();
    return -1;
  }
  if (r != 0 || CMD(NULL, 0, 0x02, 1) != 0) {
    unlock();
    return -2;
  }
  uint8_t d[4];
  int id = CMD(d, 4, 0x04, 1, 0, 0, 0, 127) != 0 ? -2 : (d[0] << 8) | d[1];
  unlock();
  return id;
}

bool fp_has(int slot) {
  lock();
  bool ok = CMD(NULL, 0, 0x07, 1, slot >> 8, slot & 0xFF) == 0;
  unlock();
  return ok;
}

bool fp_delete(int slot) {
  lock();
  bool ok = CMD(NULL, 0, 0x0C, slot >> 8, slot & 0xFF) == 0;
  unlock();
  return ok;
}

bool fp_clear_all(void) {
  lock();
  bool ok = CMD(NULL, 0, 0x0D) == 0;
  unlock();
  return ok;
}

static bool wait_finger(bool present) {
  for (int i = 0; i < 100; i++) {
    int r = CMD(NULL, 0, 0x01);
    if (present ? r == 0 : r == 0x02)
      return true;
    vTaskDelay(pdMS_TO_TICKS(100));
  }
  return false;
}

bool fp_enroll(int slot, bool (*say)(const char *msg)) {
  lock();
  bool ok = say("Tempelkan Jari") && wait_finger(true) &&
            CMD(NULL, 0, 0x02, 1) == 0 && say("Angkat Jari") &&
            wait_finger(false) && say("Tempelkan Lagi") && wait_finger(true) &&
            CMD(NULL, 0, 0x02, 2) == 0 && CMD(NULL, 0, 0x05) == 0 &&
            CMD(NULL, 0, 0x06, 1, slot >> 8, slot & 0xFF) == 0;
  unlock();
  return ok;
}