#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <time.h>

using portMUX_TYPE = std::mutex;
#define portMUX_INITIALIZER_UNLOCKED {}
#define portENTER_CRITICAL(mutex) (mutex)->lock()
#define portEXIT_CRITICAL(mutex) (mutex)->unlock()

inline tm* localtime_r(const time_t* value, tm* result) {
    return localtime_s(result, value) == 0 ? result : nullptr;
}

class String {
public:
    String() = default;
    String(const char* value) : value_(value ? value : "") {}
    String(const std::string& value) : value_(value) {}
    String(int value) : value_(std::to_string(value)) {}
    const char* c_str() const { return value_.c_str(); }
    size_t length() const { return value_.length(); }
    String& operator+=(const String& other) { value_ += other.value_; return *this; }
    String& operator+=(const char* other) { value_ += other; return *this; }
    String& operator+=(char other) { value_ += other; return *this; }
    bool operator==(const char* other) const { return value_ == other; }
    void trim() {
        const auto notSpace = [](unsigned char ch) { return !std::isspace(ch); };
        value_.erase(value_.begin(), std::find_if(value_.begin(), value_.end(), notSpace));
        value_.erase(std::find_if(value_.rbegin(), value_.rend(), notSpace).base(), value_.end());
    }
private:
    std::string value_;
};

inline String operator+(const String& left, const String& right) {
    return String(std::string(left.c_str()) + right.c_str());
}

inline unsigned long millis() { return 0; }
struct TestSerial {
    explicit operator bool() const { return false; }
    void println(const String&) {}
    void println(const char*) {}
};
extern TestSerial Serial;
