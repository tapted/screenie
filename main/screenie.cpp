#include <driver/gpio.h>

#include "espbase/boot/check_crash_loop.hpp"
#include "espbase/boot/delayed_pm_enable.hpp"
#include "espbase/boot/network_logger.hpp"
#include "espbase/boot/ota_rollback_watchdog.hpp"
#include "espbase/main_loop.hpp"
#include "halpp/config.hpp"
#include "screenie_display.hpp"
#include "screenie_hardware.hpp"
#include "screenie_network.hpp"
#include "screenie_sensors.hpp"

static constexpr const char TAG[] = "screenie";

extern size_t system_diagnostic_free_iram_at_boot;

extern "C" void app_main(void) {
  if constexpr (halpp::config::Buzzer::PIN_PWM != GPIO_NUM_NC) {
    gpio_reset_pin(halpp::config::Buzzer::PIN_PWM);
    gpio_set_level(halpp::config::Buzzer::PIN_PWM, 0);
    gpio_set_direction(halpp::config::Buzzer::PIN_PWM, GPIO_MODE_OUTPUT);
  }

  check_crash_loop();
  system_diagnostic_free_iram_at_boot = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  initialize_network_logger(4096, false);
  delayed_pm_enable({
      .pin_boot = halpp::config::System::PIN_BOOT,
      .on_mode_changed =
          [](PmMode mode) {
            main_loop.push_func(
                [](void* arg) {
                  auto m = static_cast<PmMode>(reinterpret_cast<uintptr_t>(arg));
                  set_display_pm_mode(m);
                  if (m != PmMode::BootWindow) {
                    register_boot_button_handler();
                  }
                },
                reinterpret_cast<void*>(static_cast<uintptr_t>(mode)));
          },
  });
  start_ota_rollback_watchdog(2);

  init_screenie_display();
  install_screenie_sensors();

  network.time_sync_callback = [](struct timeval*) {
    startup_gate_passed("NTP Time Synced");
    publish_screenie_sensors(true);
    network.time_sync_callback = nullptr;
  };

  // Wifi logs are super verbose.
  esp_log_level_set("wifi", ESP_LOG_WARN);
  esp_log_level_set("wifi_init", ESP_LOG_WARN);
  network.start();

  ESP_LOGI(TAG, "Starting main loop...");
  main_loop.run_forever();
}