# ProsperoMgrMQTT — MQTT / Home Assistant (development)

This fork adds optional outbound MQTT telemetry to Prospero Manager. It does not
modify Sony Remote Play or require another installed payload.

## Setup
1. Deploy the fork's ProsperoMgr ELF once a PS5-compatible build is available.
2. Open Settings → General → MQTT / Home Assistant in Prospero.
3. Enter a broker URL such as `mqtt://192.168.1.10:1883`, plus the broker
   username and password if required. These can be saved while MQTT is disabled.
   Enable MQTT and save again when ready to connect.
4. Confirm the displayed connection state and enable MQTT Discovery in Home Assistant.

This initial version supports MQTT 3.1.1 over IPv4 TCP with DNS names or IPs.
TLS, MQTT commands, and other broker transports are not implemented. Use an
isolated trusted LAN and a dedicated broker account; do not expose Prospero or
the broker to the Internet. Credentials are stored on the console in
`/data/ProsperoMgr/mqtt.json` with mode 0600, in plaintext (not an encrypted
credential vault). The settings read API does not return the password. Prospero's
existing privileged file-management features can still access local files.
No passwords are hardcoded.

The module is disabled by default and does not schedule a background MQTT
worker until it is explicitly enabled (or a previously enabled configuration is
read at startup). After the worker has been scheduled it waits while disabled.
It does not connect to a broker until enabled. It retries with bounded
exponential delays, sends a keepalive, publishes retained discovery records,
and preserves its device identifier across relaunches. Disabling the module
publishes offline before a graceful disconnect if possible.

## Topics
The device ID is assigned when saving MQTT for the first time and stored with its
configuration. Topic prefix: `prosperomgr/<device-id>`.

- `availability`: retained `online` / `offline`; MQTT retained Last Will is offline.
- `heartbeat`: Unix epoch in seconds, non-retained, about every five seconds.
- `game`: retained JSON with `title_id`, checked every five seconds.
- `telemetry`: retained JSON (CPU/SoC/M.2, fan, CPU load, clocks, RAM), about every 15 seconds.
- `system`: retained JSON (model, firmware, storage free/total MB), about every 60 seconds.
- `power_request`: non-retained best-effort event for shutdown/reboot/standby
  requested **through Prospero**. This is not proof that the operation completed.

Home Assistant receives discovery records for one binary connectivity sensor and
14 telemetry sensors. Unknown hardware readings publish JSON null instead of
fabricating zero. Discovery prefix is `homeassistant`; allow broker ACLs for that
device's config topics and its own topic prefix. No MQTT command subscriptions
exist.

## Power detection caveat
The connectivity sensor measures the Prospero process and network connection.
An offline Last Will can mean rest mode, full shutdown, a crash, or network
loss. The stock PS5 power menu does not yet have a verified shutdown hook in
this fork. Do not treat every offline event as physical power-off. Combine
with PS5 MQTT or a power meter until dedicated real-console tests are complete.

## Updater
This branch uses fork-only release URLs, distinct pending update storage, and
opt-in auto-updates to avoid replacing the MQTT build with upstream's ELF.
There is no PS5 binary release associated with this development commit until
cross-compilation and validation are complete.

## Validation
Run `python3 tests/test_mqtt_host.py` on Linux with g++ and Python 3. The test
uses an ephemeral local protocol broker and mocks only PS5-specific hardware
reads. It checks configuration persistence, credential hiding, CONNECT,
retained discovery and Last Will registration, telemetry, PING, power intent,
graceful disabling, and cancellation of an in-flight connection when settings
are disabled before the broker acknowledges CONNECT. The test also checks that
saving a disabled configuration starts no worker. It does not emulate a PS5
or prove that a physical shutdown generates an event.

Remaining validation: cross-compile against the PS5 payload SDK, verify frontend
build, test a real Mosquitto broker and Home Assistant discovery, and compare
normal shutdown/rest/resume, network loss and broker loss on an actual PS5.

The MQTT settings have native Spanish and English labels. The other existing
locale dictionaries preserve all their prior translations and use English
for the newly introduced MQTT settings until translated. The locale key
parity check covers all 17 dictionaries.

### Stability branch

The MQTT-only changes are based on Prospero Manager 1.2.2. The existing
settings section still uses explicit Save to apply the enable switch and
credentials. An unreachable broker does not block normal UI startup. Host
validation is not evidence of an installable PS5 binary or successful on-console
execution. No new inbound MQTT commands or console-loader behavior are introduced.
