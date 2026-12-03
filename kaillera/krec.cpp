#include "krec.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <ctime>
#include <zlib.h>

namespace
{
constexpr uint32_t max_length = 256 * 1024 * 1024;
constexpr uint32_t max_snapshot = 32 * 1024 * 1024;
constexpr unsigned input_record = 1, chat_record = 3, drop_record = 4, end_record = 5, sync_record = 8;
constexpr char snapshot_marker[] = "S9XSTATE";

uint32_t read_le(const uint8_t *bytes, unsigned count)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < count; ++i)
        value |= uint32_t(bytes[i]) << (8 * i);
    return value;
}

void write_le(uint8_t *bytes, uint32_t value, unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        bytes[i] = value >> (8 * i);
}

std::string field(const uint8_t *bytes)
{
    const auto *end = std::find(bytes, bytes + 128, 0);
    return std::string(bytes, end);
}

bool read_data(FILE *file, std::vector<uint8_t> &data)
{
    if (fseek(file, 0, SEEK_END) != 0)
        return false;
    const auto size = ftell(file);
    if (size < 272 || size > max_length || fseek(file, 0, SEEK_SET) != 0)
        return false;
    data.resize(size);
    return fread(data.data(), 1, data.size(), file) == data.size();
}
}

KailleraRecording::~KailleraRecording() { close(); }

bool S9xKailleraRecordingInfo(const std::string &path, KailleraRecordingInfo &info)
{
    FILE *file = fopen(path.c_str(), "rb");
    if (!file)
        return false;
    std::array<uint8_t, 516> header{};
    const auto read = fread(header.data(), 1, header.size(), file);
    const long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    fclose(file);
    if (size < 272)
        return false;
    if (read >= 272 && memcmp(header.data(), "KRC0", 4) == 0)
        info = {path, field(header.data() + 132), field(header.data() + 4), {},
                read_le(header.data() + 260, 4), static_cast<uint64_t>(size)};
    else if (read == header.size() && memcmp(header.data(), "KRC1", 4) == 0)
    {
        const auto *comment = header.data() + 268;
        info = {path, field(header.data() + 12), field(header.data() + 140),
                std::string(comment, std::find(comment, comment + 239, 0)),
                read_le(header.data() + 4, 4), static_cast<uint64_t>(size)};
    }
    else
        return false;
    return true;
}

bool KailleraRecording::open(const std::string &path, const std::string &app, const std::string &game,
                             int player, int players)
{
    close();
    file = fopen(path.c_str(), "wb");
    if (!file)
        return false;
    std::array<uint8_t, 516> header{};
    memcpy(header.data(), "KRC1", 4);
    write_le(header.data() + 4, std::time(nullptr), 4);
    write_le(header.data() + 8, player, 2);
    write_le(header.data() + 10, players, 2);
    memcpy(header.data() + 12, game.data(), std::min<size_t>(127, game.size()));
    memcpy(header.data() + 140, app.data(), std::min<size_t>(127, app.size()));
    crc = written = 0;
    failed = fwrite(header.data(), 1, header.size(), file) != header.size();
    if (failed)
        close();
    return file != nullptr;
}

bool KailleraRecording::add(unsigned type, const void *data, size_t size)
{
    if (!file || failed)
        return false;
    if (size > 32767 || written + 3 + size > max_length - 516)
    {
        failed = true;
        return false;
    }
    const uint8_t header[] = {uint8_t(type), uint8_t(size), uint8_t(size >> 8)};
    failed = fwrite(header, 1, sizeof(header), file) != sizeof(header) ||
             (size && fwrite(data, 1, size, file) != size);
    if (failed)
        return false;
    crc = crc32(crc, header, sizeof(header));
    if (size)
        crc = crc32(crc, static_cast<const uint8_t *>(data), size);
    written += sizeof(header) + size;
    return true;
}

bool KailleraRecording::snapshot(const std::vector<uint8_t> &data)
{
    if (data.empty() || data.size() > max_snapshot)
        return false;
    std::array<uint8_t, sizeof(snapshot_marker) + 4> marker{};
    memcpy(marker.data(), snapshot_marker, sizeof(snapshot_marker));
    write_le(marker.data() + sizeof(snapshot_marker), data.size(), 4);
    if (!add(sync_record, marker.data(), marker.size()))
        return false;
    for (size_t pos = 0; pos < data.size(); pos += 32767)
        if (!add(sync_record, data.data() + pos, std::min<size_t>(32767, data.size() - pos)))
            return false;
    return true;
}

bool KailleraRecording::close()
{
    if (!file)
        return true;
    bool ok = add(end_record, nullptr, 0);
    uint8_t patch[9]{};
    write_le(patch, crc, 4);
    write_le(patch + 5, written, 4);
    if (ok)
        ok = fseek(file, 507, SEEK_SET) == 0 && fwrite(patch, 1, sizeof(patch), file) == sizeof(patch);
    const bool closed = fclose(file) == 0;
    file = nullptr;
    return ok && closed;
}

bool KailleraReplay::open(const std::string &path)
{
    *this = {};
    FILE *file = fopen(path.c_str(), "rb");
    if (!file)
        return false;
    std::vector<uint8_t> data;
    const bool complete = read_data(file, data);
    fclose(file);
    if (!complete)
        return false;

    if (memcmp(data.data(), "KRC0", 4) == 0)
    {
        legacy = true;
        position = 272;
        app = field(data.data() + 4);
        game = field(data.data() + 132);
        players = read_le(data.data() + 268, 4);
        bytes.swap(data);
    }
    else if (data.size() >= 516 && memcmp(data.data(), "KRC1", 4) == 0)
    {
        const auto length = read_le(data.data() + 512, 4);
        const auto compressed_length = data.size() - 516;
        if (!length || length > max_length || data[511] > 1 ||
            crc32(0, data.data() + 516, compressed_length) != read_le(data.data() + 507, 4))
            return false;
        app = field(data.data() + 140);
        game = field(data.data() + 12);
        players = read_le(data.data() + 10, 2);
        if (data[511])
        {
            bytes.resize(length);
            uLongf actual = length;
            if (uncompress(bytes.data(), &actual, data.data() + 516, compressed_length) != Z_OK ||
                actual != length)
                return false;
        }
        else
        {
            if (length != compressed_length)
                return false;
            bytes.swap(data);
            position = 516;
        }
    }
    return players > 0 && players <= 8 && !app.empty() && !game.empty();
}

KailleraReplay::Event KailleraReplay::next(std::vector<uint8_t> &data)
{
    data.clear();
    while (position < bytes.size())
    {
        const auto type = bytes[position++];
        unsigned size = 0;
        if (legacy && (type == 8 || type == 20))
        {
            for (unsigned i = 0; i < (type == 8 ? 2u : 1u); ++i)
            {
                const auto begin = bytes.begin() + position;
                const auto end = std::find(begin, bytes.begin() + std::min(bytes.size(), position + 4096), 0);
                if (end == bytes.end() || *end != 0 || size_t(end - begin) >= 4096)
                    return Error;
                data.insert(data.end(), begin, end + 1);
                position += end - begin + 1;
            }
            if (type == 8)
                return Chat;
            if (bytes.size() - position < 4)
                return Error;
            position += 4;
            data.clear();
            continue;
        }
        if (bytes.size() - position < 2 || (legacy && type != 18))
            return Error;
        size = read_le(bytes.data() + position, 2);
        position += 2;
        if (legacy && size == 65535)
            return End;
        if (size > 32767 || size > bytes.size() - position)
            return Error;
        const auto pos = position;
        position += size;
        if ((!legacy && type == input_record) || (legacy && type == 18))
        {
            data.assign(bytes.begin() + pos, bytes.begin() + position);
            return Frame;
        }
        if (legacy)
            return Error;
        if (type == chat_record && size)
        {
            data.assign(bytes.begin() + pos, bytes.begin() + position);
            return Chat;
        }
        if (type == end_record && size == 0)
            return End;
        if (type == sync_record && size == sizeof(snapshot_marker) + 4 &&
            memcmp(bytes.data() + pos, snapshot_marker, sizeof(snapshot_marker)) == 0)
        {
            const auto length = read_le(bytes.data() + pos + sizeof(snapshot_marker), 4);
            if (!length || length > max_snapshot || length > bytes.size() - position)
                return Error;
            data.reserve(length);
            while (data.size() < length)
            {
                if (bytes.size() - position < 3 || bytes[position] != sync_record)
                    return Error;
                const auto count = read_le(bytes.data() + position + 1, 2);
                position += 3;
                if (!count || count > 32767 || count > length - data.size() || count > bytes.size() - position)
                    return Error;
                data.insert(data.end(), bytes.begin() + position, bytes.begin() + position + count);
                position += count;
            }
            return Snapshot;
        }
    }
    return End;
}
