#include "board.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lvgl_port.h"
#include "led_strip.h"

#define W 320
#define H 240
#define BAND 40

static led_strip_handle_t led;

lv_display_t *board_display_init(void) {
  const gpio_config_t bl_cfg = {
      .pin_bit_mask = 1ULL << PIN_LCD_BL,
      .mode = GPIO_MODE_OUTPUT,
      .pull_up_en = GPIO_PULLUP_DISABLE,
      .pull_down_en = GPIO_PULLDOWN_DISABLE,
      .intr_type = GPIO_INTR_DISABLE,
  };
  ESP_ERROR_CHECK(gpio_config(&bl_cfg));
  ESP_ERROR_CHECK(gpio_set_level(PIN_LCD_BL, 1));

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
  ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));

  const lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
  ESP_ERROR_CHECK(lvgl_port_init(&port_cfg));

  const lvgl_port_display_cfg_t disp_cfg = {
      .io_handle = io,
      .panel_handle = panel,
      .buffer_size = W * BAND,
      .double_buffer = true,
      .hres = W,
      .vres = H,
      .rotation = {.swap_xy = true},
      .flags = {.buff_dma = true, .swap_bytes = true},
  };
  return lvgl_port_add_disp(&disp_cfg);
}

void board_led_init(void) {
  led_strip_config_t strip = {.strip_gpio_num = PIN_LED, .max_leds = 1};
  led_strip_rmt_config_t rmt = {.resolution_hz = 10 * 1000 * 1000};
  ESP_ERROR_CHECK(led_strip_new_rmt_device(&strip, &rmt, &led));
  led_strip_clear(led);
}

void board_led_set(uint8_t r, uint8_t g, uint8_t b) {
  led_strip_set_pixel(led, 0, r, g, b);
  led_strip_refresh(led);
}
