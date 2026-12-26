#include "ui.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"
#include "timekeeper.h"
#include <stdio.h>
#include <time.h>

#define BG 0x000000
#define SURFACE 0x141416
#define BORDER 0x26262A
#define TEXT 0xF5F5F4
#define MUTED 0x8E8E96
#define GREEN 0x3ECF8E

static lv_obj_t *clock_lbl, *date_lbl, *bar, *status_lbl, *unsynced_lbl;
static bool s_online, s_token_rejected;
static int s_unsynced;

static lv_obj_t *label(lv_obj_t *parent, const char *text,
                       const lv_font_t *font, uint32_t color, lv_align_t align,
                       int x, int y) {
  lv_obj_t *l = lv_label_create(parent);
  lv_label_set_text(l, text);
  lv_obj_set_style_text_font(l, font, 0);
  lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
  lv_obj_align(l, align, x, y);
  return l;
}

// Label with a fixed width; long text ellipsizes instead of overflowing.
static lv_obj_t *label_w(lv_obj_t *parent, const char *text,
                         const lv_font_t *font, uint32_t color,
                         lv_align_t align, int x, int y, int w) {
  lv_obj_t *l = label(parent, text, font, color, align, x, y);
  lv_obj_set_width(l, w);
  lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
  return l;
}

static void apply_status(void) {
  if (!status_lbl)
    return;
  const char *text = s_token_rejected ? "Token Ditolak"
                     : s_online       ? "Online"
                                      : "Offline";
  lv_label_set_text(status_lbl, text);
  lv_obj_set_style_text_color(
      status_lbl,
      lv_color_hex(s_token_rejected ? 0xF87171 : s_online ? GREEN : MUTED), 0);
}

static void apply_unsynced(void) {
  if (!unsynced_lbl)
    return;
  if (s_unsynced > 0)
    lv_label_set_text_fmt(unsynced_lbl, "Belum Terkirim: %d", s_unsynced);
  else
    lv_label_set_text(unsynced_lbl, "");
}

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h, uint32_t bg,
                     int radius) {
  lv_obj_t *o = lv_obj_create(parent);
  lv_obj_remove_style_all(o);
  lv_obj_set_pos(o, x, y);
  lv_obj_set_size(o, w, h);
  lv_obj_set_style_radius(o, radius, 0);
  lv_obj_set_style_bg_color(o, lv_color_hex(bg), 0);
  lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
  return o;
}

// lock LVGL, clear the screen, draw the header
static lv_obj_t *begin(void) {
  lvgl_port_lock(0);
  lv_obj_t *s = lv_screen_active();
  lv_obj_clean(s);
  clock_lbl = date_lbl = bar = unsynced_lbl = NULL;
  lv_obj_set_style_bg_color(s, lv_color_hex(BG), 0);
  lv_obj_set_scrollable(s, false);
  label(s, "Aunex", &lv_font_montserrat_14, TEXT, LV_ALIGN_TOP_LEFT, 20, 12);
  status_lbl = label_w(s, "Offline", &lv_font_montserrat_14, MUTED,
                       LV_ALIGN_TOP_RIGHT, -20, 12, 140);
  lv_obj_set_style_text_align(status_lbl, LV_TEXT_ALIGN_RIGHT, 0);
  apply_status();
  return s;
}

static void tick(lv_timer_t *timer) {
  if (!clock_lbl)
    return;
  static const char *day[] = {"Minggu", "Senin", "Selasa", "Rabu",
                              "Kamis",  "Jumat", "Sabtu"};
  static const char *month[] = {
      "Januari", "Februari", "Maret",     "April",   "Mei",      "Juni",
      "Juli",    "Agustus",  "September", "Oktober", "November", "Desember"};
  if (!timekeeper_is_valid()) {
    lv_label_set_text(clock_lbl, "--:--");
    lv_label_set_text(date_lbl, "Menunggu SNTP");
    return;
  }
  time_t now = time(NULL);
  struct tm t;
  localtime_r(&now, &t);
  lv_label_set_text_fmt(clock_lbl, "%02d:%02d", t.tm_hour, t.tm_min);
  lv_label_set_text_fmt(date_lbl, "%s, %d %s %d", day[t.tm_wday], t.tm_mday,
                        month[t.tm_mon], t.tm_year + 1900);
}

void ui_init(void) {
  lvgl_port_lock(0);
  lv_timer_create(tick, 1000, NULL);
  lvgl_port_unlock();
}

void ui_idle(void) {
  lv_obj_t *s = begin();
  clock_lbl =
      label(s, "", &lv_font_montserrat_48, TEXT, LV_ALIGN_TOP_MID, 0, 50);
  date_lbl =
      label(s, "", &lv_font_montserrat_14, MUTED, LV_ALIGN_TOP_MID, 0, 116);
  lv_obj_t *pill = box(s, 20, 172, 280, 48, SURFACE, 8);
  lv_obj_set_style_border_width(pill, 1, 0);
  lv_obj_set_style_border_color(pill, lv_color_hex(BORDER), 0);
  label(pill, "Tempelkan Jari Anda", &lv_font_montserrat_14, TEXT,
        LV_ALIGN_CENTER, 0, 0);
  unsynced_lbl = label(s, "", &lv_font_montserrat_14, MUTED, LV_ALIGN_BOTTOM_MID,
                       0, -10);
  apply_unsynced();
  tick(NULL);
  lvgl_port_unlock();
}

void ui_message(const char *title, const char *sub) {
  lv_obj_t *s = begin();
  label_w(s, title, &lv_font_montserrat_20, TEXT, LV_ALIGN_CENTER, 0, -8, 280);
  label_w(s, sub, &lv_font_montserrat_14, MUTED, LV_ALIGN_CENTER, 0, 24, 280);
  lvgl_port_unlock();
}

static void choice(lv_obj_t *s, int x, const char *text, bool active) {
  lv_obj_t *b = box(s, x, 142, 136, 60, active ? TEXT : SURFACE, 8);
  label(b, text, &lv_font_montserrat_20, active ? BG : TEXT, LV_ALIGN_CENTER, 0,
        0);
}

void ui_confirm(const char *name, const char *hm, bool suggest_in) {
  lv_obj_t *s = begin();
  lv_obj_t *n = label_w(s, name, &lv_font_montserrat_20, TEXT, LV_ALIGN_TOP_LEFT,
                        20, 48, 280);
  lv_obj_set_style_text_align(n, LV_TEXT_ALIGN_LEFT, 0);
  label(s, hm, &lv_font_montserrat_48, TEXT, LV_ALIGN_TOP_LEFT, 20, 78);
  choice(s, 20, "Masuk", suggest_in);
  choice(s, 164, "Pulang", !suggest_in);
  bar = lv_bar_create(s);
  lv_obj_set_pos(bar, 20, 218);
  lv_obj_set_size(bar, 280, 3);
  lv_obj_set_style_bg_color(bar, lv_color_hex(BORDER), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_bg_color(bar, lv_color_hex(GREEN), LV_PART_INDICATOR);
  lv_bar_set_value(bar, 100, LV_ANIM_OFF);
  lvgl_port_unlock();
}

void ui_progress(int percent) {
  lvgl_port_lock(0);
  if (bar)
    lv_bar_set_value(bar, percent, LV_ANIM_OFF);
  lvgl_port_unlock();
}

void ui_result(ui_tone_t tone, const char *title, const char *big,
               const char *sub) {
  const uint32_t color = tone == UI_OK     ? GREEN
                         : tone == UI_WARN ? 0xFBBF24
                                           : 0xF87171;
  lv_obj_t *s = begin();
  lv_obj_t *ring = box(s, 130, 40, 60, 60, BG, LV_RADIUS_CIRCLE);
  lv_obj_set_style_border_width(ring, 2, 0);
  lv_obj_set_style_border_color(ring, lv_color_hex(color), 0);
  label(ring,
        tone == UI_OK     ? LV_SYMBOL_OK
        : tone == UI_WARN ? "!"
                          : LV_SYMBOL_CLOSE,
        &lv_font_montserrat_20, color, LV_ALIGN_CENTER, 0, 0);
  label_w(s, title, &lv_font_montserrat_20, TEXT, LV_ALIGN_TOP_MID, 0, 112, 280);
  label(s, big, &lv_font_montserrat_48, color, LV_ALIGN_TOP_MID, 0, 142);
  label_w(s, sub, &lv_font_montserrat_14, MUTED, LV_ALIGN_TOP_MID, 0, 208, 280);
  lvgl_port_unlock();
}

void ui_menu(const char *name, const char *employee_id, int slot, int index,
             int total) {
  lv_obj_t *s = begin();
  label_w(s, "Enroll Sidik Jari", &lv_font_montserrat_14, MUTED, LV_ALIGN_TOP_MID,
          0, 44, 280);
  label_w(s, name, &lv_font_montserrat_20, TEXT, LV_ALIGN_TOP_MID, 0, 68, 280);
  label_w(s, employee_id, &lv_font_montserrat_14, MUTED, LV_ALIGN_TOP_MID, 0, 102,
          280);
  char slotline[40];
  snprintf(slotline, sizeof(slotline), "Slot %d - %d/%d", slot, index, total);
  label_w(s, slotline, &lv_font_montserrat_14, TEXT, LV_ALIGN_TOP_MID, 0, 126, 280);
  label_w(s, "Masuk: Berikutnya", &lv_font_montserrat_14, TEXT, LV_ALIGN_TOP_MID, 0,
          156, 280);
  label_w(s, "Tahan Masuk: Pilih", &lv_font_montserrat_14, TEXT, LV_ALIGN_TOP_MID, 0,
          180, 280);
  label_w(s, "Pulang: Kembali", &lv_font_montserrat_14, MUTED, LV_ALIGN_TOP_MID, 0,
          204, 280);
  lvgl_port_unlock();
}

void ui_set_status(bool online, bool token_rejected, int unsynced) {
  s_online = online;
  s_token_rejected = token_rejected;
  if (unsynced >= 0)
    s_unsynced = unsynced;
  lvgl_port_lock(0);
  apply_status();
  apply_unsynced();
  lvgl_port_unlock();
}