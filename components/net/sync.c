#include "net.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "roster.h"
#include "storage.h"
#include "timekeeper.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "sync"
#define BASE_URL "https://aunex-api.aun.co.id"
#define MAX_BODY (256 * 1024)
#define TOKEN_RETRY_MS (15 * 60 * 1000u)
#define BACKOFF_MAX_MS (5 * 60 * 1000u)
#define SYNC_INTERVAL_MS (5 * 60 * 1000u)
#define REPORT_RETRY_INITIAL_MS (30 * 1000u)
#define REPORT_BACKOFF_MAX_MS (15 * 60 * 1000u)

enum { CYCLE_OK = 0, CYCLE_RETRYABLE = 1, CYCLE_BAD_REQUEST = 2, CYCLE_TOKEN = 3 };

typedef struct {
  esp_err_t err;
  int sock_errno;
  int tls_code;
  int tls_flags;
  int status;
  char *body;
  int retry_after; // seconds, -1 if absent/unparseable
} http_result_t;

static roster_entry_t *s_cand;
static event_t *s_pending;
static report_t *s_ready_reports;
static int s_batch;
enum { MAX_REPORT_RETRIES = 128 };
typedef struct {
  uint16_t slot;
  uint8_t action;
  bool used;
  char employee_id[65];
  uint32_t backoff_ms;
  int64_t retry_at_us;
} report_retry_t;
static report_retry_t *s_report_retries;

static report_retry_t *report_retry_state(const report_t *rep, bool create) {
  report_retry_t *empty = NULL;
  for (int i = 0; i < MAX_REPORT_RETRIES; i++) {
    report_retry_t *state = &s_report_retries[i];
    if (state->used && state->slot == rep->slot &&
        state->action == rep->action &&
        strcmp(state->employee_id, rep->employee_id) == 0)
      return state;
    if (!state->used && !empty)
      empty = state;
  }
  if (!create || !empty)
    return NULL;
  memset(empty, 0, sizeof(*empty));
  empty->used = true;
  empty->slot = rep->slot;
  empty->action = rep->action;
  strncpy(empty->employee_id, rep->employee_id, sizeof(empty->employee_id) - 1);
  return empty;
}

static void report_clear_retry(const report_t *rep) {
  report_retry_t *state = report_retry_state(rep, false);
  if (state)
    memset(state, 0, sizeof(*state));
}

static void report_schedule_retry(const report_t *rep) {
  report_retry_t *state = report_retry_state(rep, true);
  if (!state) {
    ESP_LOGE(TAG, "report retry table full for slot=%u", rep->slot);
    return;
  }
  state->backoff_ms = state->backoff_ms
                          ? state->backoff_ms * 2
                          : REPORT_RETRY_INITIAL_MS;
  if (state->backoff_ms > REPORT_BACKOFF_MAX_MS)
    state->backoff_ms = REPORT_BACKOFF_MAX_MS;
  state->retry_at_us = esp_timer_get_time() + (int64_t)state->backoff_ms * 1000;
  ESP_LOGW(TAG, "report slot=%u action=%s retry in %lu ms", rep->slot,
           rep->action == REPORT_ENROLLED ? "enrolled" : "deleted",
           (unsigned long)state->backoff_ms);
}

static uint32_t report_wait_ms(void) {
  int64_t now = esp_timer_get_time();
  int64_t earliest = INT64_MAX;
  for (int i = 0; i < MAX_REPORT_RETRIES; i++) {
    report_retry_t *state = &s_report_retries[i];
    if (state->used && state->retry_at_us && state->retry_at_us < earliest)
      earliest = state->retry_at_us;
  }
  if (earliest == INT64_MAX)
    return UINT32_MAX;
  int64_t remain_us = earliest - now;
  if (remain_us <= 0)
    return 0;
  uint64_t remain_ms = ((uint64_t)remain_us + 999) / 1000;
  return remain_ms > UINT32_MAX ? UINT32_MAX : (uint32_t)remain_ms;
}

static void capture_transport_error(esp_http_client_handle_t client,
                                    http_result_t *res) {
  res->sock_errno = esp_http_client_get_errno(client);
  esp_http_client_get_and_clear_last_tls_error(client, &res->tls_code,
                                               &res->tls_flags);
}

static void log_transport_error(const char *what, const http_result_t *res) {
  ESP_LOGW(TAG,
           "%s network error: err=%s(0x%x) errno=%d tls_code=0x%x "
           "cert_flags=0x%x http_status=%d",
           what, esp_err_to_name(res->err), (unsigned int)res->err,
           res->sock_errno, res->tls_code, res->tls_flags, res->status);
}

static void log_response_error(const char *what, const http_result_t *res) {
  ESP_LOGW(TAG, "%s response body error: err=%s(0x%x) http_status=%d",
           what, esp_err_to_name(res->err), (unsigned int)res->err,
           res->status);
}

static void log_report_http_error(const report_t *rep,
                                  const http_result_t *res) {
  char excerpt[256] = {0};
  const char *src = res->body ? res->body : "";
  const char *token = net_device_token();
  size_t token_len = token ? strlen(token) : 0;
  size_t in = 0, out = 0;
  while (src[in] && in < 200 && out + 1 < sizeof(excerpt)) {
    if (token_len && strncmp(src + in, token, token_len) == 0) {
      static const char redacted[] = "[redacted]";
      size_t n = sizeof(redacted) - 1;
      if (out + n >= sizeof(excerpt))
        break;
      memcpy(excerpt + out, redacted, n);
      out += n;
      in += token_len;
    } else {
      excerpt[out++] = src[in++];
    }
  }
  excerpt[out] = '\0';
  ESP_LOGW(TAG, "report slot=%u action=%s success=%u status=%d response=%s",
           rep->slot, rep->action == REPORT_ENROLLED ? "enrolled" : "deleted",
           rep->success, res->status, excerpt);
}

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
  res->sock_errno = -1;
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
  size_t body_len = body ? strlen(body) : 0;
  if (body_len > INT_MAX) {
    res->err = ESP_ERR_INVALID_SIZE;
    esp_http_client_cleanup(client);
    return;
  }
  if (body) {
    esp_http_client_set_header(client, "Content-Type", "application/json");
  }

  esp_err_t err = esp_http_client_open(client, (int)body_len);
  if (err != ESP_OK) {
    res->err = err;
    capture_transport_error(client, res);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return;
  }
  size_t body_sent = 0;
  while (body_sent < body_len) {
    int written = esp_http_client_write(
        client, body + body_sent, (int)(body_len - body_sent));
    if (written <= 0) {
      res->err = ESP_FAIL;
      capture_transport_error(client, res);
      esp_http_client_close(client);
      esp_http_client_cleanup(client);
      return;
    }
    body_sent += (size_t)written;
  }
  // fetch_headers returns Content-Length (282 here), not ESP_OK, and caches
  // any body bytes delivered alongside the headers for esp_http_client_read.
  int64_t content_length = esp_http_client_fetch_headers(client);
  int status = esp_http_client_get_status_code(client);
  if (status > 0)
    res->status = status;
  if (content_length < 0) {
    res->err = content_length == -ESP_FAIL ? ESP_FAIL : (esp_err_t)-content_length;
    capture_transport_error(client, res);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return;
  }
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
      res->err = (esp_err_t)-n;
      capture_transport_error(client, res);
      break;
    }
    if (n == 0)
      break;
    if (len + (size_t)n + 1 > MAX_BODY) {
      res->err = ESP_ERR_NO_MEM;
      capture_transport_error(client, res);
      break;
    }
    if (len + (size_t)n + 1 > cap) {
      cap = (len + (size_t)n + 1) * 2;
      char *grown = realloc(buf, cap);
      if (!grown) {
        res->err = ESP_ERR_NO_MEM;
        capture_transport_error(client, res);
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
  int n = report_ready(s_ready_reports, MAX_REPORT_RETRIES);
  for (int i = 0; i < MAX_REPORT_RETRIES; i++) {
    report_retry_t *state = &s_report_retries[i];
    if (!state->used)
      continue;
    bool found = false;
    for (int j = 0; j < n; j++) {
      report_t *rep = &s_ready_reports[j];
      if (state->slot == rep->slot && state->action == rep->action &&
          strcmp(state->employee_id, rep->employee_id) == 0) {
        found = true;
        break;
      }
    }
    if (!found)
      memset(state, 0, sizeof(*state));
  }
  if (n == 0)
    return CYCLE_OK;
  int64_t now = esp_timer_get_time();
  for (int i = 0; i < n; i++) {
    report_t *rep = &s_ready_reports[i];
    report_retry_t *state = report_retry_state(rep, false);
    if (state && state->retry_at_us > now)
      continue;
    char path[96];
    snprintf(path, sizeof(path), "/api/device/v1/enrollments/%u/result", rep->slot);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "employeeId", rep->employee_id);
    cJSON_AddStringToObject(root, "action",
                            rep->action == REPORT_ENROLLED ? "enrolled" : "deleted");
    cJSON_AddBoolToObject(root, "success", rep->success != 0);
    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!body) {
      report_schedule_retry(rep);
      continue;
    }

    http_result_t res;
    http_request("POST", path, body, &res);
    free(body);
    if (res.err != ESP_OK && res.status == 0) {
      log_transport_error("report POST", &res);
      free(res.body);
      report_schedule_retry(rep);
      continue;
    }
    if (res.err != ESP_OK) {
      log_response_error("report POST", &res);
      free(res.body);
      report_schedule_retry(rep);
      continue;
    }
    int tok = handle_401(&res, "report");
    if (tok >= 0) {
      free(res.body);
      return tok;
    }
    if (res.status == 200) {
      if (!report_remove(rep->slot, rep->employee_id, rep->action)) {
        ESP_LOGW(TAG, "report slot=%u removal persistence failed", rep->slot);
        free(res.body);
        report_schedule_retry(rep);
        continue;
      }
      report_clear_retry(rep);
    } else if (res.status == 404 || res.status == 409) {
      ESP_LOGW(TAG, "report slot=%u dropped on %d; resyncing", rep->slot, res.status);
      if (report_remove(rep->slot, rep->employee_id, rep->action))
        report_clear_retry(rep);
      else
        report_schedule_retry(rep);
      free(res.body);
      continue; // proceed to GET /sync after attempting remaining reports
    } else if (res.status == 400) {
      ESP_LOGW(TAG, "report slot=%u 400: %.*s", rep->slot, 200,
               res.body ? res.body : "");
      free(res.body);
      report_schedule_retry(rep);
      continue;
    } else {
      log_report_http_error(rep, &res);
      free(res.body);
      report_schedule_retry(rep);
      continue;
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
    log_transport_error("sync GET", &res);
    free(res.body);
    return CYCLE_RETRYABLE;
  }
  if (res.err != ESP_OK) {
    log_response_error("sync GET", &res);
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
  cJSON_AddStringToObject(root, "firmwareVersion",
                          esp_app_get_description()->version);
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
    log_transport_error("events POST", &res);
    free(res.body);
    return CYCLE_RETRYABLE;
  }
  if (res.err != ESP_OK) {
    log_response_error("events POST", &res);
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
  // A report has its own durable queue and retry schedule. A transient
  // report failure must not prevent roster refresh or attendance delivery.
  int roster_rc = sync_roster();
  if (roster_rc != CYCLE_OK)
    return roster_rc;
  rc = sync_events();
  if (rc == CYCLE_OK && storage_total() > 512)
    storage_compact();
  if (rc == CYCLE_OK)
    net_refresh_ui_status();
  return rc;
}

static int sync_queue_cycle(void) {
  int report_rc = sync_reports();
  if (report_rc == CYCLE_TOKEN || report_rc == CYCLE_BAD_REQUEST)
    return report_rc;
  // Keep queued attendance moving even when an enrollment report is failing.
  int rc = sync_events();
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

static void run_queue_cycle(uint32_t *backoff_ms) {
  int rc = sync_queue_cycle();
  if (rc == CYCLE_OK || rc == CYCLE_TOKEN) {
    *backoff_ms = 0;
  } else {
    *backoff_ms = *backoff_ms ? *backoff_ms * 2 : 5000;
    if (*backoff_ms > BACKOFF_MAX_MS)
      *backoff_ms = BACKOFF_MAX_MS;
    ESP_LOGW(TAG, "queue send failed rc=%d; next retry in %lu ms", rc,
             (unsigned long)*backoff_ms);
  }
  net_refresh_ui_status();
}

static void sync_task(void *arg) {
  (void)arg;
  SemaphoreHandle_t sem = net_sync_semaphore();
  uint32_t backoff_ms = 0;
  uint32_t queue_backoff_ms = 0;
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
      queue_backoff_ms = 0;
      continue;
    }
    if (!ready_to_send()) {
      xSemaphoreTake(sem, pdMS_TO_TICKS(SYNC_INTERVAL_MS));
      drain_semaphore();
      continue;
    }
    uint32_t cycle_wait_ms = backoff_ms ? backoff_ms : SYNC_INTERVAL_MS;
    uint32_t report_wait = report_wait_ms();
    uint32_t queue_wait = queue_backoff_ms ? queue_backoff_ms : SYNC_INTERVAL_MS;
    bool report_only_timeout = report_wait < cycle_wait_ms && report_wait < queue_wait;
    bool queue_timeout = !report_only_timeout && queue_wait < cycle_wait_ms;
    uint32_t wait_ms = report_only_timeout ? report_wait
                       : queue_timeout ? queue_wait
                                       : cycle_wait_ms;
    BaseType_t kicked = xSemaphoreTake(sem, pdMS_TO_TICKS(wait_ms));
    drain_semaphore();
    if (!ready_to_send())
      continue;
    if (kicked == pdTRUE && !net_take_full_sync_request()) {
      run_queue_cycle(&queue_backoff_ms);
      continue;
    }
    if (kicked != pdTRUE && report_only_timeout) {
      // Enrollment reports have a separate retry clock. A due report retry
      // must not force an early roster GET or events POST.
      sync_reports();
      net_refresh_ui_status();
      continue;
    }
    if (kicked != pdTRUE && queue_timeout) {
      run_queue_cycle(&queue_backoff_ms);
      continue;
    }
    run_one_cycle(&backoff_ms);
    queue_backoff_ms = 0;
  }
}

void sync_task_start(void) {
  s_cand = heap_caps_malloc(sizeof(roster_entry_t) * 128,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  s_pending = heap_caps_malloc(sizeof(event_t) * 50,
                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  s_ready_reports = heap_caps_malloc(sizeof(report_t) * MAX_REPORT_RETRIES,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  s_report_retries = heap_caps_calloc(MAX_REPORT_RETRIES,
                                      sizeof(*s_report_retries),
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!s_cand)
    s_cand = malloc(sizeof(roster_entry_t) * 128);
  if (!s_pending)
    s_pending = malloc(sizeof(event_t) * 50);
  if (!s_ready_reports)
    s_ready_reports = malloc(sizeof(report_t) * MAX_REPORT_RETRIES);
  if (!s_report_retries)
    s_report_retries = calloc(MAX_REPORT_RETRIES, sizeof(*s_report_retries));
  if (!s_cand || !s_pending || !s_ready_reports || !s_report_retries) {
    ESP_LOGE(TAG, "sync buffers unavailable");
    return;
  }
  s_batch = 50;
  // TLS certificate parsing/verification needs more stack than the prior
  // 6 KiB sync task allocation, especially when the CA bundle is attached.
  xTaskCreate(sync_task, "sync", 12288, NULL, 5, NULL);
  net_kick();
}
