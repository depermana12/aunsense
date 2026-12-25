#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

typedef enum { EV_NONE = 0, EV_IN = 1, EV_OUT = 2 } ev_type_t;

typedef struct {
  int64_t ts;  // UTC, valid after the RTC step
  uint32_t id; // lets Aunex reject duplicates
  uint16_t slot;
  uint8_t type;
  uint8_t synced;
} event_t;

esp_err_t storage_init(void);
bool storage_add(uint16_t slot, ev_type_t type);
ev_type_t storage_suggest(uint16_t slot, time_t now);
int storage_total(void);