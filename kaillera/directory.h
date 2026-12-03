#pragma once

#include <string>
#include <vector>

struct KailleraListing
{
    std::string name;
    std::string host;
    int port = 0;
    std::string details;
    std::string emulator;
    std::string owner;
    std::string location;
    std::string users;
    std::string games;
    std::string version;
    std::string server;
    int ping = -1;
};

struct KailleraDirectory
{
    std::vector<KailleraListing> entries;
    std::string error;
};

KailleraDirectory S9xKailleraFetchDirectory(bool waiting_games);
bool S9xKailleraRequestDirectory(bool waiting_games);
bool S9xKailleraReadDirectory(bool waiting_games, KailleraDirectory &result);
