// EventLogger.cpp

#include "EventLogger.h"
#include <stdarg.h>
#include <time.h>
#include <memory>
#include <new>
#include <utility>
#if defined(ESP32)
#include <FS.h>
#endif
#if defined(ESP32) && EVENTLOGGER_USE_PSRAM
#include <esp32-hal-psram.h>
#endif
#if defined(ESP32) && (EVENTLOGGER_USE_PSRAM || EVENTLOGGER_HAS_ASYNC_WEB)
#include <esp_heap_caps.h>
#endif

// Global instance
EventLogger eventLogger;

EventLogger::EventLogger()
#if defined(ESP32) && EVENTLOGGER_USE_PSRAM
    : _buffer(nullptr)
    , _bufferUsesHeap(false)
#else
    : _buffer(_bufferStorage)
    , _bufferUsesHeap(false)
#endif
    , _head(0)
    , _count(0)
    , _lostEventCount(0)
    , _sequenceNumber(0)
    , _bufferAllocationErrorReported(false)
    , _enabledStatusMask(0x3F)
#if defined(ESP32)
    , _persistenceMutex(nullptr)
    , _persistenceFs(nullptr)
    , _persistenceMaxSize(0)
    , _persistenceArchiveCount(0)
    , _persistenceErrorCount(0)
#endif
    , _liveCallback(nullptr)
    , _commandCallback(nullptr)
#if EVENTLOGGER_HAS_ASYNC_WEB
    , _webServer(nullptr)
    , _eventSource(nullptr)
    , _webInitialized(false)
    , _webBasePath("")
    , _webHistoryPath("")
    , _webStreamPath("")
    , _webCommandPath("")
#endif
{
}

EventLogger::~EventLogger() {
#if defined(ESP32)
    if (_persistenceMutex != nullptr) {
        vSemaphoreDelete(_persistenceMutex);
    }
#endif
#if defined(ESP32) && EVENTLOGGER_USE_PSRAM
    if (_bufferUsesHeap) {
        heap_caps_free(_buffer);
    }
#endif
}

#if defined(ESP32) && EVENTLOGGER_USE_PSRAM
bool EventLogger::ensureBuffer() {
    portENTER_CRITICAL(&_bufferMux);
    bool initialized_ = _buffer != nullptr;
    portEXIT_CRITICAL(&_bufferMux);
    if (initialized_) {
        return true;
    }

    size_t bufferSize_ = sizeof(Event) * EVENT_BUFFER_SIZE;
    Event* candidate_ = nullptr;
    if (psramFound()) {
        candidate_ = static_cast<Event*>(
            heap_caps_malloc(bufferSize_, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (candidate_ == nullptr) {
        candidate_ = static_cast<Event*>(
            heap_caps_malloc(bufferSize_, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    }
    if (candidate_ == nullptr) {
        bool initializedAfterFailure_ = false;
        bool reportFailure_ = false;
        bool serialReady_ = Serial;
        portENTER_CRITICAL(&_bufferMux);
        initializedAfterFailure_ = _buffer != nullptr;
        if (!initializedAfterFailure_ && serialReady_ && !_bufferAllocationErrorReported) {
            _bufferAllocationErrorReported = true;
            reportFailure_ = true;
        }
        portEXIT_CRITICAL(&_bufferMux);
        if (reportFailure_) {
            Serial.println("EventLogger: failed to allocate event buffer");
        }
        if (initializedAfterFailure_) {
            return true;
        }
        return false;
    }

    for (size_t i_ = 0; i_ < EVENT_BUFFER_SIZE; ++i_) {
        new (&candidate_[i_]) Event();
    }

    bool adopted_ = false;
    portENTER_CRITICAL(&_bufferMux);
    if (_buffer == nullptr) {
        _buffer = candidate_;
        _bufferUsesHeap = true;
        adopted_ = true;
    }
    portEXIT_CRITICAL(&_bufferMux);

    if (!adopted_) {
        heap_caps_free(candidate_);
    }
    return true;
}
#endif

bool EventLogger::setStatusEnabled(Status status, bool enabled) {
    uint8_t statusBit_ = statusBit(status);
    if (statusBit_ == 0) {
        return false;
    }

    portENTER_CRITICAL(&_bufferMux);
    if (enabled) {
        _enabledStatusMask |= statusBit_;
    } else {
        _enabledStatusMask &= static_cast<uint8_t>(~statusBit_);
    }
    portEXIT_CRITICAL(&_bufferMux);
    return true;
}

void EventLogger::log(const String& message) {
    logWithTag("", message, Status::INFO, 0);
}

void EventLogger::log(const String& message, Status status) {
    logWithTag("", message, status, 0);
}

void EventLogger::log(const String& message, Status status, uint8_t indent) {
    logWithTag("", message, status, indent);
}

void EventLogger::log(const char* tag, const String& message, Status status, uint8_t indent) {
    logWithTag(tag, message, status, indent);
}

void EventLogger::logWithTag(const char* tag, const String& message, Status status, uint8_t indent) {
    if (!isStatusEnabled(status)) {
        return;
    }

#if defined(ESP32) && EVENTLOGGER_USE_PSRAM
    ensureBuffer();
#endif

    if (indent > MAX_INDENT_LEVEL) {
        indent = MAX_INDENT_LEVEL;
    }

    unsigned long timestamp_ = millis();
    time_t now_;
    time(&now_);

#if defined(ESP32)
    portENTER_CRITICAL(&_bufferMux);
    SemaphoreHandle_t persistenceMutex_ = _persistenceMutex;
    portEXIT_CRITICAL(&_bufferMux);
    if (persistenceMutex_ != nullptr) {
        xSemaphoreTake(persistenceMutex_, portMAX_DELAY);
    }
#endif

    Event event_(timestamp_, now_, message, status, indent, tag);

    // Assign the sequence number and store the event in the same order.
    portENTER_CRITICAL(&_bufferMux);
    _sequenceNumber++;
    if (_sequenceNumber == 0) {
        _sequenceNumber = 1;
    }
    event_.sequence = _sequenceNumber;
    if (_buffer != nullptr) {
        _buffer[_head] = event_;
        _head = (_head + 1) % EVENT_BUFFER_SIZE;
        if (_count < EVENT_BUFFER_SIZE) {
            _count++;
        } else {
            _lostEventCount++;
        }
    } else {
        _lostEventCount++;
    }
    portEXIT_CRITICAL(&_bufferMux);

#if defined(ESP32)
    bool persistenceFailed_ = false;
    if (persistenceMutex_ != nullptr) {
        if (_persistenceFs != nullptr && !persistEvent(event_)) {
            ++_persistenceErrorCount;
            persistenceFailed_ = true;
        }
        xSemaphoreGive(persistenceMutex_);
    }
    if (persistenceFailed_ && Serial) {
        Serial.println("EventLogger: failed to persist event");
    }
#endif

    // Optional serial output
    if (Serial) {
        Serial.println(formatEvent(event_));
    }

    if (_liveCallback) {
        _liveCallback(event_);
    }

#if EVENTLOGGER_HAS_ASYNC_WEB
    if (_webInitialized) {
        broadcastWebLine(formatEvent(event_));
    }
#endif
}

void EventLogger::logf(const char* format, ...) {
    if (!isStatusEnabled(Status::INFO)) {
        return;
    }

    char buffer_[256];
    va_list args_;

    va_start(args_, format);
    vsnprintf(buffer_, sizeof(buffer_), format, args_);
    va_end(args_);

    log(String(buffer_), Status::INFO);
}

void EventLogger::logf(Status status, const char* format, ...) {
    if (!isStatusEnabled(status)) {
        return;
    }

    char buffer_[256];
    va_list args_;

    va_start(args_, format);
    vsnprintf(buffer_, sizeof(buffer_), format, args_);
    va_end(args_);

    log(String(buffer_), status);
}

void EventLogger::logf(Status status, uint8_t indent, const char* format, ...) {
    if (!isStatusEnabled(status)) {
        return;
    }

    char buffer_[256];
    va_list args_;

    va_start(args_, format);
    vsnprintf(buffer_, sizeof(buffer_), format, args_);
    va_end(args_);

    log(String(buffer_), status, indent);
}

void EventLogger::logfTagged(const char* tag, const char* format, ...) {
    if (!isStatusEnabled(Status::INFO)) {
        return;
    }

    char buffer_[256];
    va_list args_;

    va_start(args_, format);
    vsnprintf(buffer_, sizeof(buffer_), format, args_);
    va_end(args_);

    logWithTag(tag, String(buffer_), Status::INFO, 0);
}

void EventLogger::logfTagged(Status status, const char* tag, const char* format, ...) {
    if (!isStatusEnabled(status)) {
        return;
    }

    char buffer_[256];
    va_list args_;

    va_start(args_, format);
    vsnprintf(buffer_, sizeof(buffer_), format, args_);
    va_end(args_);

    logWithTag(tag, String(buffer_), status, 0);
}

void EventLogger::logfTagged(Status status, uint8_t indent, const char* tag, const char* format, ...) {
    if (!isStatusEnabled(status)) {
        return;
    }

    char buffer_[256];
    va_list args_;

    va_start(args_, format);
    vsnprintf(buffer_, sizeof(buffer_), format, args_);
    va_end(args_);

    logWithTag(tag, String(buffer_), status, indent);
}

std::vector<EventLogger::Event> EventLogger::getEvents() const {
    std::vector<Event> events_;
    portENTER_CRITICAL(&_bufferMux);
    Event* buffer_ = _buffer;
    size_t count_ = _count;
    size_t head_ = _head;
    portEXIT_CRITICAL(&_bufferMux);

    events_.reserve(count_);
    if (buffer_ == nullptr || count_ == 0) {
        return events_;
    }

    // Calculate start position (oldest event)
    size_t start_ = (count_ < EVENT_BUFFER_SIZE) ? 0 : head_;

    // Add events in chronological order
    for (size_t i_ = 0; i_ < count_; i_++) {
        size_t index_ = (start_ + i_) % EVENT_BUFFER_SIZE;
        events_.push_back(buffer_[index_]);
    }

    return events_;
}

void EventLogger::setLiveCallback(std::function<void(const Event&)> callback) {
    _liveCallback = callback;
}

void EventLogger::clearLiveCallback() {
    _liveCallback = nullptr;
}

void EventLogger::clear() {
    portENTER_CRITICAL(&_bufferMux);
    _head = 0;
    _count = 0;
    _lostEventCount = 0;
    portEXIT_CRITICAL(&_bufferMux);
}

size_t EventLogger::count() const {
    return _count;
}

uint32_t EventLogger::getLostEventCount() const {
    portENTER_CRITICAL(&_bufferMux);
    uint32_t lostEventCount_ = _lostEventCount;
    portEXIT_CRITICAL(&_bufferMux);
    return lostEventCount_;
}

uint32_t EventLogger::getSequenceNumber() const {
    portENTER_CRITICAL(&_bufferMux);
    uint32_t sequenceNumber_ = _sequenceNumber;
    portEXIT_CRITICAL(&_bufferMux);
    return sequenceNumber_;
}

#if defined(ESP32)
bool EventLogger::enablePersistence(fs::FS& filesystem, const char* filename,
                                    size_t maxSize, uint16_t archiveCount) {
    if (filename == nullptr || filename[0] != '/' || filename[1] == '\0' ||
        maxSize == 0 || archiveCount == 0) {
        return false;
    }
    String filename_(filename);
    if (filename_.length() != strlen(filename)) {
        return false;
    }

    portENTER_CRITICAL(&_bufferMux);
    SemaphoreHandle_t mutex_ = _persistenceMutex;
    portEXIT_CRITICAL(&_bufferMux);
    if (mutex_ == nullptr) {
        SemaphoreHandle_t candidate_ = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&_bufferMux);
        if (_persistenceMutex == nullptr && candidate_ != nullptr) {
            _persistenceMutex = candidate_;
            candidate_ = nullptr;
        }
        mutex_ = _persistenceMutex;
        portEXIT_CRITICAL(&_bufferMux);
        if (candidate_ != nullptr) {
            vSemaphoreDelete(candidate_);
        }
    }
    if (mutex_ == nullptr) {
        return false;
    }

    xSemaphoreTake(mutex_, portMAX_DELAY);
    File file_ = filesystem.open(filename, FILE_APPEND);
    if (!file_ || file_.isDirectory()) {
        xSemaphoreGive(mutex_);
        return false;
    }
    file_.close();
    _persistenceFilename = std::move(filename_);
    _persistenceMaxSize = maxSize;
    _persistenceArchiveCount = archiveCount;
    _persistenceFs = &filesystem;
    xSemaphoreGive(mutex_);
    return true;
}

void EventLogger::disablePersistence() {
    portENTER_CRITICAL(&_bufferMux);
    SemaphoreHandle_t mutex_ = _persistenceMutex;
    portEXIT_CRITICAL(&_bufferMux);
    if (mutex_ != nullptr) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        _persistenceFs = nullptr;
        xSemaphoreGive(mutex_);
    }
}

uint32_t EventLogger::getPersistenceErrorCount() const {
    portENTER_CRITICAL(&_bufferMux);
    SemaphoreHandle_t mutex_ = _persistenceMutex;
    portEXIT_CRITICAL(&_bufferMux);
    if (mutex_ == nullptr) {
        return 0;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    uint32_t count_ = _persistenceErrorCount;
    xSemaphoreGive(mutex_);
    return count_;
}

String EventLogger::archiveFilename(uint16_t index) const {
    String filename_ = _persistenceFilename + ".old";
    if (index > 1) {
        filename_ += ".";
        filename_ += String(index - 1);
    }
    return filename_;
}

bool EventLogger::persistEvent(const Event& event) {
    String line_ = formatEvent(event);
    line_ += '\n';
    const size_t length_ = line_.length();
    if (length_ > _persistenceMaxSize) {
        return false;
    }

    File file_ = _persistenceFs->open(_persistenceFilename, FILE_APPEND);
    if (!file_ || file_.isDirectory()) {
        return false;
    }
    const size_t currentSize_ = file_.size();

    if (currentSize_ > _persistenceMaxSize - length_) {
        file_.close();
        for (uint16_t index_ = _persistenceArchiveCount; index_ > 1; --index_) {
            String source_ = archiveFilename(index_ - 1);
            if (_persistenceFs->exists(source_)) {
                String destination_ = archiveFilename(index_);
                if ((_persistenceFs->exists(destination_) && !_persistenceFs->remove(destination_)) ||
                    !_persistenceFs->rename(source_, destination_)) {
                    return false;
                }
            }
        }
        String archive_ = archiveFilename(1);
        if ((_persistenceFs->exists(archive_) && !_persistenceFs->remove(archive_)) ||
            !_persistenceFs->rename(_persistenceFilename, archive_)) {
            return false;
        }
        file_ = _persistenceFs->open(_persistenceFilename, FILE_APPEND);
        if (!file_ || file_.isDirectory()) {
            return false;
        }
    }

    size_t written_ = file_.write(reinterpret_cast<const uint8_t*>(line_.c_str()), length_);
    file_.close();
    return written_ == length_;
}
#endif

String EventLogger::formatEvent(const Event& event) const {
    char sequence_[16];
    snprintf(sequence_, sizeof(sequence_), "#%lu", static_cast<unsigned long>(event.sequence));
    String line_ = String(sequence_) + " " + formatTimestamp(event.timestamp, event.realTime) + " " + formatStatusTag(event.status) + " ";
    if (event.tag[0] != '\0') {
        line_ += "[";
        line_ += event.tag;
        line_ += "] ";
    }
    line_ += indentToSpaces(event.indent);
    line_ += event.message;
    return line_;
}

const char* EventLogger::statusToText(Status status) {
    switch (status) {
    case Status::OK:      return "OK";
    case Status::WARN:    return "WARN";
    case Status::INFO:    return "INFO";
    case Status::DEBUG:   return "DEBUG";
    case Status::ERROR:   return "ERROR";
    case Status::VERBOSE: return "VERB";
    default:              return "INFO";
    }
}

uint8_t EventLogger::statusBit(Status status) {
    switch (status) {
    case Status::OK:      return static_cast<uint8_t>(1U << 0);
    case Status::WARN:    return static_cast<uint8_t>(1U << 1);
    case Status::INFO:    return static_cast<uint8_t>(1U << 2);
    case Status::DEBUG:   return static_cast<uint8_t>(1U << 3);
    case Status::ERROR:   return static_cast<uint8_t>(1U << 4);
    case Status::VERBOSE: return static_cast<uint8_t>(1U << 5);
    default:              return 0;
    }
}

bool EventLogger::isStatusEnabled(Status status) const {
    uint8_t statusBit_ = statusBit(status);
    if (statusBit_ == 0) {
        return false;
    }

    portENTER_CRITICAL(&_bufferMux);
    bool enabled_ = (_enabledStatusMask & statusBit_) != 0;
    portEXIT_CRITICAL(&_bufferMux);
    return enabled_;
}

String EventLogger::formatStatusTag(Status status) const {
    char padded_[6];   // 5 chars + '\0'
    snprintf(padded_, sizeof(padded_), "%-5s", statusToText(status));  // fixed width text

    char tag_[8];      // "[" + 5 + "]" + '\0'
    snprintf(tag_, sizeof(tag_), "[%s]", padded_);
    return String(tag_);
}

String EventLogger::indentToSpaces(uint8_t indent) {
    if (indent > MAX_INDENT_LEVEL) {
        indent = MAX_INDENT_LEVEL;
    }

    char buffer_[MAX_INDENT_LEVEL * 2 + 1];
    uint8_t spaces_ = indent * 2;
    memset(buffer_, ' ', spaces_);
    buffer_[spaces_] = '\0';
    return String(buffer_);
}

bool EventLogger::isValidTime(time_t t) const {
    // Time is valid if > year 2020 (Unix timestamp > 1577836800)
    return t > 1577836800;
}

String EventLogger::formatTimestamp(unsigned long timestamp, time_t realTime) const {
    // Use real time if available
    if (isValidTime(realTime)) {
        struct tm timeinfo_;
        localtime_r(&realTime, &timeinfo_);

        char timeBuffer_[20];
        strftime(timeBuffer_, sizeof(timeBuffer_), "%Y-%m-%d %H:%M:%S", &timeinfo_);

        char buffer_[24];
        snprintf(buffer_, sizeof(buffer_), "[%s]", timeBuffer_);
        return String(buffer_);
    }

    // Otherwise use millis() based time
    unsigned long seconds_ = timestamp / 1000;
    unsigned long minutes_ = seconds_ / 60;
    unsigned long hours_ = minutes_ / 60;

    seconds_ %= 60;
    minutes_ %= 60;
    hours_ %= 24;

    char buffer_[12];
    snprintf(buffer_, sizeof(buffer_), "[%02lu:%02lu:%02lu]", hours_, minutes_, seconds_);
    return String(buffer_);
}

void EventLogger::setCommandCallback(std::function<void(const String&)> callback) {
    _commandCallback = callback;
}

void EventLogger::clearCommandCallback() {
    _commandCallback = nullptr;
}

bool EventLogger::processWebCommand(const String& command) {
    String cmd_ = command;
    cmd_.trim();

    if (cmd_.length() == 0) {
        return false;
    }

    logf("WebCommand: %s", cmd_.c_str());

    if (_commandCallback) {
        _commandCallback(cmd_);
        return true;
    }

    return false;
}

void EventLogger::webPrint(const String& message, Status status, uint8_t indent) {
#if EVENTLOGGER_HAS_ASYNC_WEB
    if (_webInitialized && isStatusEnabled(status)) {
        unsigned long timestamp_ = millis();
        time_t now_;
        time(&now_);

        String line_ = formatTimestamp(timestamp_, now_) + " " + formatStatusTag(status) + " " + indentToSpaces(indent) + message;
        broadcastWebLine(line_);
    }
#else
    (void)message;
    (void)status;
    (void)indent;
#endif
}

void EventLogger::webPrintln(const String& message, Status status, uint8_t indent) {
    webPrint(message, status, indent);
}

void EventLogger::webPrintln() {
    webPrint("");
}

void EventLogger::webPrintf(const char* format, ...) {
    if (!isStatusEnabled(Status::INFO)) {
        return;
    }

    char buffer_[256];
    va_list args_;

    va_start(args_, format);
    vsnprintf(buffer_, sizeof(buffer_), format, args_);
    va_end(args_);

    webPrint(String(buffer_));
}

void EventLogger::webPrintf(Status status, const char* format, ...) {
    if (!isStatusEnabled(status)) {
        return;
    }

    char buffer_[256];
    va_list args_;

    va_start(args_, format);
    vsnprintf(buffer_, sizeof(buffer_), format, args_);
    va_end(args_);

    webPrint(String(buffer_), status);
}

void EventLogger::webPrintf(Status status, uint8_t indent, const char* format, ...) {
    if (!isStatusEnabled(status)) {
        return;
    }

    char buffer_[256];
    va_list args_;

    va_start(args_, format);
    vsnprintf(buffer_, sizeof(buffer_), format, args_);
    va_end(args_);

    webPrint(String(buffer_), status, indent);
}

size_t EventLogger::webClientCount() const {
#if EVENTLOGGER_HAS_ASYNC_WEB
    if (_eventSource != nullptr) {
        return _eventSource->count();
    }
#endif
    return 0;
}

void EventLogger::loop() {
    // Reserved for compatibility / future use
}

bool EventLogger::beginWeb(AsyncWebServer* server, const String& basePath) {
    if (server == nullptr) {
        return false;
    }

#if EVENTLOGGER_HAS_ASYNC_WEB
    if (_webInitialized) {
        return true;
    }

    _webServer = server;
    _webBasePath = (basePath.length() == 0) ? "/events" : basePath;
    if (!_webBasePath.startsWith("/")) {
        _webBasePath = "/" + _webBasePath;
    }

    _webHistoryPath = _webBasePath + "/history";
    _webStreamPath = _webBasePath + "/stream";
    _webCommandPath = _webBasePath + "/command";

    _eventSource = new AsyncEventSource(_webStreamPath.c_str());
    if (_eventSource == nullptr) {
        return false;
    }

    _eventSource->onConnect([this](AsyncEventSourceClient* client_) {
        (void)client_;
    });

    _webServer->addHandler(_eventSource);
    setupWebRoutes();

    _webInitialized = true;
    log("EventLogger Web initialized on " + _webBasePath);
    return true;
#else
    (void)server;
    (void)basePath;
    return false;
#endif
}

#if EVENTLOGGER_HAS_ASYNC_WEB
void EventLogger::setupWebRoutes() {
    // 1) Register specific endpoints first
    _webServer->on(_webHistoryPath.c_str(), HTTP_GET, [this](AsyncWebServerRequest* request) {
        portENTER_CRITICAL(&_bufferMux);
        size_t count_ = _count;
        portEXIT_CRITICAL(&_bufferMux);

        if (count_ == 0) {
            request->send(200, "application/json; charset=UTF-8", "[]");
            return;
        }

        Event* snapshot_ = nullptr;
#if defined(ESP32)
#if EVENTLOGGER_USE_PSRAM
        if (psramFound()) {
            snapshot_ = static_cast<Event*>(
                heap_caps_malloc(count_ * sizeof(Event), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        }
#endif
        if (snapshot_ == nullptr) {
            snapshot_ = static_cast<Event*>(
                heap_caps_malloc(count_ * sizeof(Event), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        }
#else
        snapshot_ = static_cast<Event*>(malloc(count_ * sizeof(Event)));
#endif
        if (snapshot_ == nullptr) {
            log("Failed to allocate event history snapshot", Status::ERROR);
            request->send(503, "text/plain", "Unable to allocate event history");
            return;
        }

        for (size_t i_ = 0; i_ < count_; ++i_) {
            new (&snapshot_[i_]) Event();
        }

        // Copy under the buffer lock, then format outside it as the response is sent.
        portENTER_CRITICAL(&_bufferMux);
        count_ = count_ < _count ? count_ : _count;
        if (_buffer == nullptr) count_ = 0;
        const size_t start_ = (_head + EVENT_BUFFER_SIZE - count_) % EVENT_BUFFER_SIZE;
        for (size_t i_ = 0; i_ < count_; ++i_) {
            snapshot_[i_] = _buffer[(start_ + i_) % EVENT_BUFFER_SIZE];
        }
        portEXIT_CRITICAL(&_bufferMux);

        struct HistoryResponseState {
            std::shared_ptr<Event> events;
            size_t count = 0;
            size_t next = 0;
            String pending = "[";
            size_t offset = 0;
            bool done = false;
        };

        auto state_ = std::make_shared<HistoryResponseState>();
        state_->events = std::shared_ptr<Event>(snapshot_, [](Event* events) {
#if defined(ESP32)
            heap_caps_free(events);
#else
            free(events);
#endif
        });
        state_->count = count_;

        auto* response_ = request->beginChunkedResponse("application/json; charset=UTF-8",
            [this, state_](uint8_t* buffer, size_t maxLength, size_t) -> size_t {
                size_t written_ = 0;
                while (written_ < maxLength) {
                    if (state_->offset == state_->pending.length()) {
                        if (state_->done) break;
                        if (state_->next < state_->count) {
                            state_->pending = state_->next == 0 ? "\"" : ",\"";
                            state_->pending += escapeJson(formatEvent(state_->events.get()[state_->next++]));
                            state_->pending += "\"";
                        } else {
                            state_->pending = "]";
                            state_->done = true;
                        }
                        state_->offset = 0;
                    }
                    const size_t remaining_ = state_->pending.length() - state_->offset;
                    const size_t available_ = maxLength - written_;
                    const size_t length_ = remaining_ < available_ ? remaining_ : available_;
                    memcpy(buffer + written_, state_->pending.c_str() + state_->offset, length_);
                    state_->offset += length_;
                    written_ += length_;
                }
                return written_;
            });
        request->send(response_);
    });

    _webServer->on(
        _webCommandPath.c_str(),
        HTTP_POST,
        [this](AsyncWebServerRequest* request) {
            if (request->contentLength() == 0) {
                String command_;
                if (request->hasParam("cmd", true)) {
                    command_ = request->getParam("cmd", true)->value();
                } else if (request->hasParam("cmd")) {
                    command_ = request->getParam("cmd")->value();
                }

                if (processWebCommand(command_)) {
                    request->send(200, "text/plain", "OK");
                } else {
                    request->send(400, "text/plain", "Missing command or no callback");
                }
            }
        },
        nullptr,
        [this](AsyncWebServerRequest* request, uint8_t* data, size_t len, size_t index, size_t total) {
            String* body_ = reinterpret_cast<String*>(request->_tempObject);

            if (index == 0) {
                body_ = new String();
                request->_tempObject = body_;
            }

            if (body_ != nullptr) {
                for (size_t i_ = 0; i_ < len; i_++) {
                    *body_ += static_cast<char>(data[i_]);
                }
            }

            if ((index + len) == total) {
                bool ok_ = false;
                if (body_ != nullptr) {
                    ok_ = processWebCommand(*body_);
                    delete body_;
                    request->_tempObject = nullptr;
                }

                request->send(ok_ ? 200 : 400, "text/plain", ok_ ? "OK" : "Missing command or no callback");
            }
        }
    );

    // 2) Register the UI root last
    _webServer->on(_webBasePath.c_str(), HTTP_GET, [this](AsyncWebServerRequest* request) {
        static const char page_[] PROGMEM = R"HTML(
<!doctype html>
<html lang="de">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>EventLogger Console</title>
<style>
:root { --top-h: 48px; }

body { font-family: Arial, Helvetica, sans-serif; margin: 0; padding: 0; }

#top {
  padding: 10px;
  border-bottom: 1px solid #ccc;
  display: flex;
  flex-wrap: wrap;
  align-items: center;
  gap: 8px;
  position: sticky;
  top: 0;
  z-index: 1000;
  background: #fff; /* important: opaque background */
}

#cmd {
  flex: 1;
  border: 1px solid #999;
  padding: 8px;
  font-family: inherit;
  background: #fff;
  color: #111;
}

#statusFilters {
  display: flex;
  flex: 0 0 100%;
  align-items: center;
  flex-wrap: wrap;
  gap: 12px;
}

button { background: #2d6cdf; color: #fff; border: 0; padding: 8px 12px; cursor: pointer; }
button:hover { background: #2458b8; }

#logWrap { padding: 10px; }

#logTable {
  width: 100%;
  border-collapse: separate; /* improves sticky positioning */
  border-spacing: 0;
  table-layout: fixed;
}

#logTable th, #logTable td { border-bottom: 1px solid #ddd; padding: 6px 8px; vertical-align: top; }

#logTable th {
  position: sticky;
  top: var(--top-h);   /* dynamic instead of fixed 52px */
  background: #fff;    /* important: opaque background */
  text-align: left;
  z-index: 900;
}

.col-sequence { width: 90px; white-space: nowrap; }
.col-ts { width: 190px; white-space: nowrap; }
.col-status { width: 80px; white-space: nowrap; }
.col-tag { width: 140px; white-space: nowrap; }
.col-msg { width: auto; word-break: break-word; white-space: pre-wrap; }

tr.meta td { font-style: italic; opacity: 0.85; border-bottom: 0; }
tr.status-ok td.col-status { color: #0a7a2f; font-weight: 600; }
tr.status-warn td.col-status { color: #b26a00; font-weight: 600; }
tr.status-error td.col-status { color: #b42318; font-weight: 700; }
tr.status-debug td.col-status { color: #6b7280; }
tr.status-verbose td.col-status { color: #6b7280; }
</style>
</head>
<body>
<div id="top">
  <button id="backBtn" onclick="goBack()" style="display:none;">Back</button>
  <input id="cmd" type="text" placeholder="Enter command (e.g. help)">
  <button onclick="sendCmd()">Send</button>
  <button onclick="clearLog()">Clear View</button>
  <div id="statusFilters" aria-label="Status filter">
    <span>Show:</span>
    <label><input type="checkbox" data-status="OK" checked> OK</label>
    <label><input type="checkbox" data-status="WARN" checked> WARN</label>
    <label><input type="checkbox" data-status="INFO"> INFO</label>
    <label><input type="checkbox" data-status="DEBUG"> DEBUG</label>
    <label><input type="checkbox" data-status="ERROR" checked> ERROR</label>
    <label><input type="checkbox" data-status="VERB"> VERBOSE</label>
  </div>
  <label for="tagFilter">Tag:</label>
  <select id="tagFilter" aria-label="Filter by tag">
    <option value="">All tags</option>
  </select>
</div>

<div id="logWrap">
  <table id="logTable">
    <thead>
      <tr>
        <th class="col-sequence">Nr.</th>
        <th class="col-ts">Timestamp</th>
        <th class="col-status">Status</th>
        <th class="col-tag">Tag</th>
        <th class="col-msg">Message</th>
      </tr>
    </thead>
    <tbody id="logBody"></tbody>
  </table>
</div>

<script>
const basePath = window.location.pathname.replace(/\/$/, '');
const logBody = document.getElementById('logBody');
if (!logBody) {
  throw new Error('Missing #logBody element');
}
const cmd = document.getElementById('cmd');
const topBar = document.getElementById('top');
const backBtn = document.getElementById('backBtn');
const statusFilters = document.getElementById('statusFilters');
if (!statusFilters) {
  throw new Error('Missing #statusFilters element');
}
const tagFilter = document.getElementById('tagFilter');
if (!tagFilter) {
  throw new Error('Missing #tagFilter element');
}
const statusFilterInputs = Array.from(statusFilters.querySelectorAll('input[data-status]'));
const visibleStatuses = new Set(statusFilterInputs
  .filter((input) => input.checked)
  .map((input) => input.dataset.status));
const knownTags = new Set();
let selectedTag = '';
let streamWarned = false;
let autoFollow = true;

function isStandaloneMode() {
  return (window.matchMedia && window.matchMedia('(display-mode: standalone)').matches) ||
         (window.navigator.standalone === true);
}

function canNavigateBack() {
  return window.history.length > 1;
}

function updateBackButtonVisibility() {
  const shouldShow = isStandaloneMode() || canNavigateBack();
  if (backBtn) {
    backBtn.style.display = shouldShow ? '' : 'none';
  }
}

function goBack() {
  if (canNavigateBack()) {
    window.history.back();
    return;
  }

  const rootUrl = basePath.replace(/\/events$/, '') || '/';
  window.location.replace(rootUrl);
}

updateBackButtonVisibility();
window.addEventListener('pageshow', updateBackButtonVisibility);
window.addEventListener('popstate', updateBackButtonVisibility);

function isNearBottom() {
  const threshold = 24;
  return (window.innerHeight + window.scrollY) >= (document.body.scrollHeight - threshold);
}

window.addEventListener('scroll', () => {
  autoFollow = isNearBottom();
});

function updateStickyOffsets() {
  const h = topBar ? topBar.offsetHeight : 48;
  document.documentElement.style.setProperty('--top-h', h + 'px');
}

window.addEventListener('resize', updateStickyOffsets);
updateStickyOffsets();

function updateEventVisibility() {
  for (const row of logBody.querySelectorAll('tr[data-status]')) {
    const statusVisible = visibleStatuses.has(row.dataset.status);
    const tagVisible = !selectedTag || row.dataset.tag === selectedTag;
    row.hidden = !statusVisible || !tagVisible;
  }
}

function addTagOption(tag) {
  if (!tag || knownTags.has(tag)) {
    return;
  }

  knownTags.add(tag);
  const option = document.createElement('option');
  option.value = tag;
  option.textContent = tag;
  tagFilter.appendChild(option);
}

statusFilters.addEventListener('change', (event) => {
  const input = event.target;
  if (!input.matches || !input.matches('input[data-status]')) {
    return;
  }

  if (input.checked) {
    visibleStatuses.add(input.dataset.status);
  } else {
    visibleStatuses.delete(input.dataset.status);
  }
  updateEventVisibility();
});

tagFilter.addEventListener('change', () => {
  selectedTag = tagFilter.value;
  updateEventVisibility();
});

function appendRow(sequence, ts, status, tag, message, rowClass) {
  const wasNearBottom = isNearBottom();

  const tr = document.createElement('tr');
  if (rowClass) {
    tr.className = rowClass;
  }

  const tdSequence = document.createElement('td');
  tdSequence.className = 'col-sequence';
  tdSequence.textContent = sequence || '';

  const tdTs = document.createElement('td');
  tdTs.className = 'col-ts';
  tdTs.textContent = ts || '';

  const tdStatus = document.createElement('td');
  tdStatus.className = 'col-status';
  tdStatus.textContent = status || '';
  if (status) {
    tr.dataset.status = status;
    tr.dataset.tag = tag || '';
    addTagOption(tag);
    tr.hidden = !visibleStatuses.has(status) || (selectedTag && tag !== selectedTag);
  }

  const tdTag = document.createElement('td');
  tdTag.className = 'col-tag';
  tdTag.textContent = tag || '';

  const tdMsg = document.createElement('td');
  tdMsg.className = 'col-msg';
  tdMsg.textContent = message || '';

  tr.appendChild(tdSequence);
  tr.appendChild(tdTs);
  tr.appendChild(tdStatus);
  tr.appendChild(tdTag);
  tr.appendChild(tdMsg);
  logBody.appendChild(tr);

  if (autoFollow || wasNearBottom) {
    window.scrollTo(0, document.body.scrollHeight);
    autoFollow = true;
  }
}

function parseAndAddLine(line) {
  const m = line.match(/^(?:#(\d+)\s)?\[(.*?)\]\s\[([A-Z ]{5})\](?:\s\[([^\]]*)\])?\s(.*)$/);
  if (m) {
    const sequence = m[1] || '';
    const ts = m[2];
    const status = m[3].trim();
    const tag = m[4] || '';
    const msg = m[5];

    let rowClass = '';
    if (status === 'OK') rowClass = 'status-ok';
    else if (status === 'WARN') rowClass = 'status-warn';
    else if (status === 'ERROR') rowClass = 'status-error';
    else if (status === 'DEBUG') rowClass = 'status-debug';
    else if (status === 'VERB') rowClass = 'status-verbose';

    appendRow(sequence, ts, status, tag, msg, rowClass);
  } else {
    appendRow('', '', '', '', line, 'meta');
  }
}

function addMetaLine(line) {
  appendRow('', '', '', '', line, 'meta');
}

function clearLog() {
  logBody.innerHTML = '';
  autoFollow = true;
}

async function loadHistory() {
  const historyUrl = basePath + '/history';
  const r = await fetch(historyUrl, { cache: 'no-store' });

  if (!r.ok) {
    const t = await r.text();
    throw new Error('HTTP ' + r.status + ' @ ' + historyUrl + ' :: ' + t.substring(0, 120));
  }

  const text = await r.text();
  const arr = JSON.parse(text);

  for (const line of arr) {
    parseAndAddLine(line);
  }
  addMetaLine('=== Live Events ===');
}

async function sendCmd() {
  const value = cmd.value.trim();
  if (!value) return;

  const cmdUrl = basePath + '/command';
  const r = await fetch(cmdUrl, {
    method: 'POST',
    headers: { 'Content-Type': 'text/plain' },
    body: value
  });

  if (!r.ok) {
    const t = await r.text();
    addMetaLine('[command failed] HTTP ' + r.status + ' :: ' + t.substring(0, 120));
  }

  cmd.value = '';
}

cmd.addEventListener('keydown', (e) => {
  if (e.key === 'Enter') {
    sendCmd();
  }
});

const streamUrl = basePath + '/stream';
const es = new EventSource(streamUrl);

es.onopen = () => {
  streamWarned = false;
};

es.addEventListener('log', (e) => parseAndAddLine(e.data));

es.onerror = () => {
  if (!streamWarned) {
    addMetaLine('[stream disconnected] ' + streamUrl);
    streamWarned = true;
  }
};

loadHistory().catch((e) => addMetaLine('[history failed] ' + e.message));
</script>
</body>
</html>
)HTML";
        request->send(200, "text/html; charset=UTF-8", page_);
    });
}

void EventLogger::broadcastWebLine(const String& line) {
    if (_eventSource != nullptr) {
        _eventSource->send(line.c_str(), "log", millis());
    }
}

String EventLogger::buildHistoryJson() const {
    auto events_ = getEvents();
    String json_ = "[";
    for (size_t i_ = 0; i_ < events_.size(); i_++) {
        if (i_ > 0) {
            json_ += ",";
        }
        json_ += "\"";
        json_ += escapeJson(formatEvent(events_[i_]));
        json_ += "\"";
    }
    json_ += "]";
    return json_;
}

String EventLogger::escapeJson(const String& value) {
    String out_;
    out_.reserve(value.length() + 8);

    for (size_t i_ = 0; i_ < value.length(); i_++) {
        char c_ = value.charAt(i_);
        switch (c_) {
            case '\"': out_ += "\\\""; break;
            case '\\': out_ += "\\\\"; break;
            case '\b': out_ += "\\b"; break;
            case '\f': out_ += "\\f"; break;
            case '\n': out_ += "\\n"; break;
            case '\r': out_ += "\\r"; break;
            case '\t': out_ += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c_) < 0x20) {
                    out_ += ' ';
                } else {
                    out_ += c_;
                }
                break;
        }
    }

    return out_;
}
#endif