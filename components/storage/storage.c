#include "storage.h"
#include "attendance_rules.h"
#include "esp_littlefs.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define FILE_PATH "/data/events-v2.bin"
#define TMP_PATH "/data/events-v2.bin.tmp"
#define OLD_PATH "/data/events.bin"

static SemaphoreHandle_t s_lock;

static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

static void make_event_id(char out[33]) {
  uint8_t b[16];
  for (int i = 0; i < 4; i++) {
    uint32_t r = esp_random();
    memcpy(b + i * 4, &r, 4);
  }
  static const char hex[] = "0123456789abcdef";
  for (int i = 0; i < 16; i++) {
    out[i * 2] = hex[b[i] >> 4];
    out[i * 2 + 1] = hex[b[i] & 0x0F];
  }
  out[32] = 0;
}

esp_err_t storage_init(void) {
  const esp_vfs_littlefs_conf_t cfg = {
      .base_path = "/data",
      .partition_label = "storage",
      .format_if_mount_failed = true,
  };
  esp_err_t err = esp_vfs_littlefs_register(&cfg);
  if (err != ESP_OK)
    return err;
  s_lock = xSemaphoreCreateMutex();
  if (!s_lock)
    return ESP_ERR_NO_MEM;
  // Drop a torn trailing record from a power loss mid-append.
  struct stat st;
  if (stat(FILE_PATH, &st) == 0) {
    off_t whole = st.st_size - (st.st_size % (off_t)sizeof(event_t));
    if (whole != st.st_size)
      truncate(FILE_PATH, whole);
  }
  return ESP_OK;
}

bool storage_add(const char *employee_id, uint16_t slot, ev_type_t type) {
  event_t ev = {0};
  make_event_id(ev.event_id);
  strncpy(ev.employee_id, employee_id, sizeof(ev.employee_id) - 1);
  ev.ts = time(NULL);
  ev.slot = slot;
  ev.type = (uint8_t)type;
  ev.state = EV_PENDING;

  lock();
  FILE *f = fopen(FILE_PATH, "ab");
  if (!f) {
    unlock();
    return false;
  }
  bool ok = fwrite(&ev, sizeof(ev), 1, f) == 1;
  ok = ok && fflush(f) == 0;
  ok = ok && fsync(fileno(f)) == 0;
  ok = (fclose(f) == 0) && ok;
  unlock();
  return ok;
}

ev_type_t storage_suggest(const char *employee_id, time_t now) {
  lock();
  FILE *f = fopen(FILE_PATH, "rb");
  if (!f) {
    unlock();
    return EV_IN;
  }
  event_t ev, last = {0};
  while (fread(&ev, sizeof(ev), 1, f) == 1) {
    if (strcmp(ev.employee_id, employee_id) == 0)
      last = ev;
  }
  fclose(f);
  unlock();
  struct tm current_local = {0};
  localtime_r(&now, &current_local);
  int32_t current_day = (current_local.tm_year + 1900) * 366 +
                        current_local.tm_yday;
  struct tm last_local = {0};
  time_t last_ts = (time_t)last.ts;
  if (last.type)
    localtime_r(&last_ts, &last_local);
  int32_t last_day = (last_local.tm_year + 1900) * 366 + last_local.tm_yday;
  attendance_rule_type_t suggested = attendance_rule_suggest(
      last.type != 0,
      last.type == EV_OUT ? ATTENDANCE_RULE_OUT : ATTENDANCE_RULE_IN,
      last_ts, now, last_day, current_day);
  return (ev_type_t)suggested;
}

static int count_state(int want_pending, int want_rejected) {
  lock();
  FILE *f = fopen(FILE_PATH, "rb");
  if (!f) {
    unlock();
    return 0;
  }
  int n = 0;
  event_t ev;
  while (fread(&ev, sizeof(ev), 1, f) == 1) {
    if ((want_pending && ev.state == EV_PENDING) ||
        (want_rejected && ev.state == EV_REJECTED))
      n++;
  }
  fclose(f);
  unlock();
  return n;
}

int storage_total(void) {
  struct stat st;
  return stat(FILE_PATH, &st) == 0 ? (int)(st.st_size / (off_t)sizeof(event_t)) : 0;
}

int storage_unsynced_count(void) { return count_state(1, 1); }

int storage_oldest_pending(int max, event_t *out) {
  if (max <= 0 || !out)
    return 0;
  lock();
  FILE *f = fopen(FILE_PATH, "rb");
  if (!f) {
    unlock();
    return 0;
  }
  int n = 0;
  event_t ev;
  while (n < max && fread(&ev, sizeof(ev), 1, f) == 1) {
    if (ev.state == EV_PENDING)
      out[n++] = ev;
  }
  fclose(f);
  unlock();
  return n;
}

bool storage_mark(const char *event_id, uint8_t state, const char *reason) {
  lock();
  FILE *f = fopen(FILE_PATH, "r+b");
  if (!f) {
    unlock();
    return false;
  }
  bool ok = false;
  event_t ev;
  long off = 0;
  while (fread(&ev, sizeof(ev), 1, f) == 1) {
    if (strcmp(ev.event_id, event_id) == 0) {
      char r[49] = {0};
      if (reason)
        strncpy(r, reason, sizeof(r) - 1);
      ok = fseek(f, off + (long)offsetof(event_t, reject_reason), SEEK_SET) == 0 &&
           fwrite(r, sizeof(r), 1, f) == 1 &&
           fseek(f, off + (long)offsetof(event_t, state), SEEK_SET) == 0 &&
           fwrite(&state, 1, 1, f) == 1 && fflush(f) == 0 && fsync(fileno(f)) == 0;
      break;
    }
    off += (long)sizeof(event_t);
  }
  fclose(f);
  unlock();
  return ok;
}

typedef struct {
  char employee_id[65];
  long last_off;
} last_seen_t;

void storage_compact(void) {
  lock();
  FILE *f = fopen(FILE_PATH, "rb");
  if (!f) {
    unlock();
    return;
  }
  last_seen_t *seen = NULL;
  size_t n_seen = 0, cap = 0;
  event_t ev;
  long off = 0;
  while (fread(&ev, sizeof(ev), 1, f) == 1) {
    if (ev.state == EV_SYNCED) {
      size_t i;
      for (i = 0; i < n_seen; i++) {
        if (strcmp(seen[i].employee_id, ev.employee_id) == 0)
          break;
      }
      if (i == n_seen) {
        if (n_seen == cap) {
          cap = cap ? cap * 2 : 16;
          last_seen_t *grown = realloc(seen, cap * sizeof(*grown));
          if (!grown) {
            free(seen);
            fclose(f);
            unlock();
            return;
          }
          seen = grown;
        }
        strncpy(seen[n_seen].employee_id, ev.employee_id,
                sizeof(seen[n_seen].employee_id) - 1);
        n_seen++;
      }
      seen[i].last_off = off;
    }
    off += (long)sizeof(event_t);
  }
  fseek(f, 0, SEEK_SET);

  FILE *t = fopen(TMP_PATH, "wb");
  if (!t) {
    free(seen);
    fclose(f);
    unlock();
    return;
  }
  bool ok = true;
  off = 0;
  while (fread(&ev, sizeof(ev), 1, f) == 1) {
    bool keep = ev.state != EV_SYNCED;
    if (ev.state == EV_SYNCED) {
      for (size_t i = 0; i < n_seen; i++) {
        if (seen[i].last_off == off) {
          keep = true;
          break;
        }
      }
    }
    if (keep && fwrite(&ev, sizeof(ev), 1, t) != 1)
      ok = false;
    off += (long)sizeof(event_t);
  }
  free(seen);
  fclose(f);
  ok = ok && fflush(t) == 0 && fsync(fileno(t)) == 0;
  ok = (fclose(t) == 0) && ok;
  if (!ok || rename(TMP_PATH, FILE_PATH) != 0)
    remove(TMP_PATH);
  unlock();
}

bool storage_remove_event_files(void) {
  lock();
  remove(FILE_PATH);
  remove(TMP_PATH);
  remove(OLD_PATH);
  unlock();
  return true;
}
