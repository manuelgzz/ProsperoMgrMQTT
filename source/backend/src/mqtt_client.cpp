#include "mqtt_client.hpp"

#include <cerrno>
#include <cctype>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace prospero {
namespace {
using Bytes = std::vector<uint8_t>;
void Word(Bytes &b, unsigned n) { b.push_back(n >> 8); b.push_back(n & 255); }
bool String(Bytes &b, const std::string &s) {
    if (s.size() > 65535) return false;
    Word(b, s.size());
    b.insert(b.end(), s.begin(), s.end());
    return true;
}
constexpr int kTimeoutMs = 3000;
constexpr size_t kMaxIncoming = 4096;
}

bool ParseMqttEndpoint(const std::string &url, MqttEndpoint *out) {
    if (!out || url.rfind("mqtt://", 0) != 0) return false;
    auto host = url.substr(7);
    if (host.empty() || host.size() > 255) return false;
    uint16_t port = 1883;
    auto colon = host.find(':');
    if (colon != std::string::npos) {
        auto value = host.substr(colon + 1);
        if (value.empty() || value.size() > 5) return false;
        unsigned parsed = 0;
        for (unsigned char c : value) {
            if (!std::isdigit(c)) return false;
            parsed = parsed * 10 + c - '0';
        }
        if (!parsed || parsed > 65535) return false;
        port = static_cast<uint16_t>(parsed);
        host.resize(colon);
    }
    if (host.empty()) return false;
    for (unsigned char c : host)
        if (!(std::isalnum(c) || c == '.' || c == '-')) return false;
    *out = {host, port};
    return true;
}

MqttClient::~MqttClient() { Close(); }
bool MqttClient::Fail(const char *message) { error_ = message; return false; }

bool MqttClient::Send(const uint8_t *data, size_t size) {
    while (size) {
#ifdef MSG_NOSIGNAL
        auto n = send(fd_, data, size, MSG_NOSIGNAL);
#else
        auto n = send(fd_, data, size, 0);
#endif
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return Fail("MQTT socket write failed");
        data += n;
        size -= static_cast<size_t>(n);
    }
    return true;
}
bool MqttClient::Read(uint8_t *data, size_t size) {
    while (size) {
        auto n = recv(fd_, data, size, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return Fail("MQTT socket read timed out or closed");
        data += n;
        size -= static_cast<size_t>(n);
    }
    return true;
}

bool MqttClient::Packet(uint8_t header, const Bytes &body) {
    if (fd_ < 0 || body.size() > 65536) return Fail("MQTT packet unavailable or too large");
    Bytes packet{header};
    size_t n = body.size();
    do {
        uint8_t digit = n % 128;
        n /= 128;
        packet.push_back(digit | (n ? 128 : 0));
    } while (n);
    packet.insert(packet.end(), body.begin(), body.end());
    return Send(packet.data(), packet.size());
}
bool MqttClient::Receive(uint8_t expected_header, Bytes *body) {
    uint8_t header;
    if (!Read(&header, 1)) return false;
    if (header != expected_header) return Fail("Unexpected MQTT control packet");
    size_t len = 0, multiplier = 1;
    for (int i = 0; i < 4; ++i) {
        uint8_t digit;
        if (!Read(&digit, 1)) return false;
        len += (digit & 127) * multiplier;
        if (len > kMaxIncoming) return Fail("MQTT response exceeds limit");
        if (!(digit & 128)) {
            body->resize(len);
            return len == 0 || Read(body->data(), len);
        }
        multiplier *= 128;
    }
    return Fail("Malformed MQTT response");
}

bool MqttClient::Connect(const MqttEndpoint &ep, const std::string &id,
                         const std::string &user, const std::string &password,
                         const std::string &will_topic) {
    Close();
    error_.clear();
    if (id.empty() || will_topic.empty() || (user.empty() && !password.empty()))
        return Fail("Invalid MQTT connection configuration");
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo *addresses = nullptr;
    if (getaddrinfo(ep.host.c_str(), std::to_string(ep.port).c_str(), &hints, &addresses) != 0)
        return Fail("MQTT broker name resolution failed");
    for (auto *a = addresses; a; a = a->ai_next) {
        int fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd < 0) continue;
#ifdef SO_NOSIGPIPE
        int one = 1;
        (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
        int flags = fcntl(fd, F_GETFL, 0);
        if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) { close(fd); continue; }
        int rc = connect(fd, a->ai_addr, a->ai_addrlen);
        if (rc < 0 && errno == EINPROGRESS) {
            pollfd p{fd, POLLOUT, 0};
            int ready = poll(&p, 1, kTimeoutMs);
            int err = 0;
            socklen_t errlen = sizeof(err);
            rc = ready > 0 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &errlen) == 0 && !err ? 0 : -1;
        }
        if (rc != 0 || fcntl(fd, F_SETFL, flags) < 0) { close(fd); continue; }
        timeval timeout{3, 0};
        if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0 ||
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) < 0) { close(fd); continue; }
        fd_ = fd;
        break;
    }
    freeaddrinfo(addresses);
    if (fd_ < 0) return Fail("MQTT broker connection failed");
    Bytes body;
    String(body, "MQTT");
    body.push_back(4);  // protocol level 3.1.1
    uint8_t flags = 0x26; // clean session, retained will, QoS 0
    if (!user.empty()) flags |= 0x80;
    if (!password.empty()) flags |= 0x40;
    body.push_back(flags);
    Word(body, 15);  // keepalive seconds
    if (!String(body, id) || !String(body, will_topic) || !String(body, "offline") ||
        (!user.empty() && !String(body, user)) || (!password.empty() && !String(body, password))) {
        Close(); return Fail("MQTT connection field too long");
    }
    Bytes ack;
    if (!Packet(0x10, body) || !Receive(0x20, &ack)) { Close(); return false; }
    if (ack.size() != 2 || ack[0] != 0 || ack[1] != 0) {
        Close(); return Fail("MQTT broker refused connection (check credentials or permissions)");
    }
    return true;
}
bool MqttClient::Publish(const std::string &topic, const std::string &payload, bool retain) {
    if (topic.empty() || topic.find_first_of("+#") != std::string::npos)
        return Fail("Invalid MQTT publish topic");
    Bytes body;
    if (!String(body, topic)) return Fail("MQTT topic too long");
    body.insert(body.end(), payload.begin(), payload.end());
    return Packet(retain ? 0x31 : 0x30, body);
}
bool MqttClient::Ping() {
    Bytes response;
    return Packet(0xc0, {}) && Receive(0xd0, &response) && response.empty();
}
void MqttClient::Close(bool graceful) {
    if (fd_ < 0) return;
    if (graceful) (void)Packet(0xe0, {});
    close(fd_);
    fd_ = -1;
}
} // namespace prospero
