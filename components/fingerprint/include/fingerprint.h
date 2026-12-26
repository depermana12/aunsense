#pragma once
#include "esp_err.h"
#include <stdbool.h>

// say returns false to abort the enrollment (e.g. Pulang pressed)
esp_err_t fp_init(void);
int fp_count(void);  // jumlah template, -1 jika gagal
int fp_search(void); // slot, -1 tidak ada jari, -2 tidak dikenali / gagal
int fp_search_detected(void (*on_detected)(void));
bool fp_enroll(int slot, bool (*say)(const char *msg));
typedef void (*fp_enroll_event_cb_t)(unsigned capture, bool done);
bool fp_enroll_with_events(int slot, bool (*say)(const char *msg),
                           fp_enroll_event_cb_t on_event);
bool fp_has(int slot);
bool fp_delete(int slot);
bool fp_clear_all(void); // console-only factory clear, never automatic
