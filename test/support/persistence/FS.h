#pragma once

#include "arduino.h"
#include <map>
#include <string>

#define FILE_APPEND "a"

namespace fs {
class FS;

class File {
public:
    File() : filesystem_(nullptr) {}
    File(FS* filesystem, const std::string& path) : filesystem_(filesystem), path_(path) {}
    explicit operator bool() const { return filesystem_ != nullptr; }
    bool isDirectory() const { return false; }
    size_t size() const;
    size_t write(const uint8_t* data, size_t length);
    void close() {}
private:
    FS* filesystem_;
    std::string path_;
};

class FS {
public:
    std::map<std::string, std::string> files;
    bool failOpen = false;
    bool failRename = false;
    bool failRemove = false;
    bool failWrite = false;

    File open(const String& path, const char*) {
        if (failOpen) return File();
        files[path.c_str()];
        return File(this, path.c_str());
    }
    bool exists(const String& path) { return files.count(path.c_str()) != 0; }
    bool remove(const String& path) {
        return !failRemove && files.erase(path.c_str()) != 0;
    }
    bool rename(const String& from, const String& to) {
        if (failRename || !exists(from) || exists(to)) return false;
        files[to.c_str()] = files[from.c_str()];
        files.erase(from.c_str());
        return true;
    }
};

inline size_t File::size() const { return filesystem_->files[path_].size(); }
inline size_t File::write(const uint8_t* data, size_t length) {
    if (filesystem_->failWrite) length /= 2;
    filesystem_->files[path_].append(reinterpret_cast<const char*>(data), length);
    return length;
}
}

using File = fs::File;
