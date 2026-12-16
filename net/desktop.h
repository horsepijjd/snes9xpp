#pragma once

// Qt and X11 define macros that overlap the protocol's field names.
#pragma push_macro("slots")
#pragma push_macro("None")
#undef slots
#undef None
#include "net.h"
#pragma pop_macro("None")
#pragma pop_macro("slots")
#include <string>
#include <vector>

// The UI submits commands. Only S9xMainLoop touches the core and session.
namespace s9desktop {
struct Option {
    std::string key, label, value;
    std::vector<std::string> choices;
};
using Options = std::vector<Option>;
Options options();
std::string configure(Options values);
void submit(const std::string &command);
void join(const snes9xpp::net::ListedGame &game);
std::string status();
std::string waiting(std::vector<snes9xpp::net::ListedGame> &games);
std::string describe(const snes9xpp::net::ListedGame &game);
bool active();
bool frame();
bool silent();
void disconnect();
bool loadSlot(const char *filename);
} // namespace s9desktop
