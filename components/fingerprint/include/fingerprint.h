#pragma once
#include "esp_err.h"
#include <stdbool.h>

esp_err_t fp_init(void);
int fp_count(void);  // jumlah template, -1 jika gagal
int fp_search(void); // slot, -1 tidak ada jari, -2 tidak dikenali / gagal
bool fp_enroll(int slot, void (*say)(const char *msg));