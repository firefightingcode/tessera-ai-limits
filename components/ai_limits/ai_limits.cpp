#include "ai_limits.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace esphome::ai_limits {

using tessera::Font;
using tessera::Tone;
namespace ui = tessera::ui;

static constexpr int ROWS = 6;
static const char *const ROW_ID[ROWS] = {"row1", "row2", "row3", "row4", "row5", "row6"};

// One chosen entity as the app last sent it.
struct Row {
  bool valid = false;      // a number came
  bool percent = false;    // its unit is %: a bar
  float value = 0;
  uint32_t resets_at = 0;  // when the limit starts again, seconds since 1970; 0 for none
  char text[24] = {};      // the value as shown: "73%", "$12.40"
  char name[52] = {};
};

// The value in the words of its unit: a percentage whole, money and other values with up to two decimals.
static void value_text(char *out, size_t size, float v, const char *unit) {
  if (strcmp(unit, "%") == 0) {
    snprintf(out, size, "%.0f%%", v);
    return;
  }
  const char *fmt = std::fabs(v) < 100 ? "%.2f" : "%.0f";
  char number[16];
  snprintf(number, sizeof(number), fmt, v);
  if (strcmp(unit, "$") == 0 || strcmp(unit, "USD") == 0)
    snprintf(out, size, "%s$%s", v < 0 ? "-" : "", number + (v < 0 ? 1 : 0));
  else if (strcmp(unit, "EUR") == 0)
    snprintf(out, size, "%s €", number);
  else if (*unit)
    snprintf(out, size, "%s %s", number, unit);
  else
    snprintf(out, size, "%s", number);
}

class LimitsTile : public tessera::Tile {
 public:
  explicit LimitsTile(const tessera::Plugin *plugin) : plugin_(plugin) {}

  void create(const tessera::TileContext &c) override {
    width_ = c.width;
    height_ = c.height;
    warn_ = c.options["warn"] | 75.0f;
    alert_ = c.options["alert"] | 90.0f;
    if (alert_ < warn_) alert_ = warn_;
    for (int i = 0; i < ROWS; ++i) {
      const char *id = c.options[ROW_ID[i]] | "";
      if (*id) chosen_[count_++] = static_cast<int8_t>(i);
    }

    gap_ = ui::px(6);
    bar_h_ = std::max(4, ui::px(8));
    const int top_h = ui::line_height(Font::TITLE), low_h = ui::line_height(Font::BODY);
    row_h_ = top_h + ui::px(2) + low_h;
    const int fits = (height_ + gap_) / (row_h_ + gap_);

    if (count_ == 0) {
      hint_ = ui::text(c.parent, Font::BODY, theme::MUTED);
      lv_obj_set_width(hint_, width_);
      lv_obj_set_style_text_align(hint_, LV_TEXT_ALIGN_CENTER, 0);
      ui::set_text(hint_, plugin_->text("choose"));
      lv_obj_align(hint_, LV_ALIGN_CENTER, 0, 0);
      return;
    }

    // One large value when the tile has room for a single row, or is a single cell: the limit closest to its end.
    hero_ = fits < 2 || (c.columns == 1 && c.rows == 1);
    if (hero_) {
      make_hero(c.parent);
      return;
    }

    // A list: as many rows as fit, spread over the height with at most twice the gap between them.
    shown_ = std::min<int>(count_, fits);
    const int spare = height_ - shown_ * row_h_;
    const int step_gap = shown_ > 1 ? std::min(spare / (shown_ - 1), gap_ * 2) : 0;
    const int block = shown_ * row_h_ + (shown_ - 1) * step_gap;
    int y = std::max(0, (height_ - block) / 2);
    for (int k = 0; k < shown_; ++k) {
      Slot &s = slot_[k];
      s.y = y;
      s.name = ui::label(c.parent, Font::BODY, theme::MUTED);
      s.value = ui::label(c.parent, Font::TITLE, theme::INK);
      s.track = ui::block(c.parent, theme::TRACK);
      s.fill = ui::block(s.track, theme::TRACK);
      s.reset = ui::label(c.parent, Font::BODY, theme::SUBTLE);
      lv_obj_set_style_radius(s.track, bar_h_ / 2, 0);
      lv_obj_set_style_radius(s.fill, bar_h_ / 2, 0);
      lv_obj_set_style_text_align(s.value, LV_TEXT_ALIGN_RIGHT, 0);
      lv_obj_set_style_text_align(s.reset, LV_TEXT_ALIGN_RIGHT, 0);
      // The name stands on the value's baseline.
      const lv_font_t *ft = ui::font(Font::TITLE), *fb = ui::font(Font::BODY);
      const int drop = ft && fb ? std::max(0, (ft->line_height - ft->base_line) - (fb->line_height - fb->base_line)) : 0;
      s.name_y = y + drop;
      s.low_y = y + top_h + ui::px(2);
      y += row_h_ + step_gap;
    }
  }

  void on_state(JsonObjectConst data) override {
    JsonObjectConst entities = data["entities"];
    for (int k = 0; k < count_; ++k) {
      Row &r = row_[k];
      r = Row{};
      JsonObjectConst e = entities[ROW_ID[chosen_[k]]];
      snprintf(r.name, sizeof(r.name), "%s", e["name"] | "");
      const char *state = e["state"] | "";
      char *end = nullptr;
      const float v = strtof(state, &end);
      const char *unit = e["attributes"]["unit_of_measurement"] | "";
      const double at = e["attributes"]["resets_at"] | 0.0;  // a moment comes as seconds since 1970
      r.resets_at = at > 0 ? static_cast<uint32_t>(at) : 0;
      if (!*state || end == state || !std::isfinite(v)) {
        snprintf(r.text, sizeof(r.text), "%s", plugin_->text("none").c_str());
        continue;
      }
      r.valid = true;
      r.value = v;
      r.percent = strcmp(unit, "%") == 0;
      value_text(r.text, sizeof(r.text), v, unit);
    }
    // The hero shows the percentage closest to its end, else the first value there is.
    hero_row_ = 0;
    float most = -1;
    for (int k = 0; k < count_; ++k)
      if (row_[k].valid && row_[k].percent && row_[k].value > most) most = row_[k].value, hero_row_ = k;
    if (most < 0)
      for (int k = 0; k < count_; ++k)
        if (row_[k].valid) { hero_row_ = k; break; }
  }

  void on_tick(uint32_t epoch) override {
    if (count_ == 0) return;
    if (hero_) {
      paint_hero(epoch);
      return;
    }
    for (int k = 0; k < shown_; ++k) paint_row(slot_[k], row_[k], epoch);
  }

  void on_theme() override {
    if (hint_) ui::set_color(hint_, theme::MUTED);
    for (int k = 0; k < shown_; ++k) {
      ui::set_color(slot_[k].name, theme::MUTED);
      ui::set_color(slot_[k].reset, theme::SUBTLE);
    }
    if (hero_) {
      ui::set_color(h_.name, theme::MUTED);
      ui::set_color(h_.reset, theme::SUBTLE);
    }
    on_tick(tessera::epoch());  // the tones again, in the new look
  }

 private:
  struct Slot {
    lv_obj_t *name{}, *value{}, *track{}, *fill{}, *reset{};
    int y = 0, name_y = 0, low_y = 0;
  };

  Tone tone_of(const Row &r) const {
    if (!r.valid || !r.percent) return Tone::NORMAL;
    return r.value >= alert_ ? Tone::ALERT : r.value >= warn_ ? Tone::BUSY : Tone::GOOD;
  }

  // When the limit starts again, in the screen's words: "in 2 h 13 min", or the day and time when it is a day away.
  std::string reset_text(const Row &r, uint32_t epoch) const {
    if (!r.resets_at || !epoch) return "";
    if (r.resets_at <= epoch) return plugin_->text("reset_now");
    const uint32_t left = r.resets_at - epoch;
    const uint32_t minutes = (left + 59) / 60;
    if (minutes < 60) return tessera::fill(plugin_->text("in_m").c_str(), "m", std::to_string(minutes));
    if (left < 86400) {
      std::string t = tessera::fill(plugin_->text("in_hm").c_str(), "h", std::to_string(minutes / 60));
      return tessera::fill(t.c_str(), "m", std::to_string(minutes % 60));
    }
    return tessera::date_text(r.resets_at) + " " + tessera::clock_text(r.resets_at);
  }

  void paint_bar(lv_obj_t *track, lv_obj_t *fill, const Row &r, int x, int y, int w) {
    if (!r.valid || !r.percent || w < bar_h_ * 2) {
      lv_obj_add_flag(track, LV_OBJ_FLAG_HIDDEN);
      return;
    }
    lv_obj_remove_flag(track, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(track, x, y);
    lv_obj_set_size(track, w, bar_h_);
    const float share = std::min(100.0f, std::max(0.0f, r.value)) / 100.0f;
    const int fw = share <= 0 ? 0 : std::max(bar_h_, static_cast<int>(w * share + 0.5f));
    if (fw == 0) {
      lv_obj_add_flag(fill, LV_OBJ_FLAG_HIDDEN);
    } else {
      lv_obj_remove_flag(fill, LV_OBJ_FLAG_HIDDEN);
      lv_obj_set_pos(fill, 0, 0);
      lv_obj_set_size(fill, fw, bar_h_);
      ui::set_fill(fill, tone_of(r), theme::ACCENT);
    }
  }

  void paint_row(Slot &s, const Row &r, uint32_t epoch) {
    const Tone tone = tone_of(r);
    ui::set_text(s.value, r.text);
    if (tone == Tone::ALERT) ui::set_tone(s.value, tone, theme::INK);
    else ui::set_color(s.value, r.valid ? theme::INK : theme::MUTED);
    const int vw = std::min(width_, ui::text_width(r.text, Font::TITLE) + 2);
    lv_obj_set_pos(s.value, width_ - vw, s.y);
    lv_obj_set_width(s.value, vw);

    ui::set_text(s.name, r.name);
    lv_obj_set_pos(s.name, 0, s.name_y);
    lv_obj_set_width(s.name, std::max(1, width_ - vw - gap_));

    const std::string reset = reset_text(r, epoch);
    const int rw = reset.empty() ? 0 : std::min(width_ / 2, ui::text_width(reset, Font::BODY) + 2);
    ui::set_text(s.reset, reset);
    lv_obj_set_pos(s.reset, width_ - std::max(rw, 1), s.low_y);
    lv_obj_set_width(s.reset, std::max(rw, 1));

    const int low_h = ui::line_height(Font::BODY);
    const int bar_w = width_ - (rw ? rw + gap_ : 0);
    paint_bar(s.track, s.fill, r, 0, s.low_y + (low_h - bar_h_) / 2, bar_w);
  }

  // A single cell: the name on top, the value large, the bar and when it starts again under it.
  struct Hero {
    lv_obj_t *name{}, *value{}, *track{}, *fill{}, *reset{};
    int name_y = 0, value_y = 0, value_h = 0, bar_y = 0, reset_y = 0;
  } h_;

  void make_hero(lv_obj_t *parent) {
    const int body = ui::line_height(Font::BODY);
    const int room = height_ - 2 * body - bar_h_ - 3 * ui::px(4);
    // The largest font whose line fits the room left; on_tick steps down when the words are too wide.
    value_font_ = Font::BODY_LARGE;
    for (Font f : {Font::DIGITS, Font::VALUE, Font::HEADLINE, Font::TITLE})
      if (ui::line_height(f) <= room) { value_font_ = f; break; }
    h_.value_h = ui::line_height(value_font_);
    const int block = body + h_.value_h + bar_h_ + body + 3 * ui::px(4);
    int y = std::max(0, (height_ - block) / 2);
    h_.name_y = y;
    y += body + ui::px(4);
    h_.value_y = y;
    y += h_.value_h + ui::px(4);
    h_.bar_y = y;
    y += bar_h_ + ui::px(4);
    h_.reset_y = y;

    h_.name = ui::label(parent, Font::BODY, theme::MUTED);
    h_.value = ui::label(parent, value_font_, theme::INK);
    h_.track = ui::block(parent, theme::TRACK);
    h_.fill = ui::block(h_.track, theme::TRACK);
    h_.reset = ui::label(parent, Font::BODY, theme::SUBTLE);
    lv_obj_set_style_radius(h_.track, bar_h_ / 2, 0);
    lv_obj_set_style_radius(h_.fill, bar_h_ / 2, 0);
    for (lv_obj_t *o : {h_.name, h_.value, h_.reset}) {
      lv_obj_set_width(o, width_);
      lv_obj_set_style_text_align(o, LV_TEXT_ALIGN_CENTER, 0);
    }
    lv_obj_set_pos(h_.name, 0, h_.name_y);
    lv_obj_set_pos(h_.reset, 0, h_.reset_y);
  }

  void paint_hero(uint32_t epoch) {
    const Row &r = row_[hero_row_];
    ui::set_text(h_.name, r.name);

    // The largest font, from the one the height allows down, that holds the whole value.
    const std::string value = r.text;
    Font face = Font::BODY;
    bool from = false;
    for (Font f : {Font::DIGITS, Font::VALUE, Font::HEADLINE, Font::TITLE, Font::BODY_LARGE, Font::BODY}) {
      if (f == value_font_) from = true;
      if (!from) continue;
      if ((f != Font::DIGITS || ui::covers(value, f)) && ui::text_width(value, f) <= width_) { face = f; break; }
    }
    ui::set_font(h_.value, face);
    ui::set_text(h_.value, value);
    lv_obj_set_pos(h_.value, 0, h_.value_y + (h_.value_h - ui::line_height(face)) / 2);
    const Tone tone = tone_of(r);
    if (tone == Tone::ALERT) ui::set_tone(h_.value, tone, theme::INK);
    else ui::set_color(h_.value, r.valid ? theme::INK : theme::MUTED);

    const int inset = ui::px(4);
    paint_bar(h_.track, h_.fill, r, inset, h_.bar_y, width_ - 2 * inset);
    ui::set_text(h_.reset, reset_text(r, epoch));
  }

  const tessera::Plugin *plugin_;
  int width_ = 0, height_ = 0, gap_ = 0, bar_h_ = 0, row_h_ = 0;
  float warn_ = 75, alert_ = 90;
  int8_t chosen_[ROWS] = {};
  int count_ = 0, shown_ = 0, hero_row_ = 0;
  bool hero_ = false;
  Font value_font_ = Font::VALUE;
  Row row_[ROWS];
  Slot slot_[ROWS];
  lv_obj_t *hint_{};
};

void AiLimits::setup() {
  add_tile("limits", [this]() { return new LimitsTile(this); });
}

}  // namespace esphome::ai_limits
