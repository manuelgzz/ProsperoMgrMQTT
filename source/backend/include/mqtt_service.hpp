#pragma once
#include <string>
#include "config.hpp"

namespace prospero {
// Optional publisher; no remote control subscriptions.
void InitializeMqtt(const Config &cfg);
std::string MqttSettingsJson();
bool SaveMqttSettings(const std::string &body, std::string *error);
// Best-effort intent for power requests initiated by Prospero itself, not a
// confirmation of system power-off nor a hook for the DualSense power menu.
void MqttPowerRequested(const std::string &action);
} // namespace prospero
