# EventLogger

A lightweight event logger for Arduino projects. `EventLogger` stores recent events in a fixed-size ring buffer, writes them to `Serial`, and can notify a callback whenever a new event is logged.

## Features

- Fixed-size ring buffer with configurable capacity
- Optional ESP32 PSRAM-backed event storage with internal-RAM fallback
- Events returned in chronological order, oldest first
- Monotonically increasing sequence numbers for every stored event
- Millisecond timestamps based on `millis()`
- Optional real-time timestamps from the system clock
- Optional ESP32 filesystem-backed persistent event logs with rotation
- `printf`-style formatted logging
- Optional live callback for WebSerial or other integrations
- Optional ESP32 web console with event history, live updates, and incoming commands
- Optional ESP32 heap monitor with low-memory and fragmentation warnings
- Optional WebSerial-compatible wrapper for existing sketches
- Global `eventLogger` instance included by the library

## Installation

### Arduino IDE

1. Download or clone this repository into your Arduino libraries directory.
2. Restart the Arduino IDE.
3. Include the library in your sketch:

```cpp
#include <EventLogger.h>
```

### PlatformIO

Copy the repository into `lib/EventLogger` or add it as a library dependency in `platformio.ini`.

## Quick start

```cpp
#include <Arduino.h>
#include <EventLogger.h>

void setup() {
    Serial.begin(115200);

    eventLogger.log("Device started");
    eventLogger.logf("Sensor value: %d", 42);

    for (const EventLogger::Event& event : eventLogger.getEvents()) {
        Serial.println(eventLogger.formatEvent(event));
    }
}

void loop() {
}
```

Calls to `log()` and `logf()` with enabled statuses are written to `Serial` and added to the buffer. When the buffer is full, the oldest event is overwritten.

## Persistent event logs (ESP32)

Persistence is disabled by default. Mount a filesystem first and keep it alive
until persistence is disabled or the logger is destroyed:

```cpp
#include <LittleFS.h>
#include <EventLogger.h>

void setup() {
    Serial.begin(115200);
    if (!LittleFS.begin()) {
        Serial.println("LittleFS mount failed");
        return;
    }
    // Keep an active file of at most 100 KiB and three older files.
    if (!eventLogger.enablePersistence(LittleFS, "/eventlog.txt", 100 * 1024, 3)) {
        Serial.println("Event log persistence unavailable");
    }
}
```

`enablePersistence(fs::FS& filesystem, const char* filename, size_t maxSize =
100 * 1024, uint16_t archiveCount = 1)` accepts a mounted ESP32 filesystem,
including LittleFS, SPIFFS, SD, or SD_MMC. It returns `false` for invalid
arguments, mutex allocation failure, or if the file cannot be opened. The path
must be absolute, and both the maximum size and archive count must be nonzero.
The filesystem must support append, remove, and rename. Parent directories must
already exist. The library never mounts or formats the filesystem. Configure
persistence before starting tasks that log concurrently.

Each enabled `log()` event is appended as a formatted text line. At the size
limit the active file becomes `eventlog.txt.old`; with multiple archives,
`.old.1`, `.old.2`, and so on contain progressively older files. At the next
rotation the oldest configured archive is deleted. Each file is bounded by
`maxSize`, including newline characters. An entry larger than the limit is not
written and is reported as an error. Existing archives outside the configured
range are not removed automatically when changing the archive count or path.

Files are opened and closed for each entry, rather than held open, so there is
no application-level buffer requiring a separate flush. The filesystem API does
not report close/flush errors or guarantee survival of sudden power loss.
Rotation involves multiple filesystem operations and is not atomic across a
reset. Writes are synchronous and can block logging; frequent writes can wear
flash. Do not log from an interrupt. Other code accessing the same files must
coordinate separately with the logger.

`getPersistenceErrorCount()` reports append and rotation failures since logger
construction; failures are also reported on `Serial` when available. A partial
write may leave a partial line. `disablePersistence()` stops file writes.
`clear()` only clears the RAM buffer; it does not delete persistent files.
Events logged before enabling persistence and web-only `webPrint*()` output are
not persisted. Event sequence numbers restart when the logger is constructed,
including after a device reset.

## ESP32 web console

The optional web console is available on ESP32 when the `ESPAsyncWebServer` library is installed and its header is available. On other platforms, or when the dependency is unavailable, `beginWeb()` returns `false` and web output is disabled. The library detects the dependency automatically; no feature macro is normally needed.

Register the routes on your async web server before starting it:

```cpp
#include <Arduino.h>
#include <WiFi.h>
#include <ESPAsyncWebServer.h>
#include <EventLogger.h>

AsyncWebServer server(80);

void handleCommand(const String& command) {
    if (command == "help") {
        eventLogger.webPrintln("Available command: help");
    }
}

void setup() {
    Serial.begin(115200);
    // Connect to Wi-Fi before starting the server.

    eventLogger.setCommandCallback(handleCommand);
    if (!eventLogger.beginWeb(&server)) {
        Serial.println("EventLogger web console is unavailable");
    }
    server.begin();

    eventLogger.log("Device started");
}

void loop() {
    eventLogger.loop(); // Reserved for compatibility; currently does nothing.
}
```

By default, the console is served at `/events`. The `basePath` argument can change this path; for example, `beginWeb(&server, "/events")` serves the console at `/events`.

| Endpoint | Method | Behavior |
| --- | --- | --- |
| `/events` | GET | Browser console showing buffered history and live events |
| `/events/history` | GET | Buffered events as a JSON array of formatted strings, oldest first |
| `/events/stream` | GET | Server-sent event stream for new log entries and web output |
| `/events/command` | POST | Sends the request body (or a `cmd` parameter) to the command callback |

The console shows event sequence numbers in a separate `Nr.` column. Web-only
output has no sequence number because it is not stored as an event.

History responses use a per-request snapshot and chunked JSON output instead
of assembling the entire JSON array in memory. On ESP32, snapshots prefer
PSRAM when enabled and available, with an internal-RAM fallback. No PSRAM is
required. Snapshots are released when the response is destroyed, including
after a disconnection. If snapshot allocation fails, the request returns
HTTP 503 and an error is logged.

The command callback runs synchronously. Incoming commands are trimmed and also recorded as `WebCommand: ...`. A command request returns HTTP 200 when a callback is registered and invoked, otherwise HTTP 400. `webPrint()` and `webPrintln()` each send one text entry to connected browser clients; neither adds it to the event buffer. `webClientCount()` reports the number of connected stream clients.

## API

### Logging

```cpp
void log(const String& message);
void logf(const char* format, ...);
void logf(Status status, const char* format, ...);
void logf(Status status, uint8_t indent, const char* format, ...);
bool setStatusEnabled(Status status, bool enabled);
```

`logf()` uses the same formatting rules as `printf`. The first overload logs with `INFO` status and indentation level `0`; the other overloads let you specify a status and, optionally, an indentation level. Formatted messages are stored as events and are limited to 95 characters; longer messages are truncated.

An optional module tag can be stored separately from the message:

```cpp
static const char* TAG = "WiFi";

LOGI(TAG, "Connected to %s", ssid);
LOGW(TAG, "Weak signal: %d dBm", rssi);
LOGE(TAG, "Connection failed: %d", error);
LOGD(TAG, "Retry %u", retries);
LOGV(TAG, "Received packet");
```

These macros follow the `ESP_LOGx(TAG, ...)` calling convention. Tags are retained as a separate event field, shown in serial and web output, and can be filtered in the web console. The tag is limited to 15 characters and is truncated if longer. Existing calls without a tag remain supported.

All statuses are enabled by default. `setStatusEnabled()` enables or disables an individual status; disabled statuses are discarded before they reach the ring buffer, serial output, live callback, or web stream. It returns `false` for an invalid status. For example:

```cpp
eventLogger.setStatusEnabled(EventLogger::Status::VERBOSE, false);
eventLogger.setStatusEnabled(EventLogger::Status::DEBUG, false);
eventLogger.setStatusEnabled(EventLogger::Status::WARN, false);
```

`Status::VERBOSE` is supported and appears as `VERB` in the fixed-width log output.
The web console has separate status checkboxes that only hide or show rows in the current browser view; they do not change the ring buffer or logger settings.

#### Indentation levels

Pass a status and indentation level to create hierarchical log output. Levels range from `0` (no indentation) to `4`; each level adds two spaces before the message. Values above `4` are capped at the maximum level.

```cpp
eventLogger.log("Network", EventLogger::Status::INFO, 0);
eventLogger.log("Connecting to Wi-Fi", EventLogger::Status::DEBUG, 1);
eventLogger.log("Connection failed", EventLogger::Status::WARN, 2);
eventLogger.logf(EventLogger::Status::INFO, 1, "Retry %d", 3);
```

The indentation is retained in each event and appears in serial output and in `formatEvent()` output. The `webPrint()` and `webPrintln()` methods accept the same status and indentation arguments; `webPrintf()` also supports a status and indentation level.

#### Convenience macros

The `LOG_OK`, `LOG_INFO`, `LOG_WARN`, `LOG_ERROR`, and `LOG_DEBUG` macros provide shorthand for buffered logging. Add `_AT` to specify an indentation level explicitly:

```cpp
LOG_INFO("Starting connection");
LOG_INFO_AT(1, "Connecting to Wi-Fi");
LOG_WARN_AT(2, "Retry %d", retryCount);
```

For ESP-IDF-style module tags, use `LOGI`, `LOGW`, `LOGE`, `LOGD`, and `LOGV` with a tag as the first argument, as shown above.

The matching `WEB_LOG_*` and `WEB_LOG_*_AT` macros stream output to connected web clients without adding events to the buffer:

```cpp
WEB_LOG_INFO("Wi-Fi connected");
WEB_LOG_WARN_AT(1, "Signal strength: %d", rssi);
```

### Reading and clearing events

```cpp
std::vector<EventLogger::Event> getEvents() const;
size_t count() const;
uint32_t getLostEventCount() const;
void clear();
uint32_t getSequenceNumber() const;
```

`getEvents()` returns a copy of the stored events ordered from oldest to newest.
`getSequenceNumber()` returns the sequence number of the most recently logged event.
It continues to increase across `clear()` calls. Sequence numbers wrap from
`UINT32_MAX` to `1`.
`getLostEventCount()` reports how many events were overwritten because the
buffer was full or could not be allocated since construction or the last call
to `clear()`. Calling `clear()` resets both the buffer and this counter.

Each event contains:

```cpp
struct Event {
    uint32_t sequence;
    unsigned long timestamp;
    time_t realTime;
    Status status;
    uint8_t indent;
    char tag[16];
    char message[96];
};
```

### Live updates

```cpp
void setLiveCallback(std::function<void(const EventLogger::Event&)> callback);
void clearLiveCallback();
```

Example:

```cpp
void onEvent(const EventLogger::Event& event) {
    // Forward the event to WebSerial, MQTT, or another transport.
    Serial.println(eventLogger.formatEvent(event));
}

void setup() {
    Serial.begin(115200);
    eventLogger.setLiveCallback(onEvent);
}
```

The callback runs synchronously from `log()`, so keep it short and avoid blocking operations where possible.

### Web console and commands

```cpp
bool beginWeb(AsyncWebServer* server, const String& basePath = "/events");
void setCommandCallback(std::function<void(const String&)> callback);
void clearCommandCallback();
void webPrint(const String& message);
void webPrintln(const String& message);
void webPrintln();
void webPrintf(const char* format, ...);
void webPrintf(Status status, const char* format, ...);
void webPrintf(Status status, uint8_t indent, const char* format, ...);
size_t webClientCount() const;
void loop();
```

`beginWeb()` returns `false` if the server pointer is null or async web support is unavailable. `loop()` is currently a no-op, retained for API compatibility.

`webPrintf()` uses the same formatting rules as `printf`. Its overloads default to `INFO` status and indentation level `0`, or accept an explicit status and indentation level. Formatted output is limited to 255 characters per call. Like `webPrint()` and `webPrintln()`, it streams to connected browser clients and does not add an event to the logger buffer.

For sketches using the familiar WebSerial-style interface, include the compatibility header:

```cpp
#include <EventLoggerWebSerialCompat.h>

EventWebSerial.begin(&server);
EventWebSerial.onMessage([](uint8_t* data, size_t length) {
    String command;
    for (size_t i = 0; i < length; ++i) {
        command += static_cast<char>(data[i]);
    }
    EventWebSerial.println("Received: " + command);
});

EventWebSerial.println("Ready for commands");
EventWebSerial.printf("Connected clients: %d", EventWebSerial.getConnectionCount());
```

The compatibility wrapper forwards to the global `eventLogger` instance. Its API includes `begin()`, `onMessage()`, `print()`, `println()`, `printf()`, `getConnectionCount()`, and `loop()`. To use the name `WebSerial` instead of `EventWebSerial`, define `EVENTLOGGER_DEFINE_WEBSERIAL_ALIAS` before including this header. This alias can conflict with another library that defines `WebSerial`.

### Formatting

```cpp
String formatEvent(const EventLogger::Event& event) const;
```

If the system clock contains a valid time after 2020, the output uses local time in the format `YYYY-MM-DD HH:MM:SS`. Otherwise it uses elapsed time in the format `[HH:MM:SS]`.
Formatted events start with a sequence number such as `#1234`.

## Configuration

Define `EVENT_BUFFER_SIZE` before including the header to change the default buffer capacity of 100 events:

```cpp
#define EVENT_BUFFER_SIZE 250
#include <EventLogger.h>
```

On ESP32, the event buffer uses PSRAM when `EVENTLOGGER_USE_PSRAM` is enabled (the default) and PSRAM is available. If PSRAM is unavailable or allocation fails, the logger falls back to internal RAM. Define `EVENTLOGGER_USE_PSRAM` as `0` before including the header to retain a statically allocated internal-RAM buffer. On other platforms, the buffer remains statically allocated.

On ESP32, `EventLogger` instances are non-copyable because they own buffer and
persistence synchronization resources.

The library also uses `std::vector` and `std::function`; make sure your target platform and toolchain provide the required C++ standard library support.

## Timestamp requirements

The logger always records `millis()`. It also calls `time()` and stores the returned Unix timestamp. To receive calendar timestamps, initialize the system clock through the facilities provided by your board or networking/time library. If the clock is not valid, formatted output automatically falls back to elapsed time since boot.

## ESP32 heap monitor

`HeapMonitor` is an optional ESP32 utility. Include its header and call `beginHeapMonitor()` once after startup, then call `loopHeapMonitor()` regularly from `loop()`:

```cpp
#include <Arduino.h>
#include <EventLogger.h>
#include <HeapMonitor.h>

void setup() {
    Serial.begin(115200);
    beginHeapMonitor();
}

void loop() {
    loopHeapMonitor();
}
```

`beginHeapMonitor()` logs the free heap and largest free block at boot. `loopHeapMonitor()` samples the heap once per second and logs a `WARN` event when the free heap stays below, or fragmentation stays above, its threshold for at least 30 seconds; short allocation spikes are ignored. Fragmentation is `100 - largest free block / free 8-bit heap`. The defaults are 40,000 bytes for free heap and 50% fragmentation. Each warning reports the current value, how long the condition has lasted, and the worst value since the previous warning. While a condition persists, warnings are sent to web-console clients at most once per minute and stored in the event buffer at most once per hour. These timings can be changed with the `HEAPMONITOR_WARNING_SUSTAIN_MS`, `HEAPMONITOR_SAMPLE_INTERVAL_MS`, `HEAPMONITOR_WARNING_STREAM_INTERVAL_MS`, and `HEAPMONITOR_WARNING_CACHE_INTERVAL_MS` build flags.

Set custom warning thresholds in bytes and percent with `setHeapWarningThresholds(freeHeapBytes, fragmentationPercent)`. Call `printHeapReport()` at any time for a detailed report containing uptime, free and minimum free heap, largest block, fragmentation, change since boot, and free space and largest free block for internal SRAM (`MALLOC_CAP_INTERNAL`) and PSRAM (`MALLOC_CAP_SPIRAM`). PSRAM values are zero when no PSRAM heap is available. These capability-based figures can overlap with the existing heap figures; they are not additional allocations. Internal SRAM figures do not specifically filter for DMA-capable memory. The detailed lines are sent to connected web-console clients; compact summaries of the heap and memory pool metrics are also added to the event buffer. The warning thresholds remain based on free heap and 8-bit heap fragmentation. `loopHeapMonitor()` additionally prints this report once per day at midnight when the system clock has been synchronized.

```cpp
setHeapWarningThresholds(30000, 60);
printHeapReport();
```

## Repository structure

```text
src/
  EventLogger.h
  EventLogger.cpp
    EventLoggerWebSerialCompat.h
    EventLoggerWebSerialCompat.cpp
    HeapMonitor.h
    HeapMonitor.cpp
library.properties
```

## Contributing

Please read [CONTRIBUTING.md](CONTRIBUTING.md) before submitting changes. The project uses C++14 and keeps code comments and documentation in English.

## License

No license is currently specified for this repository.
