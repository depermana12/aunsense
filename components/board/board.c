#include "board.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define W 320
#define H 240
#define BAND 40

void board_lcd_test(void) {
  spi_bus_config_t bus = {
      .sclk_io_num = PIN_SPI_SCK,
      .mosi_io_num = PIN_SPI_MOSI,
      .miso_io_num = PIN_SPI_MISO,
      .quadwp_io_num = -1,
      .quadhd_io_num = -1,
      .max_transfer_sz = W * BAND * 2,
  };
  ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));

  esp_lcd_panel_io_handle_t io;
  esp_lcd_panel_io_spi_config_t io_cfg = {
      .cs_gpio_num = PIN_LCD_CS,
      .dc_gpio_num = PIN_LCD_DC,
      .pclk_hz = 20 * 1000 * 1000,
      .spi_mode = 0,
      .trans_queue_depth = 10,
      .lcd_cmd_bits = 8,
      .lcd_param_bits = 8,
  };
  ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI2_HOST, &io_cfg, &io));

  esp_lcd_panel_handle_t panel;
  esp_lcd_panel_dev_config_t panel_cfg = {
      .reset_gpio_num = PIN_LCD_RST,
      .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
      .bits_per_pixel = 16,
  };
  ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(io, &panel_cfg, &panel));
  ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
  ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
  ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel, true)); // landscape
  ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));

  uint16_t *buf = heap_caps_malloc(W * BAND * 2, MALLOC_CAP_DMA);
  assert(buf);

  const uint16_t colors[] = {0xF800, 0x07E0, 0x001F}; // red, green, blue
  const char *names[] = {"RED", "GREEN", "BLUE"};

  for (int i = 0;; i = (i + 1) % 3) {
    for (int p = 0; p < W * BAND; p++)
      buf[p] = __builtin_bswap16(colors[i]);
    for (int y = 0; y < H; y += BAND) {
      ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(panel, 0, y, W, y + BAND, buf));
    }
    ESP_LOGI("lcd", "%s", names[i]);
    vTaskDelay(pdMS_TO_TICKS(1500));
  }
}