#include "gpio_relay.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace blackbox::mitigation {

GPIORelay::GPIORelay(int pin_number) : pin_number_(pin_number) {}

void GPIORelay::trigger_alarm(bool enable) {
    if (pin_number_ < 0) {
        std::cerr << "[GPIO Relay] Invalid GPIO pin number: " << pin_number_ << std::endl;
        return;
    }

    const std::filesystem::path sysfs_base("/sys/class/gpio");
    std::error_code ec;
    if (!std::filesystem::exists(sysfs_base, ec) || ec) {
        std::cerr << "[GPIO Relay] Pin " << pin_number_
                  << " unavailable (no /sys/class/gpio or /dev/gpiochip* on this host); requested state="
                  << (enable ? "ON" : "OFF") << " not physically actuated." << std::endl;
        return;
    }

    const std::filesystem::path pin_dir = sysfs_base / ("gpio" + std::to_string(pin_number_));
    if (!std::filesystem::exists(pin_dir, ec) || ec) {
        std::ofstream exp(sysfs_base / "export");
        if (!exp.is_open()) {
            std::cerr << "[GPIO Relay] Pin " << pin_number_
                      << " export failed (insufficient permissions); requested state="
                      << (enable ? "ON" : "OFF") << " not physically actuated." << std::endl;
            return;
        }
        exp << pin_number_;
        exp.flush();
    }

    std::ofstream dir(pin_dir / "direction");
    if (!dir.is_open()) {
        std::cerr << "[GPIO Relay] Pin " << pin_number_
                  << " direction unavailable; requested state="
                  << (enable ? "ON" : "OFF") << " not physically actuated." << std::endl;
        return;
    }
    dir << "out";
    dir.flush();

    std::ofstream val(pin_dir / "value");
    if (!val.is_open()) {
        std::cerr << "[GPIO Relay] Pin " << pin_number_
                  << " value write unavailable; requested state="
                  << (enable ? "ON" : "OFF") << " not physically actuated." << std::endl;
        return;
    }
    val << (enable ? "1" : "0");
    val.flush();
    std::cout << "[GPIO Relay] Pin " << pin_number_
              << (enable ? " -> HIGH [ON]" : " -> LOW [OFF]") << std::endl;
}

} // namespace blackbox::mitigation