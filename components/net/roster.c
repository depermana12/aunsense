#include "roster.h"
#include "esp_crc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ROSTER_PATH "/data/roster.bin"
#define ROSTER_TMP "/data/roster.bin.tmp"
#define REPORTS_PATH "/data/reports.bin"
#define REPORTS_TMP "/data/reports.bin.tmp"
#define MAX_SLOTS 128
#define MAX_REPORTS 128
#define TAG "roster"

typedef struct {
  char magic[8];
  uint32_t version;
  uint32_t count;
  uint32_t crc;
} roster_file_hdr_t;

static roster_entry_t *s_entries;
static int s_count;
static uint32_t s_version = 1;
static report_t *s_reports;
static int s_report_count;
static SemaphoreHandle_t s_lock;

static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

void roster_copy_display_name(char dst[257], const char *src) {
  memset(dst, 0, 257);
  if (!src)
    return;
  int chars = 0;
  size_t i = 0;
  while (src[i] && chars < 64) {
    uint8_t c = (uint8_t)src[i];
    int len = (c & 0x80) == 0      ? 1
              : (c & 0xE0) == 0xC0 ? 2
              : (c & 0xF0) == 0xE0 ? 3
              : (c & 0xF8) == 0xF0 ? 4
                                   : 1;
    if (i + (size_t)len > 256)
      break;
    if (!src[i + len - 1])
      break; // truncated multi-byte at end of source
    memcpy(dst + i, src + i, len);
    i += (size_t)len;
    chars++;
  }
  dst[i] = 0;
}

static bool entry_valid(const roster_entry_t *e) {
  if (e->slot > 127)
    return false;
  if (e->status > ROSTER_PENDING_DELETE)
    return false;
  if (!memchr(e->employee_id, 0, sizeof(e->employee_id)) ||
      e->employee_id[0] == 0)
    return false;
  if (!memchr(e->display_name, 0, sizeof(e->display_name)))
    return false;
  return true;
}

static int cmp_slot(const void *a, const void *b) {
  return (int)((const roster_entry_t *)a)->slot -
         (int)((const roster_entry_t *)b)->slot;
}

// Caller holds s_lock.
static void apply_report_flags(roster_entry_t *entries, int count) {
  for (int i = 0; i < count; i++) {
    entries[i].report_queued = 0;
    for (int r = 0; r < s_report_count; r++) {
      if (s_reports[r].slot == entries[i].slot &&
          strcmp(s_reports[r].employee_id, entries[i].employee_id) == 0) {
        entries[i].report_queued = 1;
        break;
      }
    }
  }
}

static bool same_content(const roster_entry_t *a, int na, const roster_entry_t *b,
                         int nb) {
  if (na != nb)
    return false;
  for (int i = 0; i < na; i++) {
    if (a[i].slot != b[i].slot || a[i].status != b[i].status ||
        a[i].is_admin != b[i].is_admin ||
        strcmp(a[i].employee_id, b[i].employee_id) != 0 ||
        strcmp(a[i].display_name, b[i].display_name) != 0)
      return false;
  }
  return true;
}

// Caller holds s_lock.
static bool save_roster_file(const roster_entry_t *entries, int count) {
  roster_entry_t *copy = heap_caps_malloc(sizeof(roster_entry_t) * (count ? count : 1),
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!copy)
    copy = malloc(sizeof(roster_entry_t) * (count ? count : 1));
  if (!copy)
    return false;
  memcpy(copy, entries, sizeof(roster_entry_t) * count);
  for (int i = 0; i < count; i++)
    copy[i].report_queued = 0;

  roster_file_hdr_t hdr = {0};
  memcpy(hdr.magic, "AUNROST1", 8);
  hdr.version = 1;
  hdr.count = (uint32_t)count;
  hdr.crc = count ? esp_crc32_le(0, (const uint8_t *)copy,
                                 sizeof(roster_entry_t) * count)
                  : 0;

  FILE *f = fopen(ROSTER_TMP, "wb");
  if (!f) {
    free(copy);
    return false;
  }
  bool ok = fwrite(&hdr, sizeof(hdr), 1, f) == 1 &&
            (count == 0 ||
             fwrite(copy, sizeof(roster_entry_t), count, f) == (size_t)count);
  free(copy);
  ok = ok && fflush(f) == 0 && fsync(fileno(f)) == 0;
  ok = (fclose(f) == 0) && ok;
  if (!ok || rename(ROSTER_TMP, ROSTER_PATH) != 0) {
    remove(ROSTER_TMP);
    return false;
  }
  return true;
}

// Caller holds s_lock.
static bool save_reports_file(void) {
  FILE *f = fopen(REPORTS_TMP, "wb");
  if (!f)
    return false;
  bool ok = s_report_count == 0 ||
            fwrite(s_reports, sizeof(report_t), s_report_count, f) ==
                (size_t)s_report_count;
  ok = ok && fflush(f) == 0 && fsync(fileno(f)) == 0;
  ok = (fclose(f) == 0) && ok;
  if (!ok || rename(REPORTS_TMP, REPORTS_PATH) != 0) {
    remove(REPORTS_TMP);
    return false;
  }
  return true;
}

// Caller holds s_lock.
static int find_report(uint16_t slot, const char *employee_id) {
  for (int i = 0; i < s_report_count; i++) {
    if (s_reports[i].slot == slot &&
        strcmp(s_reports[i].employee_id, employee_id) == 0)
      return i;
  }
  return -1;
}

// Caller holds s_lock.
static void mark_entry_queued(uint16_t slot, const char *employee_id) {
  for (int i = 0; i < s_count; i++) {
    if (s_entries[i].slot == slot &&
        strcmp(s_entries[i].employee_id, employee_id) == 0)
      s_entries[i].report_queued = 1;
  }
}

esp_err_t roster_init(void) {
  s_lock = xSemaphoreCreateMutex();
  if (!s_lock)
    return ESP_ERR_NO_MEM;
  s_entries = heap_caps_malloc(sizeof(roster_entry_t) * MAX_SLOTS,
                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  s_reports = heap_caps_malloc(sizeof(report_t) * MAX_REPORTS,
                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!s_entries || !s_reports)
    return ESP_ERR_NO_MEM;
  s_count = 0;
  s_report_count = 0;

  struct stat st;
  if (stat(REPORTS_PATH, &st) == 0) {
    off_t whole = st.st_size - (st.st_size % (off_t)sizeof(report_t));
    if (whole != st.st_size)
      truncate(REPORTS_PATH, whole);
    FILE *f = fopen(REPORTS_PATH, "rb");
    if (f) {
      report_t r;
      while (s_report_count < MAX_REPORTS && fread(&r, sizeof(r), 1, f) == 1) {
        if (memchr(r.employee_id, 0, sizeof(r.employee_id)))
          s_reports[s_report_count++] = r;
      }
      fclose(f);
    }
  }

  if (stat(ROSTER_PATH, &st) != 0)
    return ESP_OK;
  FILE *f = fopen(ROSTER_PATH, "rb");
  if (!f)
    return ESP_OK;
  roster_file_hdr_t hdr;
  bool ok = fread(&hdr, sizeof(hdr), 1, f) == 1 &&
            memcmp(hdr.magic, "AUNROST1", 8) == 0 && hdr.version == 1 &&
            hdr.count <= MAX_SLOTS &&
            st.st_size == (off_t)(sizeof(hdr) + hdr.count * sizeof(roster_entry_t));
  if (ok && hdr.count > 0) {
    ok = fread(s_entries, sizeof(roster_entry_t), hdr.count, f) == hdr.count;
  }
  fclose(f);
  if (!ok) {
    ESP_LOGW(TAG, "cached roster invalid; starting empty");
    s_count = 0;
    return ESP_OK;
  }
  uint32_t crc = hdr.count ? esp_crc32_le(0, (const uint8_t *)s_entries,
                                           sizeof(roster_entry_t) * hdr.count)
                           : 0;
  bool seen[MAX_SLOTS] = {0};
  for (uint32_t i = 0; ok && i < hdr.count; i++) {
    ok = entry_valid(&s_entries[i]) && !seen[s_entries[i].slot];
    if (ok)
      seen[s_entries[i].slot] = true;
  }
  if (!ok || crc != hdr.crc) {
    ESP_LOGW(TAG, "cached roster failed validation; starting empty");
    s_count = 0;
    return ESP_OK;
  }
  s_count = (int)hdr.count;
  apply_report_flags(s_entries, s_count);
  ESP_LOGI(TAG, "roster loaded: %d entries, %d reports", s_count, s_report_count);
  return ESP_OK;
}

uint32_t roster_version(void) {
  lock();
  uint32_t v = s_version;
  unlock();
  return v;
}

int roster_count(void) {
  lock();
  int n = s_count;
  unlock();
  return n;
}

bool roster_find_by_slot(uint16_t slot, roster_entry_t *out) {
  lock();
  bool found = false;
  for (int i = 0; i < s_count; i++) {
    if (s_entries[i].slot == slot) {
      *out = s_entries[i];
      found = true;
      break;
    }
  }
  unlock();
  return found;
}

int roster_active(roster_entry_t *out, int max) {
  lock();
  int n = 0;
  for (int i = 0; i < s_count && n < max; i++) {
    if (s_entries[i].status == ROSTER_ACTIVE)
      out[n++] = s_entries[i];
  }
  unlock();
  return n;
}

bool roster_replace(const roster_entry_t *entries, int count) {
  if (count < 0 || count > MAX_SLOTS)
    return false;
  roster_entry_t *cand =
      heap_caps_malloc(sizeof(roster_entry_t) * (count ? count : 1),
                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!cand)
    cand = malloc(sizeof(roster_entry_t) * (count ? count : 1));
  if (!cand)
    return false;
  memcpy(cand, entries, sizeof(roster_entry_t) * count);
  qsort(cand, count, sizeof(roster_entry_t), cmp_slot);
  bool seen[MAX_SLOTS] = {0};
  for (int i = 0; i < count; i++) {
    if (!entry_valid(&cand[i]) || seen[cand[i].slot]) {
      free(cand);
      return false;
    }
    seen[cand[i].slot] = true;
    cand[i].report_queued = 0;
  }

  lock();
  if (same_content(cand, count, s_entries, s_count)) {
    apply_report_flags(s_entries, s_count);
    unlock();
    free(cand);
    return true;
  }
  if (!save_roster_file(cand, count)) {
    unlock();
    free(cand);
    return false;
  }
  memcpy(s_entries, cand, sizeof(roster_entry_t) * count);
  s_count = count;
  apply_report_flags(s_entries, s_count);
  s_version++;
  unlock();
  free(cand);
  return true;
}

static int copy_pending(roster_entry_t *out, int max, uint8_t status,
                        bool admins_only) {
  lock();
  int n = 0;
  for (int i = 0; i < s_count && n < max; i++) {
    if (s_entries[i].status == status && !s_entries[i].report_queued &&
        (!admins_only || s_entries[i].is_admin))
      out[n++] = s_entries[i];
  }
  unlock();
  qsort(out, n, sizeof(roster_entry_t), cmp_slot);
  return n;
}

int roster_pending_enroll(roster_entry_t *out, int max, bool admins_only) {
  return copy_pending(out, max, ROSTER_PENDING_ENROLL, admins_only);
}

int roster_pending_deletes(roster_entry_t *out, int max) {
  return copy_pending(out, max, ROSTER_PENDING_DELETE, false);
}

bool roster_has_active_admin(void) {
  lock();
  bool found = false;
  for (int i = 0; i < s_count; i++) {
    if (s_entries[i].status == ROSTER_ACTIVE && s_entries[i].is_admin)
      found = true;
  }
  unlock();
  return found;
}

bool roster_has_pending_admin(void) {
  lock();
  bool found = false;
  for (int i = 0; i < s_count; i++) {
    if (s_entries[i].status == ROSTER_PENDING_ENROLL && s_entries[i].is_admin)
      found = true;
  }
  unlock();
  return found;
}

bool report_exists(uint16_t slot, const char *employee_id) {
  lock();
  bool found = find_report(slot, employee_id) >= 0;
  unlock();
  return found;
}

bool report_begin_enroll(uint16_t slot, const char *employee_id) {
  lock();
  if (find_report(slot, employee_id) >= 0) {
    mark_entry_queued(slot, employee_id);
    unlock();
    return true;
  }
  if (s_report_count >= MAX_REPORTS) {
    unlock();
    return false;
  }
  report_t *r = &s_reports[s_report_count++];
  memset(r, 0, sizeof(*r));
  r->slot = slot;
  r->action = REPORT_ENROLLED;
  r->ready = 0;
  strncpy(r->employee_id, employee_id, sizeof(r->employee_id) - 1);
  bool ok = save_reports_file();
  if (!ok)
    s_report_count--;
  else
    mark_entry_queued(slot, employee_id);
  unlock();
  return ok;
}

bool report_finish(uint16_t slot, uint8_t action, bool success) {
  lock();
  int idx = -1;
  for (int i = 0; i < s_report_count; i++) {
    if (s_reports[i].slot == slot && s_reports[i].action == action)
      idx = i;
  }
  if (idx < 0) {
    unlock();
    return false;
  }
  s_reports[idx].success = success ? 1 : 0;
  s_reports[idx].ready = 1;
  bool ok = save_reports_file();
  unlock();
  return ok;
}

bool report_add(uint16_t slot, const char *employee_id, uint8_t action, bool success) {
  lock();
  if (find_report(slot, employee_id) >= 0) {
    mark_entry_queued(slot, employee_id);
    unlock();
    return true;
  }
  if (s_report_count >= MAX_REPORTS) {
    unlock();
    return false;
  }
  report_t *r = &s_reports[s_report_count++];
  memset(r, 0, sizeof(*r));
  r->slot = slot;
  r->action = action;
  r->success = success ? 1 : 0;
  r->ready = 1;
  strncpy(r->employee_id, employee_id, sizeof(r->employee_id) - 1);
  bool ok = save_reports_file();
  if (!ok)
    s_report_count--;
  else
    mark_entry_queued(slot, employee_id);
  unlock();
  return ok;
}

int report_ready(report_t *out, int max) {
  lock();
  int n = 0;
  for (int i = 0; i < s_report_count && n < max; i++) {
    if (s_reports[i].ready)
      out[n++] = s_reports[i];
  }
  unlock();
  return n;
}

int report_awaiting(report_t *out, int max) {
  lock();
  int n = 0;
  for (int i = 0; i < s_report_count && n < max; i++) {
    if (!s_reports[i].ready)
      out[n++] = s_reports[i];
  }
  unlock();
  return n;
}

bool report_remove(uint16_t slot, const char *employee_id, uint8_t action) {
  lock();
  int idx = -1;
  for (int i = 0; i < s_report_count; i++) {
    if (s_reports[i].slot == slot && s_reports[i].action == action &&
        strcmp(s_reports[i].employee_id, employee_id) == 0)
      idx = i;
  }
  if (idx < 0) {
    unlock();
    return true;
  }
  report_t removed = s_reports[idx];
  memmove(&s_reports[idx], &s_reports[idx + 1],
          sizeof(report_t) * (s_report_count - idx - 1));
  s_report_count--;
  bool ok = save_reports_file();
  if (!ok) {
    // Restore in RAM; flash still holds the old file.
    s_report_count++;
    memmove(&s_reports[idx + 1], &s_reports[idx],
            sizeof(report_t) * (s_report_count - idx - 1));
    s_reports[idx] = removed;
  } else {
    for (int i = 0; i < s_count; i++) {
      if (s_entries[i].slot == slot &&
          strcmp(s_entries[i].employee_id, employee_id) == 0)
        s_entries[i].report_queued = 0;
    }
  }
  unlock();
  return ok;
}

bool roster_clear_files(void) {
  lock();
  remove(ROSTER_PATH);
  remove(ROSTER_TMP);
  remove(REPORTS_PATH);
  remove(REPORTS_TMP);
  s_count = 0;
  s_report_count = 0;
  s_version++;
  unlock();
  return true;
}
