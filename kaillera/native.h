#ifndef SNES9X_NATIVE_KAILLERA_H
#define SNES9X_NATIVE_KAILLERA_H

#include "port.h"
#include <string>
#include <vector>

struct S9xKailleraRoom
{
    unsigned int id;
    std::string name;
    std::string emulator;
    std::string owner;
    std::string players;
    int status = 0;
};

struct S9xKailleraUser
{
    unsigned short id;
    std::string name;
    int ping;
    int speed;
    int status;
};

struct S9xKailleraView
{
    bool connected = false;
    bool logged_in = false;
    bool peer = false;
    bool in_room = false;
    bool hosting = false;
    bool playing = false;
    bool ready = false;
    bool loaded = false;
    std::string address;
    std::string room_name;
    std::string notice;
    std::string recording_path;
    int frame_delay = -1;
};

S9xKailleraView S9xKailleraGetView();
const std::vector<S9xKailleraUser> &S9xKailleraUsers(bool room);
const std::vector<std::string> &S9xKailleraRoomChat();
void S9xKailleraSendRoomOrLobbyChat(const std::string &text, bool room);
void S9xKailleraKickPlayer(unsigned short id);
int S9xKailleraPing(const std::string &host, int port);

struct KailleraListing;

bool S9xKailleraConnectToListing(const KailleraListing &entry, const std::string &nickname);
bool S9xKailleraConnectToListing(const KailleraListing &entry, const std::string &nickname, int speed);
bool S9xKailleraOpenPeer(const std::string &host, int port, const std::string &nickname);
bool S9xKailleraPeerMode();
void S9xKailleraRecordNextGame(const std::string &path);
bool S9xKailleraPlayRecording(const std::string &path);
bool S9xKailleraCommand(const std::string &text);

bool S9xKailleraConnect(const std::string &host, int port, const std::string &nickname);
bool S9xKailleraConnect(const std::string &host, int port, const std::string &nickname, int speed);
void S9xKailleraDisconnect();
void S9xKailleraPoll();
bool S9xKailleraConnected();
bool S9xKailleraIsActive();
bool S9xKailleraInRoom();
bool S9xKailleraCanLoadState();
void S9xKailleraPrepareStateLoad();
void S9xKailleraSendSRAM();
void S9xKailleraStateLoaded();
void S9xKailleraCreateRoom();
void S9xKailleraJoinRoom(unsigned int id);
void S9xKailleraStartGame();
void S9xKailleraLeaveRoom();
void S9xKailleraSendChat(const std::string &text);
const std::vector<std::string> &S9xKailleraLobbyChat();
const std::vector<S9xKailleraRoom> &S9xKailleraRooms();
std::string S9xKailleraGameName();

class S9xKailleraFrame
{
public:
    S9xKailleraFrame();
    ~S9xKailleraFrame();
    bool ready = true;

private:
    bool restore = false;
    uint16 local[8];
};

#endif
