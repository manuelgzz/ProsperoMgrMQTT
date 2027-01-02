#!/usr/bin/env python3
"""Exercise the real publisher against a local MQTT 3.1.1 protocol test broker."""
import json
import pathlib
import socket
import subprocess
import tempfile
import time

ROOT = pathlib.Path(__file__).resolve().parents[1]

def read_exact(conn, size):
    out = bytearray()
    while len(out) < size:
        chunk = conn.recv(size - len(out))
        if not chunk:
            raise EOFError("connection closed before complete packet")
        out += chunk
    return bytes(out)

def packet(conn):
    header = read_exact(conn, 1)[0]
    length = 0
    for i in range(4):
        byte = read_exact(conn, 1)[0]
        length += (byte & 127) * 128 ** i
        if not byte & 128:
            return header, read_exact(conn, length)
    raise AssertionError("invalid remaining length")

def strings(data):
    while data:
        size = int.from_bytes(data[:2], "big")
        assert len(data) >= 2 + size
        yield data[2:2 + size].decode()
        data = data[2 + size:]

def test():
    with tempfile.TemporaryDirectory() as tmp:
        binary = pathlib.Path(tmp) / "mqtt-test"
        src = ROOT / "source/backend"
        subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-pthread",
                        "-I", str(src / "include"), str(ROOT / "tests/mqtt_host.cpp"),
                        *[str(src / "src" / name) for name in
                          ("mqtt_client.cpp", "mqtt_service.cpp", "json_writer.cpp")],
                        "-o", str(binary)], check=True)
        with socket.socket() as server:
            server.bind(("127.0.0.1", 0))
            server.listen()
            server.settimeout(10)
            app = subprocess.Popen([str(binary), f"mqtt://127.0.0.1:{server.getsockname()[1]}", tmp])
            try:
                conn, _ = server.accept()
                with conn:
                    conn.settimeout(8)
                    header, data = packet(conn)
                    assert header == 0x10 and data[:7] == b"\x00\x04MQTT\x04"
                    assert data[7] == 0xE6 and data[8:10] == b"\x00\x0f"
                    client_id, will_topic, will, username, password = strings(data[10:])
                    assert client_id.startswith("ps5-") and will_topic == f"prosperomgr/{client_id}/availability"
                    assert (will, username, password) == ("offline", "test-user", "test-password")
                    conn.sendall(b"\x20\x02\x00\x00")
                    messages = {}
                    while True:
                        header, data = packet(conn)
                        if header == 0xC0:
                            assert not data
                            conn.sendall(b"\xd0\x00")
                        elif header in (0x31, 0x30):
                            n = int.from_bytes(data[:2], "big")
                            topic = data[2:2+n].decode()
                            payload = data[2+n:].decode()
                            messages.setdefault(topic, []).append((header, payload))
                        elif header == 0xE0:
                            assert not data
                            break
                        else:
                            raise AssertionError(f"unexpected packet {header:#x}")
                prefix = f"prosperomgr/{client_id}"
                discovery = {k: json.loads(v[-1][1]) for k, v in messages.items() if k.startswith("homeassistant/")}
                assert len(discovery) == 15
                assert all(v["device"]["identifiers"] == [client_id] for v in discovery.values())
                assert messages[will_topic] == [(0x31, "online"), (0x31, "offline")]
                assert messages[prefix + "/power_request"] == [(0x30, "shutdown")]
                assert json.loads(messages[prefix + "/game"][0][1])["title_id"] == "PPSA00001"
                telemetry = json.loads(messages[prefix + "/telemetry"][0][1])
                assert telemetry["cpu_c"] == 53 and telemetry["m2_c"] is None
                assert app.wait(timeout=5) == 0
            finally:
                if app.poll() is None:
                    app.kill()
                    app.wait()
        # Second independent process: interrupt a CONNECT before the broker's
        # acknowledgement, ensuring obsolete settings cannot advertise a device.
        with tempfile.TemporaryDirectory() as config, socket.socket() as server:
            server.bind(("127.0.0.1", 0))
            server.listen()
            server.settimeout(10)
            app = subprocess.Popen([str(binary), f"mqtt://127.0.0.1:{server.getsockname()[1]}", config, "cancel"])
            try:
                conn, _ = server.accept()
                with conn:
                    conn.settimeout(5)
                    assert packet(conn)[0] == 0x10
                    root = pathlib.Path(config)
                    (root / "connect-seen").touch()
                    deadline = time.monotonic() + 2
                    while not (root / "disabled").exists() and time.monotonic() < deadline:
                        time.sleep(.01)
                    assert (root / "disabled").exists()
                    conn.sendall(b"\x20\x02\x00\x00")
                    assert packet(conn) == (0xE0, b""), "superseded CONNECT must not publish"
                assert app.wait(timeout=5) == 0
            finally:
                if app.poll() is None:
                    app.kill()
                    app.wait()
    print("MQTT host integration passed (disabled startup, CONNECT auth, retained discovery/LWT, telemetry, secret masking, graceful disable, cancellation)")

if __name__ == "__main__":
    test()
