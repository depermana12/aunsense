#include "board.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "nvs_flash.h"
#include <inttypes.h>

static const char *TAG = "app";

void app_main(void) {
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES ||
      err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    err = nvs_flash_init();
  }
  ESP_ERROR_CHECK(err);

  uint32_t flash_size = 0;
  ESP_ERROR_CHECK(esp_flash_get_size(NULL, &flash_size));

  ESP_LOGI(TAG, "Flash: %" PRIu32 " MB", flash_size / (1024 * 1024));
  ESP_LOGI(TAG, "PSRAM: %u MB",
           (unsigned)(esp_psram_get_size() / (1024 * 1024)));
  ESP_LOGI(TAG, "Phase 0 OK");
  board_lcd_test();
}