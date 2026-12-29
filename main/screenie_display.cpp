#include "screenie_display.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "espbase/boot/ota_rollback_watchdog.hpp"
#include "espbase/esp_task.hpp"
#include "halpp/config.hpp"
#include "halpp/display/display.hpp"
#include "happy/device.hpp"
#include "happy/entities/system_diagnostics.hpp"
#include "lvly/arc.h"
#include "lvly/bar.h"
#include "lvly/container.h"
#include "lvly/label.h"
#include "lvly/screen.h"

static constexpr char TAG[] = "ScreenieDisplay";
static constexpr int32_t DISPLAY_WIDTH = halpp::config::Display::WIDTH;
static constexpr int32_t DISPLAY_HEIGHT = halpp::config::Display::HEIGHT;

// Temperature gauge range (20°C – 60°C, stored in tenths of °C for smooth arc rendering)
static constexpr float kTempMinC = 20.0f;
static constexpr float kTempMaxC = 60.0f;
static constexpr int32_t kTempMinDeci = 200;
static constexpr int32_t kTempMaxDeci = 600;

// Dark instrument-cluster palette
namespace palette {
static constexpr uint32_t kBgScreen = 0x0B0F17;
static constexpr uint32_t kBgCard = 0x141B26;
static constexpr uint32_t kTrack = 0x1E293B;
static constexpr uint32_t kBorder = 0x273449;
static constexpr uint32_t kBorderFx = 0x4C3575;
static constexpr uint32_t kBorderWhite = 0x6B4A1B;

static constexpr uint32_t kTextPrimary = 0xF1F5F9;
static constexpr uint32_t kTextSecondary = 0x94A3B8;
static constexpr uint32_t kTextMuted = 0x64748B;

static constexpr uint32_t kCyan = 0x38BDF8;
static constexpr uint32_t kGreen = 0x22C55E;
static constexpr uint32_t kAmber = 0xF59E0B;
static constexpr uint32_t kRed = 0xEF4444;
static constexpr uint32_t kViolet = 0xA855F7;
static constexpr uint32_t kPurpleBadge = 0x6D28D9;
static constexpr uint32_t kAmberBadge = 0xB45309;
static constexpr uint32_t kWarmCream = 0xFEF3C7;
}  // namespace palette

// Cached state so updates arriving before LVGL finishes booting render immediately once ready.
struct CachedLedState {
  bool valid = false;
  bool is_white_test = false;
  char label[48] = "Initializing...";
  uint32_t active_leds = 0;
  uint32_t total_leds = 0;
  uint8_t brightness = 0;
};

static CachedLedState s_led_state;
static PmMode s_pm_mode = PmMode::BootWindow;
static char s_net_buf[32] = "Wi-Fi...";
static bool s_net_online = false;
static bool s_has_temp = false;
static float s_temp_c = 0.0f;

// Overview screen widgets
static lvly::Container s_pm_pill;
static lvly::Label s_pm_label;

static lvly::Arc s_temp_arc;
static lvly::Label s_temp_value_label;
static lvly::Label s_temp_badge_label;

static lvly::Container s_led_card;
static lvly::Container s_led_mode_pill;
static lvly::Label s_led_mode_label;
static lvly::Label s_led_title_label;
static lvly::Label s_led_count_label;
static lvly::Label s_led_pct_label;
static lvly::Bar s_led_bar;

static lvly::Container s_net_dot;
static lvly::Label s_net_label;

static HAPPY::Device::Observer s_offline_state_observer;

static lv_color_t temp_to_color(float temp_c) {
  float clamped = std::clamp(temp_c, kTempMinC, kTempMaxC);
  float t = (clamped - kTempMinC) / (kTempMaxC - kTempMinC);  // 0.0 .. 1.0

  // 4-stop thermal ramp: Cyan (20°C) -> Green (33°C) -> Amber (47°C) -> Red (60°C)
  const lv_color_t c_cool = lv_color_hex(palette::kCyan);
  const lv_color_t c_ok = lv_color_hex(palette::kGreen);
  const lv_color_t c_warm = lv_color_hex(palette::kAmber);
  const lv_color_t c_hot = lv_color_hex(palette::kRed);

  if (t < 0.333f) {
    uint8_t mix = static_cast<uint8_t>((t / 0.333f) * 255.0f);
    return lv_color_mix(c_ok, c_cool, mix);
  }
  if (t < 0.666f) {
    uint8_t mix = static_cast<uint8_t>(((t - 0.333f) / 0.333f) * 255.0f);
    return lv_color_mix(c_warm, c_ok, mix);
  }
  uint8_t mix = static_cast<uint8_t>(((t - 0.666f) / 0.334f) * 255.0f);
  return lv_color_mix(c_hot, c_warm, mix);
}

static const char* temp_zone_text(float temp_c) {
  if (temp_c < 30.0f) return "COOL";
  if (temp_c < 45.0f) return "OK";
  if (temp_c < 55.0f) return "WARM";
  return "HOT";
}

static void apply_temp_locked() {
  if (!s_temp_arc) return;
  if (!s_has_temp) {
    s_temp_arc.value(kTempMinDeci);
    s_temp_value_label.text_static("--.-°");
    s_temp_badge_label.text_static("WAIT").text_color(palette::kTextMuted);
    return;
  }

  float clamped = std::clamp(s_temp_c, kTempMinC, kTempMaxC);
  int32_t deci = static_cast<int32_t>(std::lround(clamped * 10.0f));
  lv_color_t col = temp_to_color(s_temp_c);

  s_temp_arc.value(deci).arc_color(col, LV_PART_INDICATOR);
  s_temp_value_label.text_fmt("%.1f°", static_cast<double>(s_temp_c));
  s_temp_badge_label.text_static(temp_zone_text(s_temp_c)).text_color(col);
}

static void apply_pm_locked() {
  if (!s_pm_pill || !s_pm_label) return;
  const char* text = "BOOT";
  uint32_t bg = 0x1E3A5F;
  uint32_t fg = palette::kCyan;

  switch (s_pm_mode) {
    case PmMode::BootWindow:
      text = "BOOT";
      bg = 0x1E3A5F;
      fg = palette::kCyan;
      break;
    case PmMode::DfsLightSleep:
      text = "SLEEP";
      bg = 0x143326;
      fg = palette::kGreen;
      break;
    case PmMode::DfsOnly:
      text = "DFS";
      bg = 0x1E3A5F;
      fg = palette::kCyan;
      break;
    case PmMode::HighPerfOverride:
      text = "PERF";
      bg = 0x451A03;
      fg = palette::kAmber;
      break;
  }
  s_pm_pill.bg_color(bg);
  s_pm_label.text_static(text).text_color(fg);
}

static void apply_led_locked() {
  if (!s_led_card) return;

  if (!s_led_state.valid) {
    s_led_mode_pill.bg_color(palette::kTrack);
    s_led_mode_label.text_static("INIT").text_color(palette::kTextSecondary);
    s_led_title_label.text_static("Starting strip...");
    s_led_count_label.text_static("-- LEDs");
    s_led_pct_label.text_static("0%");
    s_led_bar.value(0, LV_ANIM_OFF);
    return;
  }

  if (s_led_state.is_white_test) {
    s_led_card.border_color(palette::kBorderWhite);
    s_led_mode_pill.bg_color(palette::kAmberBadge);
    s_led_mode_label.text_static("WHITE").text_color(palette::kWarmCream);
    s_led_bar.bg_color(palette::kAmber, LV_PART_INDICATOR)
        .bg_grad(palette::kWarmCream, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);
  } else {
    s_led_card.border_color(palette::kBorderFx);
    s_led_mode_pill.bg_color(palette::kPurpleBadge);
    s_led_mode_label.text_static("FX").text_color(palette::kTextPrimary);
    s_led_bar.bg_color(palette::kCyan, LV_PART_INDICATOR)
        .bg_grad(palette::kViolet, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);
  }

  s_led_title_label.text_str(s_led_state.label);
  if (s_led_state.total_leds > 0 && s_led_state.active_leds < s_led_state.total_leds) {
    s_led_count_label.text_fmt("%lu/%lu LEDs", static_cast<unsigned long>(s_led_state.active_leds),
                               static_cast<unsigned long>(s_led_state.total_leds));
  } else {
    s_led_count_label.text_fmt("%lu LEDs", static_cast<unsigned long>(s_led_state.active_leds));
  }

  uint32_t pct = (static_cast<uint32_t>(s_led_state.brightness) * 100 + 127) / 255;
  s_led_pct_label.text_fmt("%u/255 (%lu%%)", s_led_state.brightness,
                           static_cast<unsigned long>(pct));
  s_led_bar.value(s_led_state.brightness, LV_ANIM_ON);
}

static void apply_net_locked() {
  if (!s_net_label || !s_net_dot) return;
  s_net_dot.bg_color(s_net_online ? palette::kGreen : palette::kAmber);
  s_net_label.text_str(s_net_buf).text_color(s_net_online ? palette::kTextPrimary
                                                          : palette::kTextSecondary);
}

static lvly::Container make_card(const lvly::Obj& parent, int32_t height, uint32_t border_hex) {
  auto card = lvly::Container::column(parent, {
                                                  .main = lvly::FlexAlign::Start,
                                                  .cross = lvly::FlexAlign::Start,
                                                  .row_gap = 4,
                                              });
  card.size(lvly::Full, height)
      .bg_color(palette::kBgCard)
      .bg_opa(255)
      .radius(10)
      .border({.width = 1, .color = border_hex, .opa = 255})
      .pad({.hor = 8, .ver = 6});
  return card;
}

static void build_overview_screen() {
  halpp::Display::Guard lock;

  auto scr = lvly::Screen::active();
  scr.bg_color(palette::kBgScreen).bg_opa(255);

  // Root column fills the 172x320 portrait viewport cleanly without scrolling
  auto root = lvly::Container::column(scr, {
                                               .main = lvly::FlexAlign::SpaceBetween,
                                               .cross = lvly::FlexAlign::Center,
                                               .row_gap = 5,
                                           });
  root.size(DISPLAY_WIDTH, DISPLAY_HEIGHT).pad(6);

  // -------------------------------------------------------------------------
  // 1. Header Bar (160 x 26)
  // -------------------------------------------------------------------------
  auto header = lvly::Container::row(root, {
                                               .main = lvly::FlexAlign::SpaceBetween,
                                               .cross = lvly::FlexAlign::Center,
                                           });
  header.size(lvly::Full, 26).pad({.hor = 4, .ver = 0});

  auto brand_row = lvly::Container::row(header, {
                                                    .main = lvly::FlexAlign::Start,
                                                    .cross = lvly::FlexAlign::Center,
                                                    .col_gap = 6,
                                                });
  lvly::Container::create(brand_row)
      .size(4, 14)
      .bg_color(palette::kCyan)
      .bg_opa(255)
      .radius(2);
  lvly::Label::create(brand_row)
      .text_static("SCREENIE")
      .text_font(&lv_font_montserrat_14)
      .text_color(palette::kTextPrimary)
      .text_letter_space(1);

  s_pm_pill = lvly::Container::row(header, {.main = lvly::FlexAlign::Center});
  s_pm_pill.bg_opa(255).radius(6).pad({.hor = 6, .ver = 2});
  s_pm_label.emplace(s_pm_pill).text_font(&lv_font_montserrat_12);

  // -------------------------------------------------------------------------
  // 2. Core Temperature Arc Gauge Card (160 x 128)
  // -------------------------------------------------------------------------
  auto temp_card = make_card(root, 128, palette::kBorder);
  temp_card.flex_column({
      .main = lvly::FlexAlign::Start,
      .cross = lvly::FlexAlign::Center,
      .row_gap = 2,
  });

  auto temp_hdr = lvly::Container::row(temp_card, {
                                                      .main = lvly::FlexAlign::SpaceBetween,
                                                      .cross = lvly::FlexAlign::Center,
                                                  });
  temp_hdr.width(lvly::Full);
  lvly::Label::create(temp_hdr)
      .text_static("CORE TEMP")
      .text_font(&lv_font_montserrat_12)
      .text_color(palette::kTextMuted);
  s_temp_badge_label.emplace(temp_hdr).text_font(&lv_font_montserrat_12);

  // Gauge container holds the 270° arc + centered readout + 20°/60° min/max labels
  auto gauge_box = lvly::Container::create(temp_card);
  gauge_box.size(140, 98);

  s_temp_arc.emplace(gauge_box)
      .size(96, 96)
      .pos(lvly::Align::TopMid, 0, 1)
      .rotation(135)
      .bg_angles(0, 270)
      .range(kTempMinDeci, kTempMaxDeci)
      .value(kTempMinDeci)
      .arc_width(10, LV_PART_MAIN)
      .arc_width(10, LV_PART_INDICATOR)
      .arc_color(palette::kTrack, LV_PART_MAIN)
      .arc_color(palette::kCyan, LV_PART_INDICATOR)
      .arc_rounded(true, LV_PART_MAIN)
      .arc_rounded(true, LV_PART_INDICATOR)
      .hide_knob()
      .clickable(false);

  s_temp_value_label.emplace(gauge_box)
      .text_static("--.-°")
      .text_font(&lv_font_montserrat_20)
      .text_color(palette::kTextPrimary)
      .pos(lvly::Align::Center, 0, -2);

  lvly::Label::create(gauge_box)
      .text_static("°C")
      .text_font(&lv_font_montserrat_12)
      .text_color(palette::kTextMuted)
      .pos(lvly::Align::Center, 0, 17);

  lvly::Label::create(gauge_box)
      .text_static("20°")
      .text_font(&lv_font_montserrat_12)
      .text_color(palette::kCyan)
      .pos(lvly::Align::BottomLeft, 4, 0);

  lvly::Label::create(gauge_box)
      .text_static("60°")
      .text_font(&lv_font_montserrat_12)
      .text_color(palette::kRed)
      .pos(lvly::Align::BottomRight, -4, 0);

  // -------------------------------------------------------------------------
  // 3. LED Strip Status & Intensity Bar Card (160 x 114)
  // -------------------------------------------------------------------------
  s_led_card = make_card(root, 114, palette::kBorderFx);
  s_led_card.flex_column({
      .main = lvly::FlexAlign::SpaceBetween,
      .cross = lvly::FlexAlign::Start,
      .row_gap = 4,
  });

  auto led_hdr = lvly::Container::row(s_led_card, {
                                                      .main = lvly::FlexAlign::SpaceBetween,
                                                      .cross = lvly::FlexAlign::Center,
                                                  });
  led_hdr.width(lvly::Full);
  lvly::Label::create(led_hdr)
      .text_static("LED STRIP")
      .text_font(&lv_font_montserrat_12)
      .text_color(palette::kTextMuted);

  s_led_mode_pill = lvly::Container::row(led_hdr, {.main = lvly::FlexAlign::Center});
  s_led_mode_pill.bg_opa(255).radius(6).pad({.hor = 6, .ver = 1});
  s_led_mode_label.emplace(s_led_mode_pill).text_font(&lv_font_montserrat_12);

  // Multi-line wrapped effect / mode title (no marquee!)
  s_led_title_label.emplace(s_led_card)
      .text_static("Starting...")
      .text_font(&lv_font_montserrat_14)
      .text_color(palette::kTextPrimary)
      .width(lvly::Full)
      .long_mode(LV_LABEL_LONG_WRAP)
      .text_line_space(1);

  // Bottom block inside LED card: count + brightness readout + intensity bar
  auto led_meter = lvly::Container::column(s_led_card, {
                                                           .main = lvly::FlexAlign::End,
                                                           .cross = lvly::FlexAlign::Start,
                                                           .row_gap = 4,
                                                       });
  led_meter.width(lvly::Full);

  auto led_meta = lvly::Container::row(led_meter, {
                                                      .main = lvly::FlexAlign::SpaceBetween,
                                                      .cross = lvly::FlexAlign::Center,
                                                  });
  led_meta.width(lvly::Full);
  s_led_count_label.emplace(led_meta)
      .text_font(&lv_font_montserrat_12)
      .text_color(palette::kTextSecondary);
  s_led_pct_label.emplace(led_meta)
      .text_font(&lv_font_montserrat_12)
      .text_color(palette::kTextPrimary);

  s_led_bar.emplace(led_meter)
      .size(lvly::Full, 10)
      .range(0, 255)
      .radius(LV_RADIUS_CIRCLE, LV_PART_MAIN)
      .radius(LV_RADIUS_CIRCLE, LV_PART_INDICATOR)
      .bg_color(palette::kTrack, LV_PART_MAIN)
      .bg_opa(255, LV_PART_MAIN)
      .bg_color(palette::kCyan, LV_PART_INDICATOR)
      .bg_opa(255, LV_PART_INDICATOR)
      .bg_grad(palette::kViolet, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);

  // -------------------------------------------------------------------------
  // 4. Compact Network / IP Footer Pill (160 x 24)
  // -------------------------------------------------------------------------
  auto footer = lvly::Container::row(root, {
                                               .main = lvly::FlexAlign::SpaceBetween,
                                               .cross = lvly::FlexAlign::Center,
                                               .col_gap = 6,
                                           });
  footer.size(lvly::Full, 24)
      .bg_color(palette::kBgCard)
      .bg_opa(255)
      .radius(8)
      .border({.width = 1, .color = palette::kBorder, .opa = 255})
      .pad({.hor = 8, .ver = 0});

  auto net_left = lvly::Container::row(footer, {
                                                   .main = lvly::FlexAlign::Start,
                                                   .cross = lvly::FlexAlign::Center,
                                                   .col_gap = 5,
                                               });
  s_net_dot = lvly::Container::create(net_left);
  s_net_dot.size(7, 7).bg_opa(255).radius(LV_RADIUS_CIRCLE);
  lvly::Label::create(net_left)
      .text_static("IP")
      .text_font(&lv_font_montserrat_12)
      .text_color(palette::kTextMuted);

  s_net_label.emplace(footer)
      .text_font(&lv_font_montserrat_12)
      .text_align(lvly::Align::RightMid);

  // Hydrate all widgets with any state received during boot
  apply_pm_locked();
  apply_temp_locked();
  apply_led_locked();
  apply_net_locked();

  HAPPY::Entities::on_core_temperature_change = [](HAPPY::Entities::Sensor&,
                                                   std::string_view value) {
    char tmp[16];
    size_t len = std::min(value.size(), sizeof(tmp) - 1);
    std::memcpy(tmp, value.data(), len);
    tmp[len] = '\0';

    char* end = nullptr;
    float parsed = std::strtof(tmp, &end);
    if (end == tmp) return;

    halpp::Display::Guard lock;
    s_temp_c = parsed;
    s_has_temp = true;
    apply_temp_locked();
  };
  // Register a lightweight observer so MqttDevice::pump_queue() drains FLAG_STATE (and fires
  // on_core_temperature_change) even while MQTT is offline.
  HAPPY::device().add_observer(&s_offline_state_observer);
}

void init_screenie_display() {
  EspTask<int> display_init_task;
  display_init_task.start(0, [](auto&) {
    if (EspError err = halpp::Display::init_default()) {
      err.log(TAG, "Failed to init ST7789 display; won't start lvgl task");
      return;
    }
    if (EspError err = halpp::Display::instance().init_lvgl()) {
      err.log(TAG, "Failed to init LVGL display.");
      return;
    }
    build_overview_screen();
    startup_gate_passed("Screenie ST7789 Display Initialized");
  });
}

void set_display_led_status(const DisplayLedStatus& status) {
  halpp::Display::Guard lock;
  s_led_state.valid = true;
  s_led_state.is_white_test = status.is_white_test;
  size_t len = std::min(status.label.size(), sizeof(s_led_state.label) - 1);
  std::memcpy(s_led_state.label, status.label.data(), len);
  s_led_state.label[len] = '\0';
  s_led_state.active_leds = status.active_leds;
  s_led_state.total_leds = status.total_leds;
  s_led_state.brightness = status.brightness;
  apply_led_locked();
}

void set_display_pm_mode(PmMode mode) {
  halpp::Display::Guard lock;
  s_pm_mode = mode;
  apply_pm_locked();
}

void set_display_footer(std::string_view footer_str) {
  halpp::Display::Guard lock;
  size_t len = std::min(footer_str.size(), sizeof(s_net_buf) - 1);
  std::memcpy(s_net_buf, footer_str.data(), len);
  s_net_buf[len] = '\0';
  s_net_online = !footer_str.empty();
  apply_net_locked();
}
