#pragma once

typedef enum {
  APP_STATE_BOOT,
  APP_STATE_IDLE,
  APP_STATE_ENROLLMENT,
  APP_STATE_ATTENDANCE,
  APP_STATE_DEVICE_INFO,
  APP_STATE_SENSOR_RECOVERY,
} app_state_t;

typedef enum {
  APP_EVENT_READY,
  APP_EVENT_ENROLL_REQUEST,
  APP_EVENT_INFO_REQUEST,
  APP_EVENT_FINGER_MATCHED,
  APP_EVENT_SENSOR_ERROR,
  APP_EVENT_FINISHED,
} app_event_t;

app_state_t app_state_transition(app_state_t state, app_event_t event);
