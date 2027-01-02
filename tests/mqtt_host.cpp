#include <cassert>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <sys/stat.h>
#include "mqtt_client.hpp"
#include "mqtt_service.hpp"
#include "hw_info.hpp"
#include "system_info.hpp"
#include "thermal.hpp"
#include "titles.hpp"

using namespace prospero;
using namespace std::chrono_literals;

// Only the PS5-specific read-only hardware functions are mocked; the real MQTT
// service, config persistence, wire encoder and JSON writer run unchanged.
namespace prospero {
std::atomic<int> mqtt_workers{0};
void StartBackgroundThread(std::function<void()> fn) { ++mqtt_workers; std::thread(std::move(fn)).detach(); }
std::string GetRunningTitleId() { return "PPSA00001"; }
ThermalInfo GetThermalInfo() { ThermalInfo t; t.cpu_c = 53; t.soc_c = 60; t.fan_duty_percent = 37; return t; }
HwInfo ReadHwInfo() { HwInfo h; h.load_percent = 29; h.cpu_mhz = 3200; h.gpu_mhz = 1800; h.ram_used_mb = 6000; h.ram_total_mb = 16000; return h; }
SystemInfo ReadSystemInfo() { SystemInfo s; s.firmware = "test"; s.model = "PS5"; return s; }
}

int main(int argc, char **argv) {
    assert(argc == 3 || (argc == 4 && std::string(argv[3]) == "cancel"));
    MqttEndpoint endpoint;
    assert(ParseMqttEndpoint("mqtt://127.0.0.1", &endpoint) && endpoint.port == 1883);
    assert(ParseMqttEndpoint(argv[1], &endpoint));
    for (auto bad : {"mqtts://127.0.0.1", "mqtt://", "mqtt://host:0", "mqtt://host:65536", "mqtt://host:abc", "mqtt://user@host", "mqtt://host/path"})
        assert(!ParseMqttEndpoint(bad, &endpoint));

    Config cfg; cfg.root_dir = argv[2];
    InitializeMqtt(cfg);
    assert(MqttSettingsJson().find("\"enabled\":false") != std::string::npos);
    assert(mqtt_workers == 0);
    std::string err;
    const std::string disabled = std::string("{\"enabled\":false,\"url\":\"") + argv[1] +
        "\",\"username\":\"test-user\",\"replace_password\":true,\"password\":\"test-password\"}";
    assert(SaveMqttSettings(disabled, &err));
    assert(mqtt_workers == 0);
    assert(MqttSettingsJson().find("\"has_password\":true") != std::string::npos);
    assert(!SaveMqttSettings("{\"enabled\":true,\"url\":\"https://invalid\"}", &err));
    std::string body = std::string("{\"enabled\":true,\"url\":\"") + argv[1] +
        "\",\"username\":\"test-user\",\"replace_password\":true,\"password\":\"test-password\"}";
    assert(SaveMqttSettings(body, &err));
    assert(mqtt_workers == 1);
    assert(MqttSettingsJson().find("test-password") == std::string::npos);
    struct stat st{};
    assert(stat((cfg.root_dir + "/mqtt.json").c_str(), &st) == 0);
    assert((st.st_mode & 0777) == 0600);
    if (argc == 4) {
        // The broker signals that CONNECT reached it, then withholds CONNACK.
        // Disable in that window and verify the obsolete connection never
        // publishes discovery/online after the acknowledgement arrives.
        const auto seen = cfg.root_dir + "/connect-seen";
        for (int i = 0; i < 100 && !std::ifstream(seen); ++i)
            std::this_thread::sleep_for(20ms);
        assert(std::ifstream(seen));
        assert(SaveMqttSettings(disabled, &err));
        assert(mqtt_workers == 1);
        assert(MqttSettingsJson().find("\"state\":\"disabled\"") != std::string::npos);
        std::ofstream(cfg.root_dir + "/disabled").put('1');
        std::this_thread::sleep_for(1500ms);
        std::_Exit(0);
    }
    for (int i = 0; i < 100 && MqttSettingsJson().find("\"state\":\"connected\"") == std::string::npos; i++)
        std::this_thread::sleep_for(50ms);
    assert(MqttSettingsJson().find("\"state\":\"connected\"") != std::string::npos);
    std::this_thread::sleep_for(500ms);
    MqttPowerRequested("shutdown");
    std::this_thread::sleep_for(500ms);
    assert(SaveMqttSettings(std::string("{\"enabled\":false,\"url\":\"") + argv[1] +
        "\",\"username\":\"test-user\",\"replace_password\":false}", &err));
    assert(MqttSettingsJson().find("\"state\":\"disabled\"") != std::string::npos);
    assert(mqtt_workers == 1);
    assert(MqttSettingsJson().find("\"has_password\":true") != std::string::npos);
    std::this_thread::sleep_for(500ms);
    // The production worker is process-lifetime. Exit without running global destructors.
    std::_Exit(0);
}
