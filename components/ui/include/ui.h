#pragma once
#include <stdbool.h>

typedef enum { UI_OK, UI_WARN, UI_ERROR } ui_tone_t;

void ui_init(void);
void ui_idle(void);
void ui_message(const char *title, const char *sub);
void ui_confirm(const char *name, const char *hm, bool suggest_in);
void ui_progress(int percent);
void ui_result(ui_tone_t tone, const char *title, const char *big,
               const char *sub);