#include "directory.h"

#include <algorithm>
#include <chrono>
#include <curl/curl.h>
#include <future>
#include <sstream>
#include <utility>

namespace
{
constexpr size_t max_list_bytes = 1024 * 1024;
std::future<KailleraDirectory> requests[2];

size_t receive(char *data, size_t size, size_t count, void *context)
{
    auto &body = *static_cast<std::string *>(context);
    const size_t bytes = size * count;
    if (bytes > max_list_bytes - body.size())
        return 0;
    body.append(data, bytes);
    return bytes;
}

std::vector<std::string> fields(const std::string &line, char separator)
{
    std::vector<std::string> result;
    for (size_t pos = 0; pos <= line.size();)
    {
        const auto end = line.find(separator, pos);
        result.push_back(line.substr(pos, end - pos));
        if (end == std::string::npos)
            break;
        pos = end + 1;
    }
    return result;
}

bool endpoint(const std::string &address, KailleraListing &entry)
{
    const auto colon = address.find(':');
    if (colon == std::string::npos || colon == 0 || colon > 253 || address.size() > colon + 6)
        return false;
    const auto host = address.substr(0, colon);
    if (host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != std::string::npos)
        return false;
    int port = 0;
    for (size_t i = colon + 1; i < address.size(); ++i)
    {
        if (address[i] < '0' || address[i] > '9')
            return false;
        port = port * 10 + address[i] - '0';
    }
    if (port == 0 || port > 65535)
        return false;
    entry.host = host;
    entry.port = port;
    return true;
}

std::vector<KailleraListing> parse(const std::string &body, bool waiting_games)
{
    std::vector<KailleraListing> listings;
    std::istringstream stream(body);
    std::string line, server;
    while (std::getline(stream, line) && listings.size() < 1000)
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty())
            continue;
        if (waiting_games)
        {
            const auto row = fields(line, '|');
            for (size_t i = 0; i + 6 < row.size() && listings.size() < 1000; i += 7)
            {
                KailleraListing entry;
                if (row[i].empty() || !endpoint(row[i + 1], entry))
                    continue;
                entry.name = row[i];
                entry.owner = row[i + 2];
                entry.users = row[i + 4];
                entry.server = row[i + 5];
                entry.location = row[i + 6];
                entry.emulator = row[i + 3];
                entry.details = row[i + 2] + " · " + row[i + 3] + " · " + row[i + 4] + " · " + row[i + 5];
                listings.push_back(std::move(entry));
            }
        }
        else
        {
            const auto row = fields(line, ';');
            KailleraListing entry;
            if (row.size() >= 5 && !server.empty() && endpoint(row[0], entry))
            {
                entry.name = std::move(server);
                entry.users = row[1];
                entry.games = row[2];
                entry.version = row[3];
                entry.location = row[4];
                entry.details = row[4] + " · " + row[1] + " users · " + row[2] + " games";
                listings.push_back(std::move(entry));
                server.clear();
            }
            else
                server = line;
        }
    }
    return listings;
}
}

KailleraDirectory S9xKailleraFetchDirectory(bool waiting_games)
{
    static const auto initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (initialized != CURLE_OK)
        return {{}, curl_easy_strerror(initialized)};
    CURL *handle = curl_easy_init();
    if (!handle)
        return {{}, "Unable to initialize HTTPS."};

    std::string body;
    curl_easy_setopt(handle, CURLOPT_URL, waiting_games
        ? "https://kaillerareborn.2manygames.fr/game_list.php"
        : "https://kaillerareborn.2manygames.fr/server_list.php");
    curl_easy_setopt(handle, CURLOPT_USERAGENT, "Snes9x++/0.2");
    curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT_MS, 3000L);
    curl_easy_setopt(handle, CURLOPT_TIMEOUT_MS, 6000L);
    curl_easy_setopt(handle, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(handle, CURLOPT_WRITEDATA, &body);
    const auto result = curl_easy_perform(handle);
    curl_easy_cleanup(handle);
    if (result != CURLE_OK)
        return {{}, curl_easy_strerror(result)};
    auto entries = parse(body, waiting_games);
    if (entries.empty() && body.find_first_not_of(" \r\n\t") != std::string::npos)
        return {{}, "The directory returned an unrecognized list."};
    return {std::move(entries), {}};
}

bool S9xKailleraRequestDirectory(bool waiting_games)
{
    auto &request = requests[waiting_games];
    if (request.valid())
        return false;
    request = std::async(std::launch::async, S9xKailleraFetchDirectory, waiting_games);
    return true;
}

bool S9xKailleraReadDirectory(bool waiting_games, KailleraDirectory &result)
{
    auto &request = requests[waiting_games];
    if (!request.valid() || request.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return false;
    result = request.get();
    return true;
}
