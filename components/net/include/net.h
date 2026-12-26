#pragma once
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <stdbool.h>

typedef struct {
  bool provisioned;     // Wi-Fi SSID stored in NVS
  bool wifi_online;
  bool token_rejected;  // last sync got 401; sending stopped until token_set
  bool time_valid;
  int unsynced;
} net_status_t;

esp_err_t net_init(void);
void net_kick(void); // wake the sync task now (after a punch, provisioning, boot)
void net_kick_queue(void); // send queued reports/events without fetching roster
bool net_take_full_sync_request(void);
net_status_t net_status(void);
void net_refresh_ui_status(void);

// Shared with sync.c (same component, declared here for simplicity).
SemaphoreHandle_t net_sync_semaphore(void);
const char *net_device_token(void);
bool net_wifi_online(void);
bool net_token_is_rejected(void);
void net_set_token_rejected(bool rejected);
void sync_task_start(void);
