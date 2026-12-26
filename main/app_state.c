#include "app_state.h"

app_state_t app_state_transition(app_state_t state, app_event_t event) {
  switch (state) {
  case APP_STATE_BOOT:
    return event == APP_EVENT_READY ? APP_STATE_IDLE : APP_STATE_SENSOR_RECOVERY;
  case APP_STATE_SENSOR_RECOVERY:
    return event == APP_EVENT_READY ? APP_STATE_IDLE : APP_STATE_SENSOR_RECOVERY;
  case APP_STATE_IDLE:
    if (event == APP_EVENT_ENROLL_REQUEST)
      return APP_STATE_ENROLLMENT;
    if (event == APP_EVENT_INFO_REQUEST)
      return APP_STATE_DEVICE_INFO;
    if (event == APP_EVENT_FINGER_MATCHED)
      return APP_STATE_ATTENDANCE;
    if (event == APP_EVENT_SENSOR_ERROR)
      return APP_STATE_SENSOR_RECOVERY;
    return APP_STATE_IDLE;
  case APP_STATE_ENROLLMENT:
  case APP_STATE_ATTENDANCE:
  case APP_STATE_DEVICE_INFO:
    if (event == APP_EVENT_SENSOR_ERROR)
      return APP_STATE_SENSOR_RECOVERY;
    return event == APP_EVENT_FINISHED ? APP_STATE_IDLE : state;
  }
  return APP_STATE_SENSOR_RECOVERY;
}
