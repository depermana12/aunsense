#pragma once
#include "esp_err.h"

// set_local: "YYYY-MM-DD HH:MM:SS" (WIB) to set the RTC, or "" to only read it
esp_err_t timekeeper_init(const char *set_local);