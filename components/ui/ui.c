#include "ui.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"
#include "timekeeper.h"
#include "fonts/fingerprint_assets.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

#define C_BG 0x000000
#define C_BORDER 0x262B33
#define C_TEXT 0xF8FAFC
#define C_MUTED 0x9AA4B2
#define C_BLUE 0x5B9BFF
#define C_GREEN 0x34D399
#define C_AMBER 0xFBBF24
#define C_RED 0xF87171

static lv_obj_t *clock_lbl, *date_lbl, *status_lbl;
static bool s_online, s_token_rejected;
static int s_unsynced;
static unsigned s_enroll_captures;
static char s_enroll_name[96];

static lv_obj_t *label(lv_obj_t *parent, const char *text,
                       const lv_font_t *font, uint32_t color,
                       lv_align_t align, int x, int y) {
  lv_obj_t *l = lv_label_create(parent);
  lv_label_set_text(l, text ? text : "");
  lv_obj_set_style_text_font(l, font, 0);
  lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
  lv_obj_align(l, align, x, y);
  return l;
}

static lv_obj_t *label_w(lv_obj_t *parent, const char *text,
                         const lv_font_t *font, uint32_t color,
                         lv_align_t align, int x, int y, int w) {
  lv_obj_t *l = lv_label_create(parent);
  lv_label_set_text(l, text ? text : "");
  lv_obj_set_style_text_font(l, font, 0);
  lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
  lv_obj_set_width(l, w);
  lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_align(l, align, x, y);
  return l;
}

static void apply_status(void) {
  if (!status_lbl)
    return;
  if (s_token_rejected) {
    lv_label_set_text(status_lbl, "Token Ditolak");
    lv_obj_set_style_text_color(status_lbl, lv_color_hex(C_RED), 0);
  } else if (s_online) {
    lv_label_set_text(status_lbl, "Online");
    lv_obj_set_style_text_color(status_lbl, lv_color_hex(C_GREEN), 0);
  } else {
    if (s_unsynced > 0)
      lv_label_set_text_fmt(status_lbl, "Offline - %d", s_unsynced);
    else
      lv_label_set_text(status_lbl, "Offline");
    lv_obj_set_style_text_color(status_lbl, lv_color_hex(C_MUTED), 0);
  }
}

static lv_obj_t *begin(void) {
  lvgl_port_lock(0);
  lv_anim_delete(NULL, NULL);
  lv_obj_t *s = lv_screen_active();
  lv_obj_clean(s);
  clock_lbl = date_lbl = status_lbl = NULL;
  lv_obj_set_style_bg_color(s, lv_color_hex(C_BG), 0);
  lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
  lv_obj_set_scrollable(s, false);
  label(s, "Aunex Sense", &lv_font_montserrat_14, C_TEXT,
        LV_ALIGN_TOP_LEFT, 16, 11);
  status_lbl = label_w(s, "Offline", &lv_font_montserrat_14, C_MUTED,
                       LV_ALIGN_TOP_RIGHT, -16, 12, 144);
  lv_obj_set_style_text_align(status_lbl, LV_TEXT_ALIGN_RIGHT, 0);
  apply_status();
  lv_obj_t *rule = lv_obj_create(s);
  lv_obj_remove_style_all(rule);
  lv_obj_set_pos(rule, 0, 40);
  lv_obj_set_size(rule, 320, 1);
  lv_obj_set_style_bg_color(rule, lv_color_hex(C_BORDER), 0);
  lv_obj_set_style_bg_opa(rule, LV_OPA_COVER, 0);
  return s;
}

static void tick(lv_timer_t *timer) {
  (void)timer;
  if (!clock_lbl || !date_lbl)
    return;
  static const char *day[] = {"Minggu", "Senin", "Selasa", "Rabu",
                              "Kamis", "Jumat", "Sabtu"};
  static const char *month[] = {
      "Januari", "Februari", "Maret", "April", "Mei", "Juni",
      "Juli", "Agustus", "September", "Oktober", "November", "Desember"};
  if (!timekeeper_is_valid()) {
    lv_label_set_text(clock_lbl, "00:00");
    lv_label_set_text(date_lbl, "Waktu Belum Sinkron");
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
  clock_lbl = label(s, "", &lv_font_montserrat_48, C_TEXT,
                    LV_ALIGN_TOP_MID, 0, 70);
  date_lbl = label(s, "", &lv_font_montserrat_14, C_MUTED,
                   LV_ALIGN_TOP_MID, 0, 188);
  tick(NULL);
  lvgl_port_unlock();
}

void ui_device_info(const char *version) {
  lv_obj_t *s = begin();
  label_w(s, "Info Perangkat", &lv_font_montserrat_20, C_TEXT,
          LV_ALIGN_TOP_MID, 0, 67, 288);
  label_w(s, "Aunex Sense", &lv_font_montserrat_14, C_MUTED,
          LV_ALIGN_TOP_MID, 0, 111, 288);
  char version_text[64];
  snprintf(version_text, sizeof(version_text), "Firmware %s",
           version && version[0] ? version : "unknown");
  label_w(s, version_text, &lv_font_montserrat_14, C_BLUE,
          LV_ALIGN_TOP_MID, 0, 139, 288);
  label_w(s, "Kembali ke standby...", &lv_font_montserrat_14, C_MUTED,
          LV_ALIGN_TOP_MID, 0, 187, 288);
  lvgl_port_unlock();
}

static void finger_icon(lv_obj_t *parent, int x, int y, int size,
                        uint32_t color, uint32_t inactive_color,
                        unsigned layer_count) {
  static const lv_img_dsc_t *const ridge[] = {
      &aunex_ridge_0, &aunex_ridge_1, &aunex_ridge_2, &aunex_ridge_3,
      &aunex_ridge_4, &aunex_ridge_5, &aunex_ridge_6, &aunex_ridge_7};
  for (unsigned i = 0; i < 8; i++) {
    lv_obj_t *img = lv_image_create(parent);
    lv_image_set_src(img, ridge[i]);
    lv_obj_set_style_image_recolor(
        img, lv_color_hex(i < layer_count ? color : inactive_color), 0);
    lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, 0);
    if (size != 96)
      lv_image_set_scale(img, size * 256 / 96);
    int inset = (96 - size) / 2;
    lv_obj_set_pos(img, x - inset, y - inset);
  }
}

static lv_obj_t *circle(lv_obj_t *parent, int x, int y, int size,
                        uint32_t color, int width) {
  lv_obj_t *o = lv_obj_create(parent);
  lv_obj_remove_style_all(o);
  lv_obj_set_pos(o, x, y);
  lv_obj_set_size(o, size, size);
  lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(o, width, 0);
  lv_obj_set_style_border_color(o, lv_color_hex(color), 0);
  return o;
}

static void scan_spin(void *obj, int32_t value) {
  lv_arc_set_rotation(obj, value);
}

void ui_scanning(void) {
  lv_obj_t *s = begin();
  lv_obj_t *arc = lv_arc_create(s);
  lv_obj_set_pos(arc, 108, 62);
  lv_obj_set_size(arc, 104, 104);
  lv_arc_set_bg_angles(arc, 0, 360);
  lv_arc_set_angles(arc, 0, 82);
  lv_arc_set_rotation(arc, 270);
  lv_arc_set_value(arc, 100);
  lv_obj_set_style_arc_color(arc, lv_color_hex(C_BORDER), LV_PART_MAIN);
  lv_obj_set_style_arc_width(arc, 3, LV_PART_MAIN);
  lv_obj_set_style_arc_opa(arc, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_arc_color(arc, lv_color_hex(C_BLUE), LV_PART_INDICATOR);
  lv_obj_set_style_arc_width(arc, 5, LV_PART_INDICATOR);
  lv_obj_set_style_opa(arc, LV_OPA_TRANSP, LV_PART_KNOB);
  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, arc);
  lv_anim_set_values(&a, 270, 630);
  lv_anim_set_duration(&a, 900);
  lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
  lv_anim_set_exec_cb(&a, scan_spin);
  lv_anim_start(&a);
  finger_icon(s, 128, 82, 64, C_BLUE, C_BLUE, 8);
  label(s, "Memindai", &lv_font_montserrat_20, C_TEXT, LV_ALIGN_TOP_MID, 0, 186);
  lvgl_port_unlock();
}

void ui_message(const char *title, const char *sub) {
  lv_obj_t *s = begin();
  label_w(s, title, &lv_font_montserrat_20, C_TEXT, LV_ALIGN_CENTER, 0, -10, 288);
  if (sub && sub[0])
    label_w(s, sub, &lv_font_montserrat_14, C_MUTED, LV_ALIGN_CENTER, 0, 22, 288);
  lvgl_port_unlock();
}

static void choice(lv_obj_t *s, int x, const char *text, bool active) {
  lv_obj_t *b = lv_obj_create(s);
  lv_obj_remove_style_all(b);
  lv_obj_set_pos(b, x, 146);
  lv_obj_set_size(b, 140, 72);
  lv_obj_set_style_radius(b, 8, 0);
  lv_obj_set_style_bg_color(b, lv_color_hex(active ? C_BLUE : C_BG), 0);
  lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(b, 1, 0);
  lv_obj_set_style_border_color(b, lv_color_hex(active ? C_BLUE : C_BORDER), 0);
  label(b, text, &lv_font_montserrat_14, active ? C_BG : C_TEXT,
        LV_ALIGN_CENTER, 0, 0);
}

void ui_confirm(const char *name, const char *employee_id, bool suggest_in) {
  lv_obj_t *s = begin();
  label_w(s, name, &lv_font_montserrat_20, C_TEXT, LV_ALIGN_TOP_MID, 0, 62, 288);
  label_w(s, employee_id, &lv_font_montserrat_14, C_MUTED, LV_ALIGN_TOP_MID, 0,
          104, 288);
  choice(s, 16, "Masuk", suggest_in);
  choice(s, 164, "Pulang", !suggest_in);
  lvgl_port_unlock();
}

void ui_progress(int percent) { (void)percent; }

static void shake_reset(lv_anim_t *anim);

void ui_result(ui_tone_t tone, const char *title, const char *big,
               const char *sub) {
  lv_obj_t *s = begin();
  uint32_t color = tone == UI_WARN ? C_AMBER : tone == UI_ERROR ? C_RED : C_GREEN;
  const bool unknown_finger = tone == UI_ERROR && title &&
                              strcmp(title, "Jari Tidak Dikenali") == 0;
  lv_obj_t *surface = s;
  int ring_x = 120;
  int ring_y = 68;
  if (unknown_finger) {
    surface = lv_obj_create(s);
    lv_obj_remove_style_all(surface);
    lv_obj_set_pos(surface, 0, 41);
    lv_obj_set_size(surface, 320, 199);
    ring_y = 27;
  }
  if (tone == UI_OK) {
    lv_obj_t *badge = circle(s, 120, 68, 80, color, 3);
    label(badge, LV_SYMBOL_OK, &lv_font_montserrat_20, color, LV_ALIGN_CENTER,
          0, 0);
  } else {
    lv_obj_t *badge = circle(surface, ring_x, ring_y, 80, color, 3);
    label(badge, tone == UI_WARN ? "!" : LV_SYMBOL_CLOSE,
          &lv_font_montserrat_20, color, LV_ALIGN_CENTER, 0, -1);
    if (unknown_finger) {
      lv_anim_t shake;
      lv_anim_init(&shake);
      lv_anim_set_var(&shake, surface);
      lv_anim_set_values(&shake, 7, -7);
      lv_anim_set_duration(&shake, 90);
      lv_anim_set_playback_duration(&shake, 90);
      lv_anim_set_repeat_count(&shake, 1);
      lv_anim_set_completed_cb(&shake, shake_reset);
      lv_anim_set_exec_cb(&shake, (lv_anim_exec_xcb_t)lv_obj_set_x);
      lv_anim_start(&shake);
    }
  }
  if (unknown_finger)
    label_w(surface, "Gagal Scan", &lv_font_montserrat_20, C_TEXT,
            LV_ALIGN_TOP_LEFT, 16, 125, 288);
  else
    label_w(s, title, &lv_font_montserrat_20, C_TEXT, LV_ALIGN_TOP_MID, 0, 166,
            288);
  if (!unknown_finger && tone != UI_WARN && sub && sub[0])
    label_w(s, sub, &lv_font_montserrat_14, C_MUTED, LV_ALIGN_TOP_MID, 0, 207, 288);
  (void)big;
  lvgl_port_unlock();
}

static void fade_exec(void *obj, int32_t value) {
  lv_obj_set_style_opa(obj, (lv_opa_t)value, 0);
}

static void shake_reset(lv_anim_t *anim) { lv_obj_set_x(anim->var, 0); }

void ui_punch_result(bool is_in, const char *name, const char *employee_id,
                     const char *hm) {
  lv_obj_t *s = begin();
  uint32_t color = is_in ? C_GREEN : C_BLUE;
  lv_obj_t *avatar = lv_obj_create(s);
  lv_obj_remove_style_all(avatar);
  lv_obj_set_pos(avatar, 24, 66);
  lv_obj_set_size(avatar, 46, 46);
  lv_obj_set_style_radius(avatar, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(avatar, lv_color_hex(C_BG), 0);
  lv_obj_set_style_bg_opa(avatar, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(avatar, 1, 0);
  lv_obj_set_style_border_color(avatar, lv_color_hex(C_BORDER), 0);
  char initials[3] = "?";
  if (name && name[0]) {
    initials[0] = name[0];
    initials[1] = '\0';
    for (const char *p = name; *p; p++)
      if (*p == ' ' && p[1]) {
        initials[1] = p[1];
        initials[2] = '\0';
        break;
      }
  }
  label(avatar, initials, &lv_font_montserrat_14, color, LV_ALIGN_CENTER, 0, 0);
  label_w(s, name, &lv_font_montserrat_20, C_TEXT, LV_ALIGN_TOP_LEFT, 82, 70, 222);
  label_w(s, employee_id, &lv_font_montserrat_14, C_MUTED, LV_ALIGN_TOP_LEFT,
          82, 104, 222);
  label_w(s, is_in ? "Masuk" : "Pulang", &lv_font_montserrat_14, color,
          LV_ALIGN_TOP_MID, 0, 138, 288);
  label_w(s, hm, &lv_font_montserrat_48, color, LV_ALIGN_TOP_MID, 0, 160, 288);

  lv_obj_t *overlay = lv_obj_create(s);
  lv_obj_remove_style_all(overlay);
  lv_obj_set_pos(overlay, 0, 41);
  lv_obj_set_size(overlay, 320, 199);
  lv_obj_set_style_bg_color(overlay, lv_color_hex(C_BG), 0);
  lv_obj_set_style_bg_opa(overlay, LV_OPA_COVER, 0);
  lv_obj_set_style_opa(overlay, LV_OPA_COVER, 0);
  lv_obj_t *draw = lv_arc_create(overlay);
  lv_obj_set_pos(draw, 112, 28);
  lv_obj_set_size(draw, 96, 96);
  lv_arc_set_bg_angles(draw, 0, 360);
  lv_arc_set_rotation(draw, 270);
  lv_arc_set_range(draw, 0, 100);
  lv_arc_set_value(draw, 0);
  lv_obj_set_style_arc_opa(draw, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_arc_color(draw, lv_color_hex(color), LV_PART_INDICATOR);
  lv_obj_set_style_arc_width(draw, 5, LV_PART_INDICATOR);
  lv_obj_set_style_opa(draw, LV_OPA_TRANSP, LV_PART_KNOB);
  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, draw);
  lv_anim_set_values(&a, 0, 100);
  lv_anim_set_duration(&a, 700);
  lv_anim_set_exec_cb(&a, (lv_anim_exec_xcb_t)lv_arc_set_value);
  lv_anim_start(&a);
  label(overlay, LV_SYMBOL_OK, &lv_font_montserrat_20, color, LV_ALIGN_TOP_MID,
        0, 61);
  label_w(overlay, is_in ? "Berhasil Masuk" : "Berhasil Pulang",
          &lv_font_montserrat_20, C_TEXT, LV_ALIGN_TOP_MID, 0, 146, 288);
  lv_anim_init(&a);
  lv_anim_set_var(&a, overlay);
  lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
  lv_anim_set_delay(&a, 700);
  lv_anim_set_duration(&a, 200);
  lv_anim_set_exec_cb(&a, fade_exec);
  lv_anim_start(&a);
  lvgl_port_unlock();
}

void ui_menu(const char *name, const char *employee_id, int slot, int index,
             int total) {
  lv_obj_t *s = begin();
  label_w(s, "Enroll", &lv_font_montserrat_20, C_TEXT, LV_ALIGN_TOP_MID, 0, 49,
          288);
  label_w(s, name, &lv_font_montserrat_14, C_TEXT, LV_ALIGN_TOP_MID, 0, 86, 288);
  label_w(s, employee_id, &lv_font_montserrat_14, C_MUTED, LV_ALIGN_TOP_MID, 0,
          111, 288);
  char slotline[48];
  snprintf(slotline, sizeof(slotline), "Slot %d - %d/%d", slot, index, total);
  label_w(s, slotline, &lv_font_montserrat_14, C_MUTED, LV_ALIGN_TOP_MID, 0, 137,
          288);
  label_w(s, "Masuk: Berikutnya", &lv_font_montserrat_14, C_TEXT,
          LV_ALIGN_TOP_MID, 0, 169, 288);
  label_w(s, "Tahan Masuk: Pilih", &lv_font_montserrat_14, C_TEXT,
          LV_ALIGN_TOP_MID, 0, 191, 288);
  label_w(s, "Pulang: Kembali", &lv_font_montserrat_14, C_MUTED,
          LV_ALIGN_TOP_MID, 0, 213, 288);
  lvgl_port_unlock();
}

static void enroll_screen(const char *name, const char *prompt,
                          unsigned captured, bool done) {
  lv_obj_t *s = begin();
  label_w(s, name, &lv_font_montserrat_14, C_TEXT, LV_ALIGN_TOP_LEFT, 16, 47,
          288);
  uint32_t active = done ? C_GREEN : C_BLUE;
  unsigned active_count = done ? 8 : captured == 1 ? 4 : captured >= 2 ? 8 : 0;
  finger_icon(s, 112, 76, 96, active, C_BORDER, active_count);
  label_w(s, prompt, &lv_font_montserrat_20, C_TEXT, LV_ALIGN_TOP_MID, 0, 190,
          288);
  lvgl_port_unlock();
}

void ui_enroll_prompt(const char *name, const char *prompt) {
  if (name && name[0])
    snprintf(s_enroll_name, sizeof(s_enroll_name), "%s", name);
  if (prompt && strcmp(prompt, "Tempelkan Jari") == 0)
    s_enroll_captures = 0;
  enroll_screen(s_enroll_name, prompt, s_enroll_captures, false);
}

void ui_enroll_capture(unsigned capture) {
  s_enroll_captures = capture;
  enroll_screen(s_enroll_name, "Lepaskan Jari", capture, false);
}

void ui_enroll_done(void) {
  s_enroll_captures = 2;
  enroll_screen(s_enroll_name, "Sidik Jari Terdaftar", 2, true);
}

void ui_set_status(bool online, bool token_rejected, int unsynced) {
  s_online = online;
  s_token_rejected = token_rejected;
  if (unsynced >= 0)
    s_unsynced = unsynced;
  lvgl_port_lock(0);
  apply_status();
  lvgl_port_unlock();
}
