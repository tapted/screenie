#include "screenie_hardware.hpp"

#include <array>
#include <vector>

#include "espbase/main_loop.hpp"
#include "espbase/main_loop_task.hpp"
#include "espbase/nvs_store.hpp"
#include "halpp/buzzer/beeps.hpp"
#include "halpp/buzzer/passive.hpp"
#include "halpp/config.hpp"
#include "halpp/gpio/debounced_input.hpp"
#include "halpp/led_strip/led_effects.hpp"
#include "halpp/led_strip/led_strip.hpp"
#include "halpp/rfid/pn532.hpp"
#include "screenie_display.hpp"

static std::vector<uint8_t> last_uid;
static int64_t last_scan_time_us = 0;
constexpr int64_t DEBOUNCE_TIMEOUT_US = 3000000;  // 3 seconds

static halpp::LedStrip external_strip;
static constinit halpp::LedAnimator external_animator(external_strip, /*brightness=*/32);
static constinit MainLoopTask<void> led_effect_cycler;
static halpp::gpio::DebouncedInput boot_button(halpp::config::System::PIN_BOOT);

static constexpr uint32_t kWhiteTestLedCount = 120;
static constexpr std::array<uint8_t, 10> kWhiteTestLevels = {
    25, 50, 75, 100, 125, 150, 175, 200, 225, 255,
};
static bool in_white_test_mode = false;
static size_t white_test_step = 0;

static void apply_white_brightness_test() {
  if (!external_strip) return;

  const uint8_t level = kWhiteTestLevels[white_test_step];
  const uint32_t total = external_strip.max_leds();
  const uint32_t lit = std::min(kWhiteTestLedCount, total);

  for (uint32_t i = 0; i < total; ++i) {
    external_strip.set_pixel_rgbw(i, 0, 0, 0, i < lit ? level : 0);
  }
  external_strip.refresh();

  uint32_t pct = (static_cast<uint32_t>(level) * 100 + 127) / 255;
  ESP_LOGI("screenie_hardware", "White test: %lu LEDs W: %u/255 (%lu%%)",
           static_cast<unsigned long>(lit), level, static_cast<unsigned long>(pct));
  set_display_led_status({
      .is_white_test = true,
      .label = "Warm White Test",
      .active_leds = lit,
      .total_leds = total,
      .brightness = level,
  });
}

static void on_boot_button_pressed() {
  if (!in_white_test_mode) {
    in_white_test_mode = true;
    white_test_step = 0;
    led_effect_cycler.politely_request_stop();
    external_animator.stop(/*clear_strip=*/false);
  } else {
    white_test_step = (white_test_step + 1) % kWhiteTestLevels.size();
  }
  apply_white_brightness_test();
}

void register_boot_button_handler() {
  boot_button
      .begin({
          .debounce_ms = 50,
          .intr_type = GPIO_INTR_ANYEDGE,
          .pull_mode = GPIO_PULLUP_ONLY,
          .on_changed =
              [](bool level, void*) {
                // Active-low BOOT button: trigger on press (falling edge settled low).
                if (!level) {
                  main_loop.push_func([](void*) { on_boot_button_pressed(); });
                }
              },
      })
      .log_error("screenie_hardware", "Failed to register boot button handler");
}

static void start_led_strip_test() {
  auto result = halpp::LedStrip::create_rmt({
      .gpio_num = halpp::config::LedStrip::PIN_DATA,
      .max_leds = halpp::config::LedStrip::NUM_LEDS,
      .model = LED_MODEL_SK6812,
      .color_fmt = LED_STRIP_COLOR_COMPONENT_FMT_GRBW,
      .auto_refresh = false,
  });
  if (!result) {
    result.strip().log_error("screenie_hardware", "External LedStrip init");
    return;
  }
  external_strip = std::move(*result);

  // Consumer-curated list of effects (only referenced effects are linked into the binary)
  static constexpr std::array<const halpp::LedEffect*, 8> kPreviewEffects = {
      &halpp::led_effects::rainbow_comet, &halpp::led_effects::rainbow_wave,
      &halpp::led_effects::scanner,       &halpp::led_effects::warm_twinkle,
      &halpp::led_effects::ocean_breeze,  &halpp::led_effects::campfire,
      &halpp::led_effects::theater_chase, &halpp::led_effects::aurora,
  };

  led_effect_cycler.start({.name = "led_effect_cycler"}, nullptr,
                          [](auto&) -> std::optional<uint32_t> {
                            static size_t index = 0;
                            const halpp::LedEffect* fx = kPreviewEffects[index];
                            ESP_LOGI("screenie_hardware", "Playing LED effect: %s", fx->name);
                            external_animator.play(*fx);
                            set_display_led_status({
                                .is_white_test = false,
                                .label = fx->name,
                                .active_leds = external_strip.max_leds(),
                                .total_leds = external_strip.max_leds(),
                                .brightness = external_animator.brightness(),
                            });
                            index = (index + 1) % kPreviewEffects.size();
                            return 10000;
                          });
}

static void on_tag_callback(void*, halpp::Pn532& pn532, std::span<const uint8_t> uid) {
  int64_t now = esp_timer_get_time();
  bool is_same_tag = std::ranges::equal(uid, last_uid);
  bool is_within_timeout = (now - last_scan_time_us) < DEBOUNCE_TIMEOUT_US;

  if (is_same_tag && is_within_timeout) {
    ESP_LOGD("APP", "Ignored: Same tag scanned within debounce window.");
  } else {
    // Update the cache
    last_uid.assign(uid.begin(), uid.end());
    last_scan_time_us = now;
    uint64_t tag_id = 0;
    for (size_t i = 0; i < uid.size(); ++i) {
      tag_id = (tag_id << 8) | uid[i];
    }
    halpp::Passive::default_instance().play(halpp::beeps::success);
    ESP_LOGI("APP", "Tag Scanned! Length: %d, ID: %016" PRIX64, uid.size(), tag_id);
  }
  main_loop.post_delayed<&halpp::Pn532::start_passive_target_read>(1000, &pn532);
}

static void setup_rfid() {
  halpp::Pn532::init_default(halpp::Pn532::I2C_ADDRESS_DEFAULT, GPIO_NUM_3, GPIO_NUM_4)
      .log_error("screenie_hardware", "Failed to init default PN532");
  auto& pn532 = halpp::Pn532::default_instance();

  pn532.set_on_tag_callback(on_tag_callback);

  std::array<uint8_t, 4> firmware_version;
  if (EspError err = pn532.get_firmware_version(firmware_version)) {
    err.log("screenie_hardware", "Failed to get PN532 firmware version");
  } else {
    ESP_LOGI("screenie_hardware", "Found PN5%X Firmware v%d.%d (Support Mask: 0x%02X)",
             firmware_version[0], firmware_version[1], firmware_version[2], firmware_version[3]);
  }

  // Initiate the very first hardware scan
  pn532.start_passive_target_read();
}

void init_screenie_hardware() {
  NvsStore::init_flash().log_error("screenie_hardware", "Failed to init NVS flash");
  halpp::LedStrip::init_default({
                                    .gpio_num = halpp::config::IndicatorLed::PIN_RGB,
                                    .color_fmt = LED_STRIP_COLOR_COMPONENT_FMT_RGB,
                                    .auto_refresh = true,
                                })
      .log_error("screenie_hardware", "LedStrip init");
  start_led_strip_test();
  halpp::Passive::Config buzzer_config = {.gpio_num = halpp::config::Buzzer::PIN_PWM};
  halpp::Passive::init_default(buzzer_config).log_error("screenie_hardware", "Passive Buzzer init");

  setup_rfid();

  main_loop.push_func(
      [](void*) { halpp::Passive::default_instance().play(halpp::beeps::acknowledge); });
}
