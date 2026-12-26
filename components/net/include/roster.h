#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

enum {
  ROSTER_PENDING_ENROLL = 0,
  ROSTER_ACTIVE = 1,
  ROSTER_PENDING_DELETE = 2,
};

enum { REPORT_ENROLLED = 1, REPORT_DELETED = 2 };

typedef struct {
  uint16_t slot;
  uint8_t status;       // ROSTER_*
  uint8_t is_admin;
  uint8_t report_queued;
  uint8_t _pad;
  char employee_id[65];    // max 64 bytes + NUL
  char display_name[257];  // max 64 UTF-8 chars (< 256 bytes) + NUL
} roster_entry_t;

typedef struct {
  uint16_t slot;
  uint8_t action;    // REPORT_ENROLLED / REPORT_DELETED
  uint8_t success;
  uint8_t ready;     // 0 = enroll in progress (awaiting result), 1 = ready to send
  char employee_id[65];
} report_t;

esp_err_t roster_init(void); // after storage_init (LittleFS mounted)
uint32_t roster_version(void);
int roster_count(void);
bool roster_find_by_slot(uint16_t slot, roster_entry_t *out);
int roster_active(roster_entry_t *out, int max);
// Atomically persisted; RAM swaps only after the file is safely renamed.
// Identical content is a no-op (no version bump, no flash write).
bool roster_replace(const roster_entry_t *entries, int count);
// Copies pending rows without a queued report, sorted by slot.
int roster_pending_enroll(roster_entry_t *out, int max, bool admins_only);
int roster_pending_deletes(roster_entry_t *out, int max);
bool roster_has_active_admin(void);
bool roster_has_pending_admin(void);

// Enrollment reports (persisted before they are sent).
bool report_begin_enroll(uint16_t slot, const char *employee_id);
bool report_finish(uint16_t slot, uint8_t action, bool success);
bool report_add(uint16_t slot, const char *employee_id, uint8_t action, bool success);
bool report_exists(uint16_t slot, const char *employee_id);
int report_ready(report_t *out, int max);
int report_awaiting(report_t *out, int max);
bool report_remove(uint16_t slot, const char *employee_id, uint8_t action);
// Explicit console factory clear only; never called automatically.
bool roster_clear_files(void);

// Copies at most 64 UTF-8 characters (never splits a character) into dst[257].
void roster_copy_display_name(char dst[257], const char *src);
