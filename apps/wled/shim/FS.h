// Arduino's file system classes over the OS's files. WLED's file system is a folder on the Bevel OS
// drive (WLED_ROOT, /disk/WLED): "/cfg.json" there is /disk/WLED/cfg.json, visible in Files.
#pragma once
#include <stdio.h>
#include "Stream.h"

#define WLED_ROOT "/disk/WLED"
#define FILE_READ "r"
#define FILE_WRITE "w"
#define FILE_APPEND "a"

namespace fs {

enum SeekMode { SeekSet = 0, SeekCur = 1, SeekEnd = 2 };

struct FileImpl;   // shared by the copies of a File, like Arduino's

class File : public Stream {
public:
    File() {}
    File(FileImpl *p) : _p(p) {}
    File(const File &o);
    File &operator=(const File &o);
    ~File() override;

    size_t write(uint8_t c) override;
    size_t write(const uint8_t *buf, size_t size) override;
    using Print::write;
    int available() override;
    int read() override;
    int peek() override;
    void flush() override;
    size_t read(uint8_t *buf, size_t size);
    size_t readBytes(char *buf, size_t len) override { return read((uint8_t *)buf, len); }
    bool seek(uint32_t pos, SeekMode mode = SeekSet);
    size_t position() const;
    size_t size() const;
    void close();
    operator bool() const;
    const char *name() const;
    const char *path() const;
    bool isDirectory() const;
    File openNextFile(const char *mode = "r");
    void rewindDirectory();
    time_t getLastWrite() { return 0; }
private:
    FileImpl *_p = nullptr;
};

class FS {
public:
    bool begin(bool formatOnFail = false, const char *base = "/littlefs", uint8_t maxOpen = 10, const char *label = nullptr);
    File open(const char *path, const char *mode = "r", bool create = false);
    File open(const String &path, const char *mode = "r", bool create = false) { return open(path.c_str(), mode, create); }
    bool exists(const char *path);
    bool exists(const String &path) { return exists(path.c_str()); }
    bool remove(const char *path);
    bool remove(const String &path) { return remove(path.c_str()); }
    bool rename(const char *from, const char *to);
    bool rename(const String &from, const String &to) { return rename(from.c_str(), to.c_str()); }
    bool mkdir(const char *path);
    bool rmdir(const char *path) { return remove(path); }
    bool format();
    size_t totalBytes();
    size_t usedBytes();
    void end() {}
};

// the full OS path of a WLED path ("/cfg.json" -> "/disk/WLED/cfg.json")
void full_path(const char *path, char *out, int size);

} // namespace fs

using fs::File;
using fs::FS;
using fs::SeekMode;
using fs::SeekSet;
using fs::SeekCur;
using fs::SeekEnd;

class LittleFSFS : public fs::FS {};
extern LittleFSFS LittleFS;
