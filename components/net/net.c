#include "net.h"
#include "driver/uart.h"
#include "esp_console.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "fingerprint.h"
#include "freertos/event_groups.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "roster.h"
#include "storage.h"
#include "string.h"
#include "timekeeper.h"
#include "ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "net"
#define NS "devicecfg"
#define WIFI_CONNECTED_BIT BIT0

static char s_ssid[33];
static char s_pass[65];
static char s_token[257];
static volatile bool s_online;
static volatile bool s_token_rejected;
static int s_retry;
static EventGroupHandle_t s_wifi_events;
static SemaphoreHandle_t s_sync_sem;
static esp_timer_handle_t s_retry_timer;
static esp_netif_t *s_sta_netif;
static bool s_sntp_started;
static portMUX_TYPE s_sync_request_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_full_sync_requested;

SemaphoreHandle_t net_sync_semaphore(void) { return s_sync_sem; }
const char *net_device_token(void) { return s_token; }
bool net_wifi_online(void) { return s_online; }
bool net_token_is_rejected(void) { return s_token_rejected; }

void net_set_token_rejected(bool rejected) {
  s_token_rejected = rejected;
  net_refresh_ui_status();
}

void net_kick(void) {
  portENTER_CRITICAL(&s_sync_request_mux);
  s_full_sync_requested = true;
  portEXIT_CRITICAL(&s_sync_request_mux);
  if (s_sync_sem)
    xSemaphoreGive(s_sync_sem);
}

void net_kick_queue(void) {
  if (s_sync_sem)
    xSemaphoreGive(s_sync_sem);
}

bool net_take_full_sync_request(void) {
  portENTER_CRITICAL(&s_sync_request_mux);
  bool requested = s_full_sync_requested;
  s_full_sync_requested = false;
  portEXIT_CRITICAL(&s_sync_request_mux);
  return requested;
}

net_status_t net_status(void) {
  net_status_t st = {0};
  st.provisioned = s_ssid[0] != 0;
  st.wifi_online = s_online;
  st.token_rejected = s_token_rejected;
  st.time_valid = timekeeper_is_valid();
  st.unsynced = storage_unsynced_count();
  return st;
}

void net_refresh_ui_status(void) {
  net_status_t st = net_status();
  ui_set_status(st.wifi_online, st.token_rejected, st.unsynced);
}

static esp_err_t nvs_save(const char *ssid, const char *pass, const char *token) {
  nvs_handle_t h;
  esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
  if (err != ESP_OK)
    return err;
  if (ssid)
    err = nvs_set_str(h, "ssid", ssid);
  if (err == ESP_OK && pass)
    err = nvs_set_str(h, "pass", pass);
  if (err == ESP_OK && token)
    err = nvs_set_str(h, "token", token);
  if (err == ESP_OK)
    err = nvs_commit(h);
  nvs_close(h);
  return err;
}

static esp_err_t erase_cfg_key(const char *key) {
  nvs_handle_t h;
  esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
  if (err != ESP_OK)
    return err;
  err = nvs_erase_key(h, key);
  if (err == ESP_OK)
    err = nvs_commit(h);
  nvs_close(h);
  return err;
}

static void load_config(void) {
  nvs_handle_t h;
  if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK)
    return;
  size_t n = sizeof(s_ssid);
  nvs_get_str(h, "ssid", s_ssid, &n);
  n = sizeof(s_pass);
  nvs_get_str(h, "pass", s_pass, &n);
  n = sizeof(s_token);
  nvs_get_str(h, "token", s_token, &n);
  nvs_close(h);
}

static void on_time_sync(struct timeval *tv) {
  if (tv && timekeeper_set_utc(tv->tv_sec) == ESP_OK)
    ESP_LOGI(TAG, "SNTP synced, RTC updated");
  else
    ESP_LOGW(TAG, "SNTP callback: RTC update failed");
  net_kick();
  net_refresh_ui_status();
}

static void start_sntp_once(void) {
  if (s_sntp_started)
    return;
  esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(
      2, ESP_SNTP_SERVER_LIST("pool.ntp.org", "time.google.com"));
  cfg.sync_cb = on_time_sync;
  cfg.wait_for_sync = false;
  cfg.start = true;
  if (esp_netif_sntp_init(&cfg) == ESP_OK) {
    s_sntp_started = true;
    ESP_LOGI(TAG, "SNTP started");
  } else {
    ESP_LOGW(TAG, "SNTP init failed");
  }
}

static void retry_connect(void *arg) {
  (void)arg;
  esp_wifi_connect();
}

static void schedule_reconnect(void) {
  if (!s_ssid[0])
    return;
  int shift = s_retry < 5 ? s_retry : 5;
  uint32_t delay_ms = 1000u << shift;
  s_retry++;
  esp_timer_stop(s_retry_timer);
  esp_timer_start_once(s_retry_timer, (uint64_t)delay_ms * 1000ULL);
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id,
                               void *data) {
  (void)arg;
  (void)data;
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
    if (s_ssid[0])
      esp_wifi_connect();
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    s_online = false;
    xEventGroupClearBits(s_wifi_events, WIFI_CONNECTED_BIT);
    net_refresh_ui_status();
    schedule_reconnect();
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
    char ip[16];
    esp_ip4addr_ntoa(&event->ip_info.ip, ip, sizeof(ip));
    ESP_LOGI(TAG, "Wi-Fi connected %s ssid=%s", ip, s_ssid);
    s_online = true;
    s_retry = 0;
    esp_timer_stop(s_retry_timer);
    xEventGroupSetBits(s_wifi_events, WIFI_CONNECTED_BIT);
    start_sntp_once();
    net_kick();
    net_refresh_ui_status();
  }
}

static void apply_wifi_config(void) {
  wifi_config_t cfg = {0};
  strncpy((char *)cfg.sta.ssid, s_ssid, sizeof(cfg.sta.ssid) - 1);
  strncpy((char *)cfg.sta.password, s_pass, sizeof(cfg.sta.password) - 1);
  cfg.sta.threshold.authmode = s_pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
  esp_wifi_disconnect();
  esp_wifi_set_config(WIFI_IF_STA, &cfg);
  s_retry = 0;
  esp_wifi_connect();
}

// --- Serial provisioning console (secrets are never logged) ---
static int cmd_wifi_set(int argc, char **argv) {
  if (argc < 2) {
    printf("usage: wifi_set <ssid> [password]\n");
    return 1;
  }
  char pass[65] = {0};
  size_t len = 0;
  for (int i = 2; i < argc; i++) {
    size_t alen = strlen(argv[i]);
    if (len + alen + (i > 2 ? 1 : 0) >= sizeof(pass)) {
      printf("password too long\n");
      return 1;
    }
    if (i > 2)
      pass[len++] = ' ';
    memcpy(pass + len, argv[i], alen);
    len += alen;
  }
  if (strlen(argv[1]) >= sizeof(s_ssid)) {
    printf("ssid too long\n");
    return 1;
  }
  strncpy(s_ssid, argv[1], sizeof(s_ssid) - 1);
  s_ssid[sizeof(s_ssid) - 1] = 0;
  strncpy(s_pass, pass, sizeof(s_pass) - 1);
  s_pass[sizeof(s_pass) - 1] = 0;
  if (nvs_save(s_ssid, s_pass, NULL) != ESP_OK) {
    printf("nvs save failed\n");
    return 1;
  }
  apply_wifi_config();
  printf("wifi_saved ssid=%s\n", s_ssid);
  return 0;
}

static int cmd_wifi_clear(int argc, char **argv) {
  (void)argc;
  (void)argv;
  erase_cfg_key("ssid");
  erase_cfg_key("pass");
  s_ssid[0] = 0;
  s_pass[0] = 0;
  esp_wifi_disconnect();
  printf("wifi_cleared\n");
  return 0;
}

static int cmd_token_set(int argc, char **argv) {
  if (argc < 2) {
    printf("usage: token_set <token>\n");
    return 1;
  }
  if (strlen(argv[1]) >= sizeof(s_token)) {
    printf("token too long\n");
    return 1;
  }
  strncpy(s_token, argv[1], sizeof(s_token) - 1);
  s_token[sizeof(s_token) - 1] = 0;
  if (nvs_save(NULL, NULL, s_token) != ESP_OK) {
    printf("nvs save failed\n");
    return 1;
  }
  s_token_rejected = false; // clears the 401 stopped state immediately
  net_kick();
  net_refresh_ui_status();
  printf("token_saved\n");
  return 0;
}

static int cmd_token_clear(int argc, char **argv) {
  (void)argc;
  (void)argv;
  erase_cfg_key("token");
  s_token[0] = 0;
  s_token_rejected = false;
  net_kick();
  net_refresh_ui_status();
  printf("token_cleared\n");
  return 0;
}

static int cmd_net_status(int argc, char **argv) {
  (void)argc;
  (void)argv;
  net_status_t st = net_status();
  char ip[16] = "-";
  esp_netif_ip_info_t info;
  if (s_sta_netif && esp_netif_get_ip_info(s_sta_netif, &info) == ESP_OK)
    esp_ip4addr_ntoa(&info.ip, ip, sizeof(ip));
  printf("ssid=%s online=%d time_valid=%d token_rejected=%d unsynced=%d ip=%s\n",
         s_ssid[0] ? s_ssid : "-", st.wifi_online, st.time_valid,
         st.token_rejected, st.unsynced, ip);
  return 0;
}

static int cmd_sync_now(int argc, char **argv) {
  (void)argc;
  (void)argv;
  net_kick();
  printf("sync_requested\n");
  return 0;
}

static int cmd_storage_clear(int argc, char **argv) {
  if (argc < 2 || strcmp(argv[1], "confirm") != 0) {
    printf("usage: storage_clear confirm\n");
    return 1;
  }
  storage_remove_event_files();
  roster_clear_files();
  net_refresh_ui_status();
  printf("storage_cleared\n");
  return 0;
}

static int cmd_fp_clear(int argc, char **argv) {
  if (argc < 2 || strcmp(argv[1], "confirm") != 0) {
    printf("usage: fp_clear confirm\n");
    return 1;
  }
  printf("fp_cleared=%d\n", fp_clear_all());
  return 0;
}

static void register_console(void) {
  const esp_console_cmd_t cmds[] = {
      {.command = "wifi_set", .help = "wifi_set <ssid> [password]", .func = cmd_wifi_set},
      {.command = "wifi_clear", .help = "wifi_clear", .func = cmd_wifi_clear},
      {.command = "token_set", .help = "token_set <token>", .func = cmd_token_set},
      {.command = "token_clear", .help = "token_clear", .func = cmd_token_clear},
      {.command = "net_status", .help = "net_status", .func = cmd_net_status},
      {.command = "sync_now", .help = "sync_now", .func = cmd_sync_now},
      {.command = "storage_clear", .help = "storage_clear confirm", .func = cmd_storage_clear},
      {.command = "fp_clear", .help = "fp_clear confirm", .func = cmd_fp_clear},
  };
  esp_console_register_help_command();
  for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++)
    ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));

  esp_console_dev_uart_config_t dev = {
      .channel = UART_NUM_0,
      .baud_rate = 115200,
      .tx_gpio_num = -1,
      .rx_gpio_num = -1,
  };
  esp_console_repl_config_t repl_cfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
  repl_cfg.prompt = "device> ";
  repl_cfg.max_cmdline_length = 512;
  esp_console_repl_t *repl = NULL;
  if (esp_console_new_repl_uart(&dev, &repl_cfg, &repl) == ESP_OK)
    esp_console_start_repl(repl);
  else
    ESP_LOGW(TAG, "console REPL failed to start");
}

esp_err_t net_init(void) {
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    err = nvs_flash_init();
  }
  if (err != ESP_OK)
    return err;
  load_config();

  s_sync_sem = xSemaphoreCreateBinary();
  s_wifi_events = xEventGroupCreate();
  if (!s_sync_sem || !s_wifi_events)
    return ESP_ERR_NO_MEM;

  esp_netif_init();
  esp_event_loop_create_default();
  s_sta_netif = esp_netif_create_default_wifi_sta();

  wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));
  ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                              wifi_event_handler, NULL));
  ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                              wifi_event_handler, NULL));
  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
  ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

  const esp_timer_create_args_t timer_args = {
      .callback = retry_connect,
      .name = "wifi_retry",
  };
  ESP_ERROR_CHECK(esp_timer_create(&timer_args, &s_retry_timer));

  if (s_ssid[0]) {
    wifi_config_t cfg = {0};
    strncpy((char *)cfg.sta.ssid, s_ssid, sizeof(cfg.sta.ssid) - 1);
    strncpy((char *)cfg.sta.password, s_pass, sizeof(cfg.sta.password) - 1);
    cfg.sta.threshold.authmode = s_pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
  }
  ESP_ERROR_CHECK(esp_wifi_start());
  if (!s_ssid[0])
    ESP_LOGW(TAG, "Wi-Fi not provisioned; use wifi_set on the serial console");

  register_console();
  sync_task_start();
  net_refresh_ui_status();
  return ESP_OK;
}
