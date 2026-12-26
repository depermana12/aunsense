#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include <time.h>

// set_local: "YYYY-MM-DD HH:MM:SS" (WIB) to set the RTC, or "" to only read it
esp_err_t timekeeper_init(const char *set_local);
bool timekeeper_is_valid(void);
esp_err_t timekeeper_set_utc(time_t utc);
