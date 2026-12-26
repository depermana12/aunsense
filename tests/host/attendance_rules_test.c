#include "attendance_rules.h"
#include <assert.h>

int main(void) {
  assert(attendance_rule_suggest(false, ATTENDANCE_RULE_NONE, 0, 1000, 0, 0) ==
         ATTENDANCE_RULE_IN);
  assert(attendance_rule_suggest(true, ATTENDANCE_RULE_IN, 1000, 1119, 4, 4) ==
         ATTENDANCE_RULE_NONE);
  assert(attendance_rule_suggest(true, ATTENDANCE_RULE_IN, 1000, 1120, 4, 4) ==
         ATTENDANCE_RULE_OUT);
  assert(attendance_rule_suggest(true, ATTENDANCE_RULE_OUT, 1000, 1120, 4, 4) ==
         ATTENDANCE_RULE_IN);
  assert(attendance_rule_suggest(true, ATTENDANCE_RULE_OUT, 1100, 1000, 4, 4) ==
         ATTENDANCE_RULE_IN);
  assert(attendance_rule_suggest(true, ATTENDANCE_RULE_OUT, 1000, 1001, 4, 5) ==
         ATTENDANCE_RULE_NONE);
  assert(attendance_rule_suggest(true, ATTENDANCE_RULE_OUT, 1000, 1120, 4, 5) ==
         ATTENDANCE_RULE_IN);
  return 0;
}
