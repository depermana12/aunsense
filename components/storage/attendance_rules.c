#include "attendance_rules.h"

attendance_rule_type_t attendance_rule_suggest(
    bool has_last, attendance_rule_type_t last_type, int64_t last_timestamp,
    int64_t now, int32_t last_local_day, int32_t current_local_day) {
  if (!has_last)
    return ATTENDANCE_RULE_IN;
  if (now >= last_timestamp && now - last_timestamp < 120)
    return ATTENDANCE_RULE_NONE;
  if (last_local_day != current_local_day)
    return ATTENDANCE_RULE_IN;
  return last_type == ATTENDANCE_RULE_IN ? ATTENDANCE_RULE_OUT
                                         : ATTENDANCE_RULE_IN;
}
