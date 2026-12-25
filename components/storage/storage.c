#include "storage.h"
#include "esp_littlefs.h"
#include "esp_random.h"
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>

#define FILE_PATH "/data/events.bin"

esp_err_t storage_init(void) {
  const esp_vfs_littlefs_conf_t cfg = {
      .base_path = "/data",
      .partition_label = "storage",
      .format_if_mount_failed = true,
  };
  return esp_vfs_littlefs_register(&cfg);
}

bool storage_add(uint16_t slot, ev_type_t type) {
  const event_t ev = {
      .ts = time(NULL), .id = esp_random(), .slot = slot, .type = type};
  FILE *f = fopen(FILE_PATH, "ab");
  if (!f)
    return false;
  bool ok = fwrite(&ev, sizeof(ev), 1, f) == 1;
  return (fclose(f) == 0) && ok;
}

ev_type_t storage_suggest(uint16_t slot, time_t now) {
  FILE *f = fopen(FILE_PATH, "rb");
  if (!f)
    return EV_IN;
  event_t ev, last = {0};
  while (fread(&ev, sizeof(ev), 1, f) == 1) {
    if (ev.slot == slot)
      last = ev;
  }
  fclose(f);
  if (!last.type)
    return EV_IN;

  time_t then = last.ts;
  if (now >= then && now - then < 120)
    return EV_NONE;

  struct tm a, b;
  localtime_r(&then, &a);
  localtime_r(&now, &b);
  if (a.tm_year != b.tm_year || a.tm_yday != b.tm_yday)
    return EV_IN;
  return last.type == EV_IN ? EV_OUT : EV_IN;
}

int storage_total(void) {
  struct stat st;
  return stat(FILE_PATH, &st) == 0 ? st.st_size / sizeof(event_t) : 0;
}