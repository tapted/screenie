#include "screenie_display.hpp"

#include <algorithm>
#include <cstring>

#include "espbase/boot/ota_rollback_watchdog.hpp"
#include "espbase/esp_task.hpp"
#include "halpp/config.hpp"
#include "halpp/display/display.hpp"
#include "happy/device.hpp"
#include "happy/entities/system_diagnostics.hpp"
#include "happy/entities/text.hpp"
#include "lvly/container.h"
#include "lvly/label.h"
#include "lvly/screen.h"

static constexpr char TAG[] = "ScreenieDisplay";
static constexpr int DISPLAY_WIDTH = halpp::config::Display::WIDTH;
static constexpr int DISPLAY_HEIGHT = halpp::config::Display::HEIGHT;

static lvly::Label motd_label;
static lvly::Label temperature_label;
static lvly::Label humidity_label;
static lvly::Label footer_label;
static char footer_buf[64] = "Starting...";
static HAPPY::Device::Observer offline_state_observer;

static void update_motd(const HAPPY::Entities::Text& entity) {
  ESP_LOGI(TAG, "Updating MOTD to: %.*s", static_cast<int>(entity.get_value().length()),
           entity.get_value().data());
  halpp::Display::Guard lock;
  if (motd_label) {
    motd_label.text_static(entity.get_value().data());
  }
}

static void show_screenie_test_label() {
  halpp::Display::Guard lock;

  // 1. Main full-screen vertical container (Column)
  auto main_cont = lvly::Container::column(lvly::Screen::active(),
                                           {
                                               .main = lvly::FlexAlign::SpaceAround,
                                               .row_gap = 0,
                                           })
                       .size(DISPLAY_WIDTH, DISPLAY_HEIGHT);

  // 2. MOTD label (Line 1)
  motd_label.emplace(main_cont)
      .text_static("Screenie")
      .width(DISPLAY_WIDTH)
      .long_mode(LV_LABEL_LONG_SCROLL_CIRCULAR);

  // 3. Middle horizontal container (Line 2 - Temp & Humidity)
  auto row_cont = lvly::Container::row(main_cont, {.col_gap = 15});

  // 4. Temperature label (Left)
  temperature_label.emplace(row_cont).text_str("--°C");

  // 5. Humidity label (Right)
  humidity_label.emplace(row_cont).text_str("--%");

  // 6. Footer label (Line 3)
  footer_label.emplace(main_cont)
      .text_str(footer_buf)
      .width(DISPLAY_WIDTH)
      .long_mode(LV_LABEL_LONG_SCROLL_CIRCULAR);

  HAPPY::Entities::on_core_temperature_change = [](HAPPY::Entities::Sensor& sensor,
                                                   std::string_view value) {
    halpp::Display::Guard lock;
    temperature_label.text_fmt("%.*s°C", static_cast<int>(value.size()), value.data());
  };
  // Register a lightweight observer so MqttDevice::pump_queue() drains FLAG_STATE (and fires
  // on_core_temperature_change) even while MQTT is offline.
  HAPPY::device().add_observer(&offline_state_observer);
}

void init_screenie_display() {
  EspTask<int> display_init_task;
  display_init_task.start(0, [](auto&) {
    // Initialize the display in parallel.
    if (EspError err = halpp::Display::init_default()) {
      err.log(TAG, "Failed to init ST7789 display; won't start lvgl task");
      return;
    }
    if (EspError err = halpp::Display::instance().init_lvgl()) {
      err.log(TAG, "Failed to init LVGL display.");
      return;
    }
    show_screenie_test_label();
    startup_gate_passed("Screenie ST7789 Display Initialized");
  });
}

void set_display_humidity(std::string_view hum_str) {
  halpp::Display::Guard lock;
  if (humidity_label) {
    humidity_label.text_fmt("%.*s%%", static_cast<int>(hum_str.size()), hum_str.data());
  }
}

void set_display_footer(std::string_view footer_str) {
  halpp::Display::Guard lock;
  size_t len = std::min(footer_str.size(), sizeof(footer_buf) - 1);
  std::memcpy(footer_buf, footer_str.data(), len);
  footer_buf[len] = '\0';
  if (footer_label) {
    footer_label.text_str(footer_buf);
  }
}