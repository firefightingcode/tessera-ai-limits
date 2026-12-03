#include "ai_limits.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>

namespace esphome::ai_limits {

using tessera::Font;
using tessera::Tone;
namespace ui = tessera::ui;

static constexpr int ROWS = 6;
static const char *const ROW_ID[ROWS] = {"row1", "row2", "row3", "row4", "row5", "row6"};
static const char *const NAME_ID[ROWS] = {"name1", "name2", "name3", "name4", "name5", "name6"};

// The chart: a week of Home Assistant's hourly statistics, four hours to a point, and the value now at its end.
static constexpr int HISTORY_DAYS = 7;
static constexpr int HOURS_PER_POINT = 4;
static constexpr int POINTS = HISTORY_DAYS * 24 / HOURS_PER_POINT;  // 42
static constexpr uint32_t ASK_EVERY = 3600;                          // the statistics gain a value once an hour
static constexpr uint32_t ASK_AGAIN = 600;                           // after an answer that brought nothing

// One chosen entity as the app last sent it.
struct Row {
  bool valid = false;      // a number came
  bool percent = false;    // its unit is %: a bar
  float value = 0;
  uint32_t resets_at = 0;  // when the limit starts again, seconds since 1970; 0 for none
  char text[24] = {};      // the value as shown: "73%", "$12.40"
  char name[68] = {};
};

// Its last week, for a value that is not a percentage.
struct History {
  float v[POINTS] = {};
  int n = 0;                // points kept, oldest first
  uint32_t asked = 0;       // when it was asked last (screen clock)
  uint32_t re = 0;          // the answer it waits for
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

static void show(lv_obj_t *o, bool on) {
  if (!o) return;
  if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
  else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static lv_obj_t *make_line(lv_obj_t *parent) {
  lv_obj_t *l = lv_line_create(parent);
  lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_line_rounded(l, true, 0);
  lv_obj_set_style_line_width(l, std::max(2, ui::px(2)), 0);
  lv_obj_set_style_line_color(l, ui::color(theme::ACCENT), 0);
  lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN);
  return l;
}

class LimitsTile : public tessera::Tile, public HistoryListener {
 public:
  explicit LimitsTile(AiLimits *plugin) : plugin_(plugin) {}
  ~LimitsTile() override { plugin_->forget(this); }

  void create(const tessera::TileContext &c) override {
    width_ = c.width;
    height_ = c.height;
    warn_ = c.options["warn"] | 75.0f;
    alert_ = c.options["alert"] | 90.0f;
    if (alert_ < warn_) alert_ = warn_;
    for (int i = 0; i < ROWS; ++i) {
      const char *id = c.options[ROW_ID[i]] | "";
      if (!*id) continue;
      snprintf(entity_[count_], sizeof(entity_[0]), "%s", id);
      snprintf(label_[count_], sizeof(label_[0]), "%s", c.options[NAME_ID[i]] | "");
      chosen_[count_++] = static_cast<int8_t>(i);
    }

    gap_ = ui::px(6);
    bar_h_ = std::max(4, ui::px(8));
    top_h_ = ui::line_height(Font::TITLE);
    low_h_ = ui::line_height(Font::BODY);
    row_h_ = top_h_ + ui::px(2) + low_h_;
    const int fits = (height_ + gap_) / (row_h_ + gap_);

    if (count_ == 0) {
      hint_ = ui::text(c.parent, Font::BODY, theme::MUTED);
      lv_obj_set_width(hint_, width_);
      lv_obj_set_style_text_align(hint_, LV_TEXT_ALIGN_CENTER, 0);
      ui::set_text(hint_, plugin_->text("choose"));
      lv_obj_align(hint_, LV_ALIGN_CENTER, 0, 0);
      return;
    }
    plugin_->listen(this);

    // One large value for a single entity, a single cell, or a tile too low for two rows: the limit closest to its end.
    hero_ = count_ == 1 || fits < 2 || (c.columns == 1 && c.rows == 1);
    if (hero_) {
      make_hero(c.parent);
      return;
    }

    // A list: as many rows as fit, spread over the height with at most twice the gap between them, the whole centred.
    shown_ = std::min<int>(count_, fits);
    const int spare = height_ - shown_ * row_h_;
    const int step_gap = shown_ > 1 ? std::min(spare / (shown_ - 1), gap_ * 2) : 0;
    const int block = shown_ * row_h_ + (shown_ - 1) * step_gap;
    int y = std::max(0, (height_ - block) / 2);
    const lv_font_t *ft = ui::font(Font::TITLE), *fb = ui::font(Font::BODY);
    drop_ = ft && fb ? std::max<int>(0, (ft->line_height - ft->base_line) - (fb->line_height - fb->base_line)) : 0;
    for (int k = 0; k < shown_; ++k) {
      Slot &s = slot_[k];
      s.y = y;
      s.name = ui::label(c.parent, Font::BODY, theme::MUTED);
      s.value = ui::label(c.parent, Font::TITLE, theme::INK);
      s.track = ui::block(c.parent, theme::TRACK);
      s.fill = ui::block(s.track, theme::TRACK);
      s.reset = ui::label(c.parent, Font::BODY, theme::SUBTLE);
      s.line = make_line(c.parent);
      lv_obj_set_style_radius(s.track, bar_h_ / 2, 0);
      lv_obj_set_style_radius(s.fill, bar_h_ / 2, 0);
      lv_obj_set_style_text_align(s.value, LV_TEXT_ALIGN_RIGHT, 0);
      lv_obj_set_style_text_align(s.reset, LV_TEXT_ALIGN_RIGHT, 0);
      y += row_h_ + step_gap;
    }
  }

  void on_state(JsonObjectConst data) override {
    JsonObjectConst entities = data["entities"];
    for (int k = 0; k < count_; ++k) {
      Row &r = row_[k];
      r = Row{};
      JsonObjectConst e = entities[ROW_ID[chosen_[k]]];
      snprintf(r.name, sizeof(r.name), "%s", *label_[k] ? label_[k] : (e["name"] | ""));
      const char *state = e["state"] | "";
      char *end = nullptr;
      const float v = strtof(state, &end);
      const char *unit = e["attributes"]["unit_of_measurement"] | "";
      const double at = e["attributes"]["resets_at"] | 0.0;  // a moment comes as seconds since 1970
      r.resets_at = at > 0 ? static_cast<uint32_t>(at) : 0;
      if (!*state || end == state || !std::isfinite(v)) {
        snprintf(r.text, sizeof(r.text), "%s", plugin_->text("none"));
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
    charts_dirty_ = true;
  }

  void on_tick(uint32_t epoch) override {
    if (count_ == 0) return;
    ask_due(epoch);
    if (hero_) paint_hero(epoch);
    else
      for (int k = 0; k < shown_; ++k) paint_row(slot_[k], k, epoch);
    charts_dirty_ = false;
  }

  void on_theme() override {
    if (hint_) ui::set_color(hint_, theme::MUTED);
    for (int k = 0; k < shown_; ++k) {
      ui::set_color(slot_[k].name, theme::MUTED);
      ui::set_color(slot_[k].reset, theme::SUBTLE);
      lv_obj_set_style_line_color(slot_[k].line, ui::color(theme::ACCENT), 0);
    }
    if (hero_) {
      ui::set_color(h_.name, theme::MUTED);
      ui::set_color(h_.reset, theme::SUBTLE);
      lv_obj_set_style_line_color(h_.line, ui::color(theme::ACCENT), 0);
    }
    charts_dirty_ = true;
    on_tick(tessera::epoch());  // the tones again, in the new look
  }

  // Home Assistant's hourly statistics of one row: "state" for a total (a cost, a balance), "mean" for a measurement.
  void on_history(uint32_t re, bool ok, JsonObjectConst result) override {
    for (int k = 0; k < count_; ++k) {
      History &h = hist_[k];
      if (!re || h.re != re) continue;
      h.re = 0;
      if (!ok) {
        h.asked = h.asked > ASK_EVERY - ASK_AGAIN ? h.asked - (ASK_EVERY - ASK_AGAIN) : 0;  // again in ten minutes
        return;
      }
      JsonArrayConst best;
      int best_n = 0;
      for (const char *field : {"state", "mean"}) {
        JsonArrayConst list = result[field].as<JsonArrayConst>();
        int n = 0;
        for (JsonVariantConst v : list)
          if (v.is<float>()) ++n;
        if (n > best_n) best = list, best_n = n;
      }
      // Four hours to a point, the newest at the end; an hour without a number leaves its point to the others.
      float sum[POINTS] = {};
      int got[POINTS] = {};
      const int total = static_cast<int>(best.size());
      int i = 0;
      for (JsonVariantConst v : best) {
        const int from_end = total - 1 - i++;
        const int p = POINTS - 1 - from_end / HOURS_PER_POINT;
        if (p < 0 || !v.is<float>()) continue;
        sum[p] += v.as<float>();
        ++got[p];
      }
      h.n = 0;
      for (int p = 0; p < POINTS; ++p)
        if (got[p]) h.v[h.n++] = sum[p] / got[p];
      charts_dirty_ = true;
      return;
    }
  }

 private:
  struct Slot {
    lv_obj_t *name{}, *value{}, *track{}, *fill{}, *reset{}, *line{};
    lv_point_precise_t points[POINTS + 1]{};
    int y = 0;
  };

  bool wants_chart(int k) const { return row_[k].valid && !row_[k].percent; }
  bool has_chart(int k) const { return wants_chart(k) && hist_[k].n >= 1; }

  // Asks for the week of every value row on the glass, once an hour; one answer at a time per row.
  void ask_due(uint32_t epoch) {
    if (epoch < 1600000000u) return;
    for (int k = 0; k < count_; ++k) {
      if (!wants_chart(k) || !on_glass(k)) continue;
      History &h = hist_[k];
      if (h.re && epoch - h.asked < 60) continue;            // an answer on its way
      if (h.asked && epoch - h.asked < ASK_EVERY) continue;
      h.asked = epoch;
      h.re = ask(entity_[k], epoch);
      if (!h.re) h.asked = epoch - (ASK_EVERY - ASK_AGAIN);  // not sent: again in ten minutes
    }
  }

  bool on_glass(int k) const { return hero_ ? k == hero_row_ : k < shown_; }

  uint32_t ask(const char *entity, uint32_t epoch) const {
    const time_t from = static_cast<time_t>(epoch) - HISTORY_DAYS * 86400;
    struct tm utc;
    gmtime_r(&from, &utc);
    char start[24];
    strftime(start, sizeof(start), "%Y-%m-%dT%H:00:00Z", &utc);
    JsonDocument request;
    request["ask"] = "recorder/statistics_during_period";
    JsonObject d = request["data"].to<JsonObject>();
    d["start_time"] = start;
    d["statistic_ids"].to<JsonArray>().add(entity);
    d["period"] = "hour";
    JsonArray types = d["types"].to<JsonArray>();
    types.add("state");
    types.add("mean");
    return tessera::send(plugin_, request.as<JsonObjectConst>());
  }

  // The line of row k in the box (x, y, w, h): the week's points and the value now, scaled to the box. False when
  // there is nothing to draw.
  bool paint_chart(lv_obj_t *line, lv_point_precise_t *pts, int k, int x, int y, int w, int h) {
    if (!has_chart(k) || w < ui::px(16) || h < ui::px(6)) {
      show(line, false);
      return false;
    }
    lv_obj_set_pos(line, x, y);
    const bool same = !charts_dirty_ && !lv_obj_has_flag(line, LV_OBJ_FLAG_HIDDEN) && lv_obj_get_width(line) == w &&
                      lv_obj_get_height(line) == h;
    if (same) return true;  // the points change only with a new answer, a new value or a new size
    const History &hs = hist_[k];
    float v[POINTS + 1];
    int n = 0;
    for (int i = 0; i < hs.n; ++i) v[n++] = hs.v[i];
    v[n++] = row_[k].value;  // where it stands now
    float lo = v[0], hi = v[0];
    for (int i = 1; i < n; ++i) lo = std::min(lo, v[i]), hi = std::max(hi, v[i]);
    const int pad = std::max(2, ui::px(2));  // room for the line's width
    const float span = hi - lo;
    for (int i = 0; i < n; ++i) {
      const float px = n > 1 ? static_cast<float>(i) * (w - 1) / (n - 1) : 0;
      const float share = span > 1e-6f ? (v[i] - lo) / span : 0.5f;
      const float py = pad + (1.0f - share) * (h - 1 - 2 * pad);
      pts[i].x = static_cast<lv_value_precise_t>(px);
      pts[i].y = static_cast<lv_value_precise_t>(py);
    }
    lv_obj_set_size(line, w, h);
    lv_line_set_points(line, pts, n);
    show(line, true);
    return true;
  }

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
    if (minutes < 60) return tessera::fill(plugin_->text("in_m"), "m", std::to_string(minutes));
    if (left < 86400) {
      std::string t = tessera::fill(plugin_->text("in_hm"), "h", std::to_string(minutes / 60));
      return tessera::fill(t.c_str(), "m", std::to_string(minutes % 60));
    }
    return tessera::date_text(r.resets_at) + " " + tessera::clock_text(r.resets_at);
  }

  bool paint_bar(lv_obj_t *track, lv_obj_t *fill, const Row &r, int x, int y, int w) {
    if (!r.valid || !r.percent || w < bar_h_ * 2) {
      show(track, false);
      return false;
    }
    show(track, true);
    lv_obj_set_pos(track, x, y);
    lv_obj_set_size(track, w, bar_h_);
    const float share = std::min(100.0f, std::max(0.0f, r.value)) / 100.0f;
    const int fw = share <= 0 ? 0 : std::max(bar_h_, static_cast<int>(w * share + 0.5f));
    show(fill, fw > 0);
    if (fw > 0) {
      lv_obj_set_pos(fill, 0, 0);
      lv_obj_set_size(fill, fw, bar_h_);
      ui::set_fill(fill, tone_of(r), theme::ACCENT);
    }
    return true;
  }

  // A row of the list: the name and the value on top; under them the bar and the reset, or the week's line. A row
  // with nothing under it stands in the middle of its room.
  void paint_row(Slot &s, int k, uint32_t epoch) {
    const Row &r = row_[k];
    const std::string reset = reset_text(r, epoch);
    const bool bar = r.valid && r.percent;
    const bool chart = !bar && has_chart(k);
    const bool low = bar || chart || !reset.empty();
    const int top_y = low ? s.y : s.y + (row_h_ - top_h_) / 2;
    const int low_y = s.y + top_h_ + ui::px(2);

    const Tone tone = tone_of(r);
    ui::set_text(s.value, r.text);
    if (tone == Tone::ALERT) ui::set_tone(s.value, tone, theme::INK);
    else ui::set_color(s.value, r.valid ? theme::INK : theme::MUTED);
    const int vw = std::min(width_, ui::text_width(r.text, Font::TITLE) + 2);
    lv_obj_set_pos(s.value, width_ - vw, top_y);
    lv_obj_set_width(s.value, vw);

    ui::set_text(s.name, r.name);
    lv_obj_set_pos(s.name, 0, top_y + drop_);
    lv_obj_set_width(s.name, std::max(1, width_ - vw - gap_));

    const int rw = reset.empty() ? 0 : std::min(width_ / 2, ui::text_width(reset, Font::BODY) + 2);
    ui::set_text(s.reset, reset);
    show(s.reset, rw > 0);
    lv_obj_set_pos(s.reset, width_ - std::max(rw, 1), low_y);
    lv_obj_set_width(s.reset, std::max(rw, 1));

    const int room = width_ - (rw ? rw + gap_ : 0);
    paint_bar(s.track, s.fill, r, 0, low_y + (low_h_ - bar_h_) / 2, room);
    if (chart) paint_chart(s.line, s.points, k, 0, low_y, room, low_h_);
    else show(s.line, false);
  }

  // One large value: the name on top, the value large, and under it the bar and when it starts again, or the week's
  // line. The parts there are stand together in the middle of the tile.
  struct Hero {
    lv_obj_t *name{}, *value{}, *track{}, *fill{}, *reset{}, *line{};
    lv_point_precise_t points[POINTS + 1]{};
    int value_h = 0;
  } h_;

  void make_hero(lv_obj_t *parent) {
    const int body = ui::line_height(Font::BODY);
    const int room = height_ - 2 * body - bar_h_ - 3 * ui::px(4);
    // The largest font whose line fits the room left; paint_hero steps down when the words are too wide.
    value_font_ = Font::BODY_LARGE;
    for (Font f : {Font::DIGITS, Font::VALUE, Font::HEADLINE, Font::TITLE})
      if (ui::line_height(f) <= room) { value_font_ = f; break; }
    h_.value_h = ui::line_height(value_font_);

    h_.name = ui::label(parent, Font::BODY, theme::MUTED);
    h_.value = ui::label(parent, value_font_, theme::INK);
    h_.track = ui::block(parent, theme::TRACK);
    h_.fill = ui::block(h_.track, theme::TRACK);
    h_.reset = ui::label(parent, Font::BODY, theme::SUBTLE);
    h_.line = make_line(parent);
    lv_obj_set_style_radius(h_.track, bar_h_ / 2, 0);
    lv_obj_set_style_radius(h_.fill, bar_h_ / 2, 0);
    for (lv_obj_t *o : {h_.name, h_.value, h_.reset}) {
      lv_obj_set_width(o, width_);
      lv_obj_set_style_text_align(o, LV_TEXT_ALIGN_CENTER, 0);
    }
  }

  void paint_hero(uint32_t epoch) {
    const int k = hero_row_;
    const Row &r = row_[k];
    const int body = low_h_, step = ui::px(4);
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
    const Tone tone = tone_of(r);
    if (tone == Tone::ALERT) ui::set_tone(h_.value, tone, theme::INK);
    else ui::set_color(h_.value, r.valid ? theme::INK : theme::MUTED);
    const int vh = ui::line_height(face);

    const std::string reset = reset_text(r, epoch);
    ui::set_text(h_.reset, reset);
    const bool bar = r.valid && r.percent;
    // A value's line takes what the name and the value leave, at most twice the value's height.
    const int chart_h = bar ? 0 : std::min(2 * vh, height_ - body - vh - 2 * step - 2 * ui::px(2));
    const bool chart = !bar && has_chart(k) && chart_h >= ui::px(12);

    int block = body + step + vh;
    if (bar) block += step + bar_h_;
    if (chart) block += step + chart_h;
    if (!reset.empty()) block += step + body;
    int y = std::max(0, (height_ - block) / 2);
    lv_obj_set_pos(h_.name, 0, y);
    y += body + step;
    lv_obj_set_pos(h_.value, 0, y);
    y += vh;
    const int inset = ui::px(4);
    if (bar) {
      paint_bar(h_.track, h_.fill, r, inset, y + step, width_ - 2 * inset);
      y += step + bar_h_;
    } else {
      show(h_.track, false);
    }
    if (chart) {
      paint_chart(h_.line, h_.points, k, inset, y + step, width_ - 2 * inset, chart_h);
      y += step + chart_h;
    } else {
      show(h_.line, false);
    }
    show(h_.reset, !reset.empty());
    if (!reset.empty()) lv_obj_set_pos(h_.reset, 0, y + step);
  }

  AiLimits *plugin_;
  int width_ = 0, height_ = 0, gap_ = 0, bar_h_ = 0, row_h_ = 0, top_h_ = 0, low_h_ = 0, drop_ = 0;
  float warn_ = 75, alert_ = 90;
  int8_t chosen_[ROWS] = {};
  int count_ = 0, shown_ = 0, hero_row_ = 0;
  bool hero_ = false, charts_dirty_ = true;
  Font value_font_ = Font::VALUE;
  char entity_[ROWS][96] = {};
  char label_[ROWS][68] = {};
  Row row_[ROWS];
  History hist_[ROWS];
  Slot slot_[ROWS];
  lv_obj_t *hint_{};
};

void AiLimits::setup() {
  add_tile("limits", [this]() { return new LimitsTile(this); });
}

void AiLimits::on_message(JsonObjectConst message) {
  const uint32_t re = message["re"] | 0u;
  if (!re) return;
  const bool ok = message["ok"] | false;
  JsonObjectConst result = message["result"];
  for (HistoryListener *l : listeners_)
    if (l) l->on_history(re, ok, result);
}

void AiLimits::listen(HistoryListener *listener) {
  for (auto *l : listeners_)
    if (l == listener) return;
  for (auto &l : listeners_)
    if (!l) {
      l = listener;
      return;
    }
}

void AiLimits::forget(HistoryListener *listener) {
  for (auto &l : listeners_)
    if (l == listener) l = nullptr;
}

}  // namespace esphome::ai_limits
