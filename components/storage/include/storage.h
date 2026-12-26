#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

typedef enum { EV_NONE = 0, EV_IN = 1, EV_OUT = 2 } ev_type_t;

enum { EV_PENDING = 0, EV_SYNCED = 1, EV_REJECTED = 2 };

typedef struct {
  char event_id[33];       // 32 hex chars + NUL, created once with the punch
  char employee_id[65];    // employee code, max 64 bytes
  char reject_reason[49];  // set only when state == EV_REJECTED
  int64_t ts;              // UTC epoch
  uint16_t slot;
  uint8_t type;            // EV_IN / EV_OUT
  uint8_t state;           // EV_PENDING / EV_SYNCED / EV_REJECTED
  uint8_t _pad[2];
} event_t;

esp_err_t storage_init(void);
// Generates event_id, appends and fsyncs before returning.
bool storage_add(const char *employee_id, uint16_t slot, ev_type_t type);
// Suggests type from the employee's last event (any state); EV_NONE = 2-min block.
ev_type_t storage_suggest(const char *employee_id, time_t now);
int storage_total(void);
int storage_unsynced_count(void); // pending + rejected
// Copies the oldest EV_PENDING records in file order. Returns count copied.
int storage_oldest_pending(int max, event_t *out);
// Marks by event_id; reason is stored (truncated) for EV_REJECTED.
bool storage_mark(const char *event_id, uint8_t state, const char *reason);
// Rewrites the file keeping pending/rejected and the last synced per employee.
void storage_compact(void);
// Explicit console factory clear only; never called automatically.
bool storage_remove_event_files(void);
