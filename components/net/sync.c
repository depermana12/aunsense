#include "net.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "roster.h"
#include "storage.h"
#include "timekeeper.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "sync"
#define BASE_URL "https://aunex-api.aun.co.id"
#define FW_VERSION "0.2.0"
#define MAX_BODY (256 * 1024)
#define TOKEN_RETRY_MS (15 * 60 * 1000u)
#define BACKOFF_MAX_MS (5 * 60 * 1000u)

enum { CYCLE_OK = 0, CYCLE_RETRYABLE = 1, CYCLE_BAD_REQUEST = 2, CYCLE_TOKEN = 3 };

typedef struct {
  esp_err_t err;
  int status;
  char *body;
  int retry_after; // seconds, -1 if absent/unparseable
} http_result_t;

static roster_entry_t *s_cand;
static event_t *s_pending;
static int s_batch;

static void sleep_retry_after(const http_result_t *res) {
  int sec = res->retry_after;
  if (sec <= 0)
    sec = 60;
  if (sec > 300)
    sec = 300;
  ESP_LOGW(TAG, "429 rate limited; waiting %ds", sec);
  vTaskDelay(pdMS_TO_TICKS(sec * 1000));
}

// One HTTPS attempt. Caller frees res->body.
static void http_once(const char *method, const char *path, const char *body,
                      http_result_t *res) {
  memset(res, 0, sizeof(*res));
  res->retry_after = -1;
  char url[256];
  snprintf(url, sizeof(url), "%s%s", BASE_URL, path);
  const char *token = net_device_token();

  esp_http_client_config_t cfg = {
      .url = url,
      .timeout_ms = 15000,
      .crt_bundle_attach = esp_crt_bundle_attach,
      .method = strcmp(method, "POST") == 0 ? HTTP_METHOD_POST : HTTP_METHOD_GET,
  };
  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  if (!client) {
    res->err = ESP_ERR_NO_MEM;
    return;
  }
  char auth[288];
  snprintf(auth, sizeof(auth), "Bearer %s", token);
  esp_http_client_set_header(client, "Authorization", auth);
  esp_http_client_set_header(client, "Accept", "application/json");
  if (body) {
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_post_field(client, body, strlen(body));
  }

  esp_err_t err = esp_http_client_open(client, 0);
  if (err == ESP_OK)
    err = esp_http_client_fetch_headers(client);
  if (err != ESP_OK) {
    res->err = err;
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return;
  }
  res->status = esp_http_client_get_status_code(client);
  char *ra = NULL;
  if (esp_http_client_get_header(client, "Retry-After", &ra) == ESP_OK && ra) {
    int v = atoi(ra);
    if (v > 0)
      res->retry_after = v;
  }

  size_t cap = 4096, len = 0;
  char *buf = malloc(cap);
  if (!buf) {
    res->err = ESP_ERR_NO_MEM;
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return;
  }
  char chunk[1024];
  while (1) {
    int n = esp_http_client_read(client, chunk, sizeof(chunk));
    if (n < 0) {
      res->err = ESP_ERR_HTTP_READ_TIMEOUT;
      break;
    }
    if (n == 0)
      break;
    if (len + (size_t)n + 1 > MAX_BODY) {
      res->err = ESP_ERR_NO_MEM;
      break;
    }
    if (len + (size_t)n + 1 > cap) {
      cap = (len + (size_t)n + 1) * 2;
      char *grown = realloc(buf, cap);
      if (!grown) {
        res->err = ESP_ERR_NO_MEM;
        break;
      }
      buf = grown;
    }
    memcpy(buf + len, chunk, n);
    len += (size_t)n;
  }
  esp_http_client_close(client);
  esp_http_client_cleanup(client);
  buf[len] = 0;
  res->body = buf;
  if (res->status == 0 && res->err == ESP_OK)
    res->err = ESP_FAIL;
}

// Retries the same request on 429 (honoring Retry-After), at most 3 attempts.
static void http_request(const char *method, const char *path, const char *body,
                         http_result_t *res) {
  for (int attempt = 0; attempt < 3; attempt++) {
    http_once(method, path, body, res);
    if (res->status != 429)
      return;
    if (attempt == 2)
      return;
    sleep_retry_after(res);
    free(res->body);
    res->body = NULL;
  }
}

static int handle_401(http_result_t *res, const char *what) {
  if (res->status == 401) {
    ESP_LOGW(TAG, "%s: 401 token rejected; stopping sends", what);
    net_set_token_rejected(true);
    return CYCLE_TOKEN;
  }
  return -1;
}

static int sync_reports(void) {
  report_t reps[16];
  int n = report_ready(reps, 16);
  for (int i = 0; i < n; i++) {
    report_t *rep = &reps[i];
    char path[96];
    snprintf(path, sizeof(path), "/api/device/v1/enrollments/%u/result", rep->slot);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "employeeId", rep->employee_id);
    cJSON_AddStringToObject(root, "action",
                            rep->action == REPORT_ENROLLED ? "enrolled" : "deleted");
    cJSON_AddBoolToObject(root, "success", rep->success != 0);
    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!body)
      return CYCLE_RETRYABLE;

    http_result_t res;
    http_request("POST", path, body, &res);
    free(body);
    if (res.err != ESP_OK && res.status == 0) {
      ESP_LOGW(TAG, "report slot=%u network error", rep->slot);
      free(res.body);
      return CYCLE_RETRYABLE;
    }
    int tok = handle_401(&res, "report");
    if (tok >= 0) {
      free(res.body);
      return tok;
    }
    if (res.status == 200) {
      report_remove(rep->slot, rep->employee_id, rep->action);
    } else if (res.status == 404 || res.status == 409) {
      ESP_LOGW(TAG, "report slot=%u dropped on %d; resyncing", rep->slot, res.status);
      report_remove(rep->slot, rep->employee_id, rep->action);
      free(res.body);
      return CYCLE_OK; // proceed to GET /sync now
    } else if (res.status == 400) {
      ESP_LOGW(TAG, "report slot=%u 400: %.*s", rep->slot, 200,
               res.body ? res.body : "");
      free(res.body);
      return CYCLE_BAD_REQUEST;
    } else {
      ESP_LOGW(TAG, "report slot=%u status=%d", rep->slot, res.status);
      free(res.body);
      return CYCLE_RETRYABLE;
    }
    free(res.body);
  }
  return CYCLE_OK;
}

static int parse_roster(const char *body) {
  cJSON *root = cJSON_Parse(body);
  if (!root) {
    ESP_LOGW(TAG, "sync: invalid JSON");
    return CYCLE_RETRYABLE;
  }
  cJSON *server_time = cJSON_GetObjectItem(root, "serverTime");
  if (cJSON_IsString(server_time))
    ESP_LOGI(TAG, "sync: serverTime=%s", server_time->valuestring);
  cJSON *arr = cJSON_GetObjectItem(root, "roster");
  if (!cJSON_IsArray(arr)) {
    ESP_LOGW(TAG, "sync: roster missing");
    cJSON_Delete(root);
    return CYCLE_RETRYABLE;
  }
  int count = cJSON_GetArraySize(arr);
  if (count > 128) {
    ESP_LOGW(TAG, "sync: roster too large (%d)", count);
    cJSON_Delete(root);
    return CYCLE_RETRYABLE;
  }
  bool seen[128] = {0};
  for (int i = 0; i < count; i++) {
    cJSON *it = cJSON_GetArrayItem(arr, i);
    roster_entry_t *e = &s_cand[i];
    memset(e, 0, sizeof(*e));
    cJSON *slot = cJSON_GetObjectItem(it, "slot");
    cJSON *emp = cJSON_GetObjectItem(it, "employeeId");
    cJSON *name = cJSON_GetObjectItem(it, "displayName");
    cJSON *admin = cJSON_GetObjectItem(it, "isAdmin");
    cJSON *status = cJSON_GetObjectItem(it, "status");
    bool ok = cJSON_IsNumber(slot) && slot->valueint >= 0 && slot->valueint <= 127 &&
              !seen[slot->valueint] && cJSON_IsString(emp) && emp->valuestring &&
              strlen(emp->valuestring) >= 1 && strlen(emp->valuestring) <= 64 &&
              cJSON_IsString(name) && cJSON_IsBool(admin) && cJSON_IsString(status);
    if (ok) {
      if (strcmp(status->valuestring, "pending_enroll") == 0)
        e->status = ROSTER_PENDING_ENROLL;
      else if (strcmp(status->valuestring, "active") == 0)
        e->status = ROSTER_ACTIVE;
      else if (strcmp(status->valuestring, "pending_delete") == 0)
        e->status = ROSTER_PENDING_DELETE;
      else
        ok = false;
    }
    if (!ok) {
      ESP_LOGW(TAG, "sync: roster entry %d invalid; keeping old cache", i);
      cJSON_Delete(root);
      return CYCLE_RETRYABLE;
    }
    seen[slot->valueint] = true;
    e->slot = (uint16_t)slot->valueint;
    e->is_admin = admin->valueint != 0;
    strncpy(e->employee_id, emp->valuestring, sizeof(e->employee_id) - 1);
    roster_copy_display_name(e->display_name, name->valuestring);
  }
  cJSON_Delete(root);
  if (!roster_replace(s_cand, count)) {
    ESP_LOGW(TAG, "sync: roster replace failed; keeping old cache");
    return CYCLE_RETRYABLE;
  }
  ESP_LOGI(TAG, "sync: roster updated (%d entries)", count);
  return CYCLE_OK;
}

static int sync_roster(void) {
  http_result_t res;
  http_request("GET", "/api/device/v1/sync", NULL, &res);
  if (res.err != ESP_OK && res.status == 0) {
    ESP_LOGW(TAG, "sync GET network error");
    free(res.body);
    return CYCLE_RETRYABLE;
  }
  int tok = handle_401(&res, "sync GET");
  if (tok >= 0) {
    free(res.body);
    return tok;
  }
  if (res.status == 400) {
    ESP_LOGW(TAG, "sync GET 400: %.*s", 200, res.body ? res.body : "");
    free(res.body);
    return CYCLE_BAD_REQUEST;
  }
  if (res.status != 200) {
    ESP_LOGW(TAG, "sync GET status=%d", res.status);
    free(res.body);
    return CYCLE_RETRYABLE;
  }
  int rc = parse_roster(res.body ? res.body : "");
  free(res.body);
  return rc;
}

// Returns codes as in sync_cycle; documented {results:[...]} shape only.
static int upload_events_once(int *progress_out) {
  *progress_out = 0;
  int n = storage_oldest_pending(s_batch, s_pending);
  if (n == 0)
    return CYCLE_OK;

  cJSON *root = cJSON_CreateObject();
  cJSON_AddStringToObject(root, "firmwareVersion", FW_VERSION);
  cJSON *events = cJSON_CreateArray();
  cJSON_AddItemToObject(root, "events", events);
  for (int i = 0; i < n; i++) {
    event_t *ev = &s_pending[i];
    char occurred[24];
    time_t t = (time_t)ev->ts;
    struct tm u;
    gmtime_r(&t, &u);
    strftime(occurred, sizeof(occurred), "%Y-%m-%dT%H:%M:%SZ", &u);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "eventId", ev->event_id);
    cJSON_AddStringToObject(o, "employeeId", ev->employee_id);
    cJSON_AddNumberToObject(o, "slot", ev->slot);
    cJSON_AddStringToObject(o, "type", ev->type == EV_IN ? "IN" : "OUT");
    cJSON_AddStringToObject(o, "occurredAt", occurred);
    cJSON_AddItemToArray(events, o);
  }
  char *body = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (!body)
    return CYCLE_RETRYABLE;

  http_result_t res;
  http_request("POST", "/api/device/v1/events", body, &res);
  free(body);
  if (res.err != ESP_OK && res.status == 0) {
    free(res.body);
    return CYCLE_RETRYABLE;
  }
  int tok = handle_401(&res, "events POST");
  if (tok >= 0) {
    free(res.body);
    return tok;
  }
  if (res.status == 413) {
    free(res.body);
    return -413;
  }
  if (res.status == 400) {
    ESP_LOGW(TAG, "events POST 400 (keeping events): %.*s", 200,
             res.body ? res.body : "");
    free(res.body);
    return CYCLE_BAD_REQUEST;
  }
  if (res.status != 200) {
    ESP_LOGW(TAG, "events POST status=%d", res.status);
    free(res.body);
    return CYCLE_RETRYABLE;
  }

  cJSON *resp = cJSON_Parse(res.body ? res.body : "");
  free(res.body);
  cJSON *results = resp ? cJSON_GetObjectItem(resp, "results") : NULL;
  if (!cJSON_IsArray(results)) {
    ESP_LOGW(TAG, "events POST: results missing");
    cJSON_Delete(resp);
    return CYCLE_RETRYABLE;
  }
  int size = cJSON_GetArraySize(results);
  for (int i = 0; i < size; i++) {
    cJSON *it = cJSON_GetArrayItem(results, i);
    cJSON *eid = cJSON_GetObjectItem(it, "eventId");
    cJSON *st = cJSON_GetObjectItem(it, "status");
    if (!cJSON_IsString(eid) || !cJSON_IsString(st))
      continue;
    if (strcmp(st->valuestring, "accepted") == 0 ||
        strcmp(st->valuestring, "duplicate") == 0) {
      if (storage_mark(eid->valuestring, EV_SYNCED, NULL))
        (*progress_out)++;
    } else if (strcmp(st->valuestring, "rejected") == 0) {
      cJSON *reason = cJSON_GetObjectItem(it, "reason");
      const char *r = cJSON_IsString(reason) ? reason->valuestring : "";
      ESP_LOGW(TAG, "event %s rejected: %s", eid->valuestring, r);
      if (storage_mark(eid->valuestring, EV_REJECTED, r))
        (*progress_out)++;
    } else {
      ESP_LOGW(TAG, "event %s unknown status %s", eid->valuestring, st->valuestring);
    }
  }
  cJSON_Delete(resp);
  return CYCLE_OK;
}

static int sync_events(void) {
  s_batch = 50;
  for (int batches = 0; batches < 20; batches++) {
    int progress = 0;
    int rc = upload_events_once(&progress);
    if (rc == -413) {
      if (s_batch <= 1) {
        ESP_LOGW(TAG, "events POST 413 even at batch=1; backing off");
        return CYCLE_RETRYABLE;
      }
      s_batch = s_batch / 2 > 0 ? s_batch / 2 : 1;
      ESP_LOGW(TAG, "events POST 413; batch halved to %d", s_batch);
      continue;
    }
    if (rc != CYCLE_OK)
      return rc;
    if (progress == 0) {
      if (storage_oldest_pending(1, s_pending) == 0)
        return CYCLE_OK; // drained (n==0 path also lands here)
      ESP_LOGW(TAG, "events batch made no progress; backing off");
      return CYCLE_RETRYABLE;
    }
  }
  return CYCLE_OK;
}

static int sync_cycle(void) {
  int rc = sync_reports();
  if (rc == CYCLE_TOKEN || rc == CYCLE_BAD_REQUEST)
    return rc;
  if (rc != CYCLE_OK)
    return rc; // retryable: next cycle resends reports first again
  rc = sync_roster();
  if (rc != CYCLE_OK)
    return rc;
  rc = sync_events();
  if (rc == CYCLE_OK && storage_total() > 512)
    storage_compact();
  if (rc == CYCLE_OK)
    net_refresh_ui_status();
  return rc;
}

static void drain_semaphore(void) {
  SemaphoreHandle_t sem = net_sync_semaphore();
  while (xSemaphoreTake(sem, 0) == pdTRUE)
    ;
}

static bool ready_to_send(void) {
  return net_wifi_online() && net_device_token()[0] != 0 && timekeeper_is_valid();
}

static void run_one_cycle(uint32_t *backoff_ms) {
  int rc = sync_cycle();
  if (rc == CYCLE_OK || rc == CYCLE_TOKEN) {
    *backoff_ms = 0;
  } else {
    *backoff_ms = *backoff_ms ? *backoff_ms * 2 : 5000;
    if (*backoff_ms > BACKOFF_MAX_MS)
      *backoff_ms = BACKOFF_MAX_MS;
    ESP_LOGW(TAG, "cycle failed rc=%d; next retry in %lu ms", rc,
             (unsigned long)*backoff_ms);
  }
  net_refresh_ui_status();
}

static void sync_task(void *arg) {
  (void)arg;
  SemaphoreHandle_t sem = net_sync_semaphore();
  uint32_t backoff_ms = 0;
  ESP_LOGI(TAG, "sync task started");
  while (1) {
    if (net_token_is_rejected()) {
      // Stop sending, but probe periodically so a server-side fix recovers
      // without a reboot. token_set clears the flag and kicks immediately.
      if (xSemaphoreTake(sem, pdMS_TO_TICKS(TOKEN_RETRY_MS)) == pdTRUE)
        drain_semaphore();
      if (net_token_is_rejected() || !ready_to_send())
        continue;
      run_one_cycle(&backoff_ms);
      continue;
    }
    if (!ready_to_send()) {
      xSemaphoreTake(sem, pdMS_TO_TICKS(60000));
      drain_semaphore();
      continue;
    }
    uint32_t wait_ms = backoff_ms ? backoff_ms : 60000;
    xSemaphoreTake(sem, pdMS_TO_TICKS(wait_ms));
    drain_semaphore();
    if (!ready_to_send())
      continue;
    run_one_cycle(&backoff_ms);
  }
}

void sync_task_start(void) {
  s_cand = heap_caps_malloc(sizeof(roster_entry_t) * 128,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  s_pending = heap_caps_malloc(sizeof(event_t) * 50,
                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!s_cand)
    s_cand = malloc(sizeof(roster_entry_t) * 128);
  if (!s_pending)
    s_pending = malloc(sizeof(event_t) * 50);
  if (!s_cand || !s_pending) {
    ESP_LOGE(TAG, "sync buffers unavailable");
    return;
  }
  s_batch = 50;
  xTaskCreate(sync_task, "sync", 6144, NULL, 5, NULL);
  net_kick();
}
