/*****************************************************************************\
     Snes9x - Portable Super Nintendo Entertainment System (TM) emulator.
                This file is licensed under the Snes9x License.
   For further information, consult the LICENSE file in the root directory.
\*****************************************************************************/

#ifndef SNES9X_MATTERBRIDGE_H
#define SNES9X_MATTERBRIDGE_H

#include <string>

enum class MatterbridgeMode { Off, Offline, Host };

struct MatterbridgeConfig
{
    std::string url = "http://127.0.0.1:4242";
    std::string gateway;
    std::string token;
};

MatterbridgeMode S9xMatterbridgeGameMode(bool kaillera);
bool S9xMatterbridgeConfigure(const MatterbridgeConfig &config, MatterbridgeMode mode);
void S9xMatterbridgeStop(MatterbridgeMode mode);
bool S9xMatterbridgeEnabled(MatterbridgeMode mode);
std::string S9xMatterbridgeStatus();
void S9xMatterbridgeSend(MatterbridgeMode mode, const char *name, const char *text);
bool S9xMatterbridgeReceive(MatterbridgeMode mode, std::string &line);

#endif
