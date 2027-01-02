#include "mqtt_service.hpp"
#include "mqtt_client.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <fcntl.h>
#include <fstream>
#include <mutex>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

#include "hw_info.hpp"
#include "job_queue.hpp"
#include "json_writer.hpp"
#include "system_info.hpp"
#include "thermal.hpp"
#include "titles.hpp"

namespace prospero {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

struct Settings {
    bool enabled = false;
    std::string url;
    std::string user;
    std::string password;
    std::string id;
};
std::mutex mu;
std::condition_variable changed;
Settings settings;
std::string config_path;
std::string runtime_state = "disabled";
std::string runtime_error;
std::string power_intent;
Clock::time_point power_intent_at;
uint64_t revision = 0;
// Do not schedule a background worker unless MQTT is explicitly enabled.
bool worker_scheduled = false;

std::string Prefix(const Settings &s) { return "prosperomgr/" + s.id; }
bool SafeId(const std::string &s) {
    return !s.empty() && s.size() <= 48 &&
        std::all_of(s.begin(), s.end(), [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
        });
}
std::string NewId() {
    auto ticks = std::chrono::system_clock::now().time_since_epoch().count();
    char b[48];
    std::snprintf(b, sizeof(b), "ps5-%llx-%x", static_cast<unsigned long long>(ticks),
                  static_cast<unsigned>(getpid()));
    return b;
}
bool ValidSettings(const Settings &s) {
    MqttEndpoint endpoint;
    return (s.url.empty() ? !s.enabled : ParseMqttEndpoint(s.url, &endpoint)) &&
        s.user.size() <= 255 && s.password.size() <= 1024 &&
        (s.password.empty() || !s.user.empty()) &&
        s.user.find('\0') == std::string::npos && s.password.find('\0') == std::string::npos;
}
bool Store(const Settings &s) {
    const auto body = JsonWriter().Bool("enabled", s.enabled).Str("url", s.url)
        .Str("username", s.user).Str("password", s.password).Str("id", s.id).Done();
    const auto tmp = config_path + ".tmp";
    (void)unlink(tmp.c_str());
    int fd = open(tmp.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (fd < 0) return false;
    bool ok = fchmod(fd, 0600) == 0;
    size_t offset = 0;
    while (ok && offset < body.size()) {
        auto n = write(fd, body.data() + offset, body.size() - offset);
        if (n <= 0) ok = false;
        else offset += static_cast<size_t>(n);
    }
    if (ok) ok = fsync(fd) == 0;
    if (close(fd) != 0) ok = false;
    if (ok) ok = rename(tmp.c_str(), config_path.c_str()) == 0;
    if (!ok) (void)unlink(tmp.c_str());
    return ok;
}
void SetRuntime(uint64_t rev, const std::string &state, const std::string &error = {}) {
    std::lock_guard<std::mutex> lock(mu);
    if (revision == rev) { runtime_state = state; runtime_error = error; }
}
bool Wait(uint64_t rev, std::chrono::milliseconds time) {
    std::unique_lock<std::mutex> lock(mu);
    changed.wait_for(lock, time, [rev] { return revision != rev || !power_intent.empty(); });
    return revision == rev;
}
std::string PopPowerIntent(uint64_t rev) {
    std::lock_guard<std::mutex> lock(mu);
    if (revision != rev) return "";
    std::string action;
    if (Clock::now() - power_intent_at < 3s) action = power_intent;
    power_intent.clear();
    return action;
}

struct Field {
    const char *key;
    const char *name;
    const char *topic;
    const char *unit;
    const char *device_class;
};
constexpr Field fields[] = {
    {"title_id", "Current title ID", "game", "", ""},
    {"cpu_c", "CPU temperature", "telemetry", "°C", "temperature"},
    {"soc_c", "SoC temperature", "telemetry", "°C", "temperature"},
    {"m2_c", "M.2 temperature", "telemetry", "°C", "temperature"},
    {"fan_percent", "Fan duty", "telemetry", "%", ""},
    {"cpu_load", "CPU load", "telemetry", "%", ""},
    {"cpu_mhz", "CPU frequency", "telemetry", "MHz", "frequency"},
    {"gpu_mhz", "GPU frequency", "telemetry", "MHz", "frequency"},
    {"ram_used_mb", "RAM used", "telemetry", "MB", "data_size"},
    {"ram_total_mb", "RAM total", "telemetry", "MB", "data_size"},
    {"firmware", "Firmware", "system", "", ""},
    {"model", "Model", "system", "", ""},
    {"storage_free_mb", "Internal storage free", "system", "MB", "data_size"},
    {"storage_total_mb", "Internal storage total", "system", "MB", "data_size"},
};
std::string Device(const Settings &s) {
    return JsonWriter().Raw("identifiers", JsonWriter::Array({JsonWriter::Quote(s.id)}))
        .Str("name", "PS5 Prospero").Str("manufacturer", "Sony")
        .Str("model", "PlayStation 5").Str("sw_version", kVersion).Done();
}
bool Discover(MqttClient &client, const Settings &s) {
    const auto prefix = Prefix(s);
    const auto device = Device(s);
    // Connectivity is NOT an electrical power sensor: offline can be network loss,
    // a crashed/stopped payload, rest mode or actual full shutdown.
    auto online = JsonWriter().Str("name", "Prospero connectivity")
        .Str("unique_id", s.id + "_connectivity").Str("device_class", "connectivity")
        .Str("state_topic", prefix + "/availability")
        .Str("payload_on", "online").Str("payload_off", "offline")
        .Raw("device", device).Done();
    if (!client.Publish("homeassistant/binary_sensor/" + s.id + "/connectivity/config", online)) return false;
    for (const auto &field : fields) {
        JsonWriter config;
        config.Str("name", field.name).Str("unique_id", s.id + "_" + field.key)
            .Str("state_topic", prefix + "/" + field.topic)
            .Str("value_template", std::string("{{ value_json.") + field.key + " }}")
            .Str("availability_topic", prefix + "/availability")
            .Raw("device", device);
        if (*field.unit) config.Str("unit_of_measurement", field.unit).Str("state_class", "measurement");
        if (*field.device_class) config.Str("device_class", field.device_class);
        if (!client.Publish("homeassistant/sensor/" + s.id + "/" + field.key + "/config", config.Done())) return false;
    }
    return true;
}
void Numeric(JsonWriter &j, const std::string &key, long long value) {
    if (value < 0) j.Raw(key, "null");
    else j.Int(key, value);
}
bool Telemetry(MqttClient &client, const std::string &prefix) {
    auto thermal = GetThermalInfo();
    auto hw = ReadHwInfo();
    JsonWriter j;
    Numeric(j, "cpu_c", thermal.cpu_c);
    Numeric(j, "soc_c", thermal.soc_c);
    Numeric(j, "m2_c", thermal.m2_c);
    Numeric(j, "fan_percent", thermal.fan_duty_percent);
    Numeric(j, "cpu_load", hw.load_percent);
    Numeric(j, "cpu_mhz", hw.cpu_mhz);
    Numeric(j, "gpu_mhz", hw.gpu_mhz);
    Numeric(j, "ram_used_mb", hw.ram_used_mb);
    Numeric(j, "ram_total_mb", hw.ram_total_mb);
    return client.Publish(prefix + "/telemetry", j.Done());
}
bool System(MqttClient &client, const std::string &prefix) {
    auto system = ReadSystemInfo();
    JsonWriter j;
    j.Str("firmware", system.firmware).Str("model", system.model);
    long long total = -1, free = -1;
    // Prefer the user/game storage partition, avoid summing overlapping mounts.
    for (const auto &volume : system.storage) {
        if ((volume.kind == "internal" || volume.kind == "user") &&
            volume.total_bytes && (total < 0 || volume.kind == "user")) {
            total = volume.total_bytes / (1024 * 1024);
            free = volume.free_bytes / (1024 * 1024);
            if (volume.kind == "user") break;
        }
    }
    Numeric(j, "storage_total_mb", total);
    Numeric(j, "storage_free_mb", free);
    return client.Publish(prefix + "/system", j.Done());
}
void Loop() {
    unsigned backoff = 2;
    for (;;) {
        Settings s;
        uint64_t rev;
        {
            std::unique_lock<std::mutex> lock(mu);
            changed.wait(lock, [] { return settings.enabled; });
            s = settings;
            rev = revision;
        }
        MqttEndpoint endpoint;
        if (!ParseMqttEndpoint(s.url, &endpoint)) {
            SetRuntime(rev, "error", "Invalid MQTT broker URL");
            Wait(rev, 5s);
            continue;
        }
        MqttClient client;
        const auto prefix = Prefix(s);
        SetRuntime(rev, "connecting");
        bool ok = client.Connect(endpoint, s.id, s.user, s.password, prefix + "/availability");
        // A user may disable MQTT while a connection attempt is in progress.
        // Do not publish discovery or online for a superseded configuration.
        if (!Wait(rev, 0ms)) {
            client.Close(ok);
            backoff = 2;
            continue;
        }
        if (ok) ok = Discover(client, s) && client.Publish(prefix + "/availability", "online");
        if (ok) {
            SetRuntime(rev, "connected");
            backoff = 2;
            auto next_heartbeat = Clock::time_point::min();
            auto next_thermal = next_heartbeat;
            auto next_system = next_heartbeat;
            auto next_game = next_heartbeat;
            std::string previous_title;
            bool first_title = true;
            while (ok) {
                auto action = PopPowerIntent(rev);
                if (!action.empty()) ok = client.Publish(prefix + "/power_request", action, false);
                auto now = Clock::now();
                if (ok && now >= next_heartbeat) {
                    ok = client.Ping() && client.Publish(prefix + "/heartbeat",
                        std::to_string(std::chrono::duration_cast<std::chrono::seconds>(
                            std::chrono::system_clock::now().time_since_epoch()).count()), false);
                    next_heartbeat = now + 5s;
                }
                if (ok && now >= next_game) {
                    auto title = GetRunningTitleId();
                    if (first_title || title != previous_title) {
                        ok = client.Publish(prefix + "/game", JsonWriter().Str("title_id", title).Done());
                        if (ok) { previous_title = title; first_title = false; }
                    }
                    next_game = now + 5s;
                }
                if (ok && now >= next_thermal) {
                    ok = Telemetry(client, prefix);
                    next_thermal = now + 15s;
                }
                if (ok && now >= next_system) {
                    ok = System(client, prefix);
                    next_system = now + 60s;
                }
                if (!Wait(rev, 250ms)) {
                    // Publish offline before a graceful disconnect. If it fails,
                    // close without DISCONNECT so a reachable broker emits the will.
                    bool sent = client.Publish(prefix + "/availability", "offline");
                    client.Close(sent);
                    ok = true;
                    break;
                }
            }
        }
        if (!ok) {
            SetRuntime(rev, "retrying", client.Error().empty() ? "MQTT connection lost" : client.Error());
            client.Close();
            // Backoff caps at 30 seconds. Stale power intent does not wake the retry loop.
            std::unique_lock<std::mutex> lock(mu);
            changed.wait_for(lock, std::chrono::seconds(backoff), [rev] { return revision != rev; });
            backoff = std::min(30u, backoff * 2);
        }
    }
}
// The caller must not hold mu. Reserve the single worker under the lock,
// then start it outside the lock. The worker waits when MQTT is disabled.
void StartWorkerIfEnabled() {
    {
        std::lock_guard<std::mutex> lock(mu);
        if (!settings.enabled || worker_scheduled) return;
        worker_scheduled = true;
    }
    StartBackgroundThread(Loop);
}
} // namespace

void InitializeMqtt(const Config &cfg) {
    config_path = cfg.root_dir + "/mqtt.json";
    std::ifstream file(config_path, std::ios::binary);
    if (file) {
        (void)chmod(config_path.c_str(), 0600);
        std::string data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        if (data.size() <= 8192) {
            settings.enabled = JsonExtractBool(data, "enabled", false);
            settings.url = JsonExtractString(data, "url");
            settings.user = JsonExtractString(data, "username");
            settings.password = JsonExtractString(data, "password");
            settings.id = JsonExtractString(data, "id");
            if (!ValidSettings(settings) || !SafeId(settings.id)) {
                settings = Settings{};
                runtime_error = "Invalid saved MQTT settings";
            }
        }
    }
    runtime_state = settings.enabled ? "connecting" : "disabled";
    StartWorkerIfEnabled();
}

std::string MqttSettingsJson() {
    std::lock_guard<std::mutex> lock(mu);
    return JsonWriter().Bool("enabled", settings.enabled).Str("url", settings.url)
        .Str("username", settings.user).Bool("has_password", !settings.password.empty())
        .Str("device_id", settings.id).Str("state", runtime_state).Str("error", runtime_error).Done();
}
bool SaveMqttSettings(const std::string &body, std::string *error) {
    std::unique_lock<std::mutex> lock(mu);
    Settings next = settings;
    next.enabled = JsonExtractBool(body, "enabled", settings.enabled);
    next.url = JsonExtractString(body, "url");
    next.user = JsonExtractString(body, "username");
    if (JsonExtractBool(body, "replace_password", false))
        next.password = JsonExtractString(body, "password");
    if (next.user.empty()) next.password.clear();
    if (!ValidSettings(next)) {
        if (error) *error = "Use mqtt://host:port (TCP LAN only) and valid MQTT credentials";
        return false;
    }
    if (!SafeId(next.id)) next.id = NewId();
    if (!Store(next)) {
        if (error) *error = "Could not save MQTT settings";
        return false;
    }
    settings = std::move(next);
    ++revision;
    power_intent.clear();
    runtime_state = settings.enabled ? "connecting" : "disabled";
    runtime_error.clear();
    changed.notify_all();
    lock.unlock();
    StartWorkerIfEnabled();
    return true;
}
void MqttPowerRequested(const std::string &action) {
    std::lock_guard<std::mutex> lock(mu);
    if (!settings.enabled || runtime_state != "connected") return;
    power_intent = action;
    power_intent_at = Clock::now();
    changed.notify_all();
}
} // namespace prospero
