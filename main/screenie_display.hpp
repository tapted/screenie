#pragma once

#include <cstdint>
#include <string_view>

#include "espbase/pm_mode.hpp"

struct DisplayLedStatus {
  bool is_white_test = false;
  std::string_view label;
  uint32_t active_leds = 0;
  uint32_t total_leds = 0;
  uint8_t brightness = 0;  // 0..255
};

void init_screenie_display();
void set_display_led_status(const DisplayLedStatus& status);
void set_display_pm_mode(PmMode mode);
void set_display_footer(std::string_view footer_str);
