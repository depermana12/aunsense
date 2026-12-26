#include "timekeeper.h"
#include "board.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

static i2c_master_dev_handle_t dev;
static bool s_valid;

static int dec(uint8_t v) { return (v >> 4) * 10 + (v & 0x0F); }
static uint8_t bcd(int v) { return ((v / 10) << 4) | (v % 10); }

// calendar date (UTC) to days since 1970-01-01
static int64_t days(int y, int m, int d) {
  y -= m <= 2;
  int era = y / 400, yoe = y - era * 400;
  int doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
  return era * 146097LL + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

static esp_err_t rd(uint8_t reg, uint8_t *out, size_t n) {
  return i2c_master_transmit_receive(dev, &reg, 1, out, n, 100);
}

esp_err_t timekeeper_init(const char *set_local) {
  setenv("TZ", "WIB-7", 1);
  tzset();

  const i2c_master_bus_config_t bus_cfg = {
      .i2c_port = I2C_NUM_0,
      .sda_io_num = PIN_I2C_SDA,
      .scl_io_num = PIN_I2C_SCL,
      .clk_source = I2C_CLK_SRC_DEFAULT,
      .glitch_ignore_cnt = 7,
      .flags.enable_internal_pullup = true,
  };
  i2c_master_bus_handle_t bus;
  ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &bus), "rtc", "bus");

  const i2c_device_config_t dev_cfg = {
      .dev_addr_length = I2C_ADDR_BIT_LEN_7,
      .device_address = 0x68,
      .scl_speed_hz = 100000,
  };
  ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &dev_cfg, &dev), "rtc",
                      "device");

  struct tm t = {0};
  if (sscanf(set_local, "%d-%d-%d %d:%d:%d", &t.tm_year, &t.tm_mon, &t.tm_mday,
             &t.tm_hour, &t.tm_min, &t.tm_sec) == 6) {
    t.tm_year -= 1900;
    t.tm_mon -= 1;
    time_t epoch = mktime(&t);
    struct tm u;
    gmtime_r(&epoch, &u); // the RTC stores UTC
    const uint8_t w[] = {
        0x00, bcd(u.tm_sec),  bcd(u.tm_min),     bcd(u.tm_hour),
        1,    bcd(u.tm_mday), bcd(u.tm_mon + 1), bcd(u.tm_year % 100)};
    ESP_RETURN_ON_ERROR(i2c_master_transmit(dev, w, sizeof(w), 100), "rtc",
                        "set");
    uint8_t st;
    ESP_RETURN_ON_ERROR(rd(0x0F, &st, 1), "rtc", "status");
    const uint8_t clr[] = {0x0F, st & 0x7F};
    ESP_RETURN_ON_ERROR(i2c_master_transmit(dev, clr, 2, 100), "rtc", "clear");
  }

  uint8_t st, r[7];
  ESP_RETURN_ON_ERROR(rd(0x0F, &st, 1), "rtc", "status");
  if (st & 0x80)
    return ESP_ERR_INVALID_STATE; // clock stopped, time not valid
  ESP_RETURN_ON_ERROR(rd(0x00, r, 7), "rtc", "read");

  int64_t epoch = days(2000 + dec(r[6]), dec(r[5] & 0x1F), dec(r[4])) * 86400 +
                  dec(r[2] & 0x3F) * 3600 + dec(r[1]) * 60 + dec(r[0]);
  const struct timeval tv = {.tv_sec = epoch};
  settimeofday(&tv, NULL);
  s_valid = true;
  return ESP_OK;
}

bool timekeeper_is_valid(void) { return s_valid; }

esp_err_t timekeeper_set_utc(time_t utc) {
  struct tm u;
  gmtime_r(&utc, &u); // the RTC stores UTC
  const uint8_t w[] = {0x00,        bcd(u.tm_sec),  bcd(u.tm_min), bcd(u.tm_hour),
                       (uint8_t)(u.tm_wday + 1), bcd(u.tm_mday),  bcd(u.tm_mon + 1),
                       bcd(u.tm_year % 100)};
  ESP_RETURN_ON_ERROR(i2c_master_transmit(dev, w, sizeof(w), 100), "rtc", "set-utc");
  uint8_t st;
  ESP_RETURN_ON_ERROR(rd(0x0F, &st, 1), "rtc", "status");
  const uint8_t clr[] = {0x0F, (uint8_t)(st & 0x7F)};
  ESP_RETURN_ON_ERROR(i2c_master_transmit(dev, clr, 2, 100), "rtc", "clear");
  const struct timeval tv = {.tv_sec = utc};
  if (settimeofday(&tv, NULL) != 0)
    return ESP_FAIL;
  s_valid = true;
  return ESP_OK;
}