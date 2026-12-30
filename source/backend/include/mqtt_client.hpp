#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace prospero {
struct MqttEndpoint {
    std::string host;
    uint16_t port = 1883;
};
// MQTT 3.1.1, TCP (local network), publisher-only, QoS 0.
bool ParseMqttEndpoint(const std::string &url, MqttEndpoint *out);
class MqttClient {
  public:
    MqttClient() = default;
    ~MqttClient();
    MqttClient(const MqttClient &) = delete;
    MqttClient &operator=(const MqttClient &) = delete;
    bool Connect(const MqttEndpoint &, const std::string &client_id,
                 const std::string &user, const std::string &password, const std::string &will_topic);
    bool Publish(const std::string &topic, const std::string &payload, bool retain = true);
    bool Ping();
    void Close(bool graceful = false);
    const std::string &Error() const { return error_; }
  private:
    int fd_ = -1;
    std::string error_;
    bool Packet(uint8_t header, const std::vector<uint8_t> &body);
    bool Receive(uint8_t expected_header, std::vector<uint8_t> *body);
    bool Send(const uint8_t *, size_t);
    bool Read(uint8_t *, size_t);
    bool Fail(const char *message);
};
} // namespace prospero
