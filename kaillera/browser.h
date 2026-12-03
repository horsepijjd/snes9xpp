#pragma once

#include "directory.h"
#include "krec.h"
#include "native.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <dirent.h>
#include <fstream>
#include <iomanip>
#include <sys/stat.h>

namespace KailleraBrowser
{
struct Address
{
    std::string name, host;
    int port = 0;
    bool peer = false;
};

inline std::string endpoint(const std::string &host, int port)
{
    return host + ":" + std::to_string(port);
}

inline const char *speed_name(int speed)
{
    constexpr const char *names[] = {"", "LAN", "Excellent", "Good", "Average", "Low", "Bad"};
    return speed >= 0 && speed <= 6 ? names[speed] : "";
}

inline const char *user_status(int status)
{
    return status == 0 ? "Playing" : status == 2 ? "In a game" : "Idle";
}

inline std::string number(int value)
{
    return value < 0 ? std::string{} : std::to_string(value);
}

inline std::vector<std::string> columns(const KailleraListing &entry, bool games)
{
    auto address = endpoint(entry.host, entry.port);
    if (games)
        return {entry.name, entry.emulator, entry.owner, number(entry.ping), entry.users,
                entry.server, entry.location, address};
    return {entry.name, entry.location, number(entry.ping), entry.users, entry.games, entry.version, address};
}

inline std::vector<std::string> columns(const S9xKailleraRoom &room)
{
    return {room.name, room.emulator, room.owner, room.status ? "Playing" : "Waiting", room.players};
}

inline std::vector<std::string> columns(const S9xKailleraUser &user, bool room, int delay)
{
    return {user.name, number(user.ping), speed_name(user.speed),
            room ? number(delay) : user_status(user.status)};
}

inline std::string basename(const std::string &path)
{
    return path.substr(path.find_last_of('/') + 1);
}

inline std::string parent(const std::string &path)
{
    const auto slash = path.find_last_of('/');
    return slash == std::string::npos ? "." : slash == 0 ? "/" : path.substr(0, slash);
}

inline std::string default_library(const std::string &config)
{
    return config + "/kaillera-recordings";
}

inline void create_library(const std::string &path, const std::string &config)
{
    if (path == default_library(config))
        mkdir(path.c_str(), 0755);
}

inline std::vector<KailleraRecordingInfo> list_recordings(const std::string &directory)
{
    std::vector<KailleraRecordingInfo> result;
    DIR *folder = opendir(directory.c_str());
    if (!folder)
        return result;
    while (auto *item = readdir(folder))
    {
        const std::string name = item->d_name;
        if (name.size() < 5 || name.compare(name.size() - 5, 5, ".krec") != 0)
            continue;
        const auto path = directory + "/" + name;
        struct stat attributes{};
        if (stat(path.c_str(), &attributes) != 0 || !S_ISREG(attributes.st_mode))
            continue;
        KailleraRecordingInfo info;
        if (S9xKailleraRecordingInfo(path, info))
            result.push_back(std::move(info));
    }
    closedir(folder);
    std::sort(result.begin(), result.end(), [](const KailleraRecordingInfo &a, const KailleraRecordingInfo &b) {
        return a.time == b.time ? a.path < b.path : a.time > b.time;
    });
    return result;
}

inline std::vector<std::string> columns(const KailleraRecordingInfo &info)
{
    char date[32]{};
    const std::time_t when = info.time;
    std::tm local{};
    if (info.time && localtime_r(&when, &local))
        std::strftime(date, sizeof(date), "%Y-%m-%d %H:%M", &local);
    return {info.game, info.app, date, std::to_string((info.size + 1023) / 1024) + " KiB",
            info.comment, basename(info.path)};
}

inline std::string address_book_file(const std::string &config)
{
    return config + "/kaillera-servers.conf";
}

inline std::vector<Address> read_addresses(const std::string &config)
{
    std::vector<Address> entries;
    std::ifstream file(address_book_file(config));
    Address entry;
    while (file >> entry.peer >> std::quoted(entry.name) >> std::quoted(entry.host) >> entry.port)
        if (!entry.host.empty() && entry.port > 0 && entry.port <= 65535)
            entries.push_back(entry);
    return entries;
}

inline bool save_addresses(const std::string &config, const std::vector<Address> &entries)
{
    const auto path = address_book_file(config);
    const auto temporary = path + ".tmp";
    std::ofstream file(temporary, std::ios::trunc);
    for (const auto &entry : entries)
        file << entry.peer << ' ' << std::quoted(entry.name) << ' ' << std::quoted(entry.host) << ' ' << entry.port << '\n';
    file.close();
    return file && std::rename(temporary.c_str(), path.c_str()) == 0;
}
}
