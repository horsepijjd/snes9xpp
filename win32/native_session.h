#pragma once
#include "../net/net.h"

snes9xpp::net::Session& NativeSession();
bool NativeBegin(snes9xpp::net::Setup options, std::string& error);
bool NativeStartGame(std::string& error);
std::string NativeStatusText();
bool NativeTrust(const std::string& fingerprint);
void NativeNotify(const std::string& text);
