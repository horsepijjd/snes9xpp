#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

struct KailleraRecordingInfo
{
    std::string path, game, app, comment;
    uint32_t time = 0;
    uint64_t size = 0;
};

bool S9xKailleraRecordingInfo(const std::string &path, KailleraRecordingInfo &info);

class KailleraRecording
{
public:
    ~KailleraRecording();
    bool open(const std::string &path, const std::string &app, const std::string &game, int player, int players);
    bool add(unsigned type, const void *data, size_t size);
    bool snapshot(const std::vector<uint8_t> &data);
    bool close();
    explicit operator bool() const { return file != nullptr; }

private:
    FILE *file = nullptr;
    uint32_t crc = 0;
    uint32_t written = 0;
    bool failed = false;
};

class KailleraReplay
{
public:
    enum Event { End, Error, Frame, Snapshot, Chat };
    bool open(const std::string &path);
    Event next(std::vector<uint8_t> &data);
    std::string app;
    std::string game;
    unsigned players = 0;

private:
    std::vector<uint8_t> bytes;
    size_t position = 0;
    bool legacy = false;
};
