#pragma once
#include <windows.h>
#include <string>

struct NativeNetOptions {
    int LegacyTcp = 0;
    int Host = 1;
    char Address[6][1024] = {};
    int Port = 4046;
    char Nick[1024] = {};
    int Spectate = 0;
    int LateJoin = 0;
    int Rollback = 0;
    int MaxPlayers = 2;
    int RomTransfer = 0;
    int StateTransfer = 1;
    int Udp = 0;
    int StartState = 0;
    int Spectators = 1;
    int SameDelay = 1;
    int HostDelay = -1;
    int GuestDelay = -1;
    int Encryption = 0;
    int ForceEncryption = 0;
    int Ciphers = 0;
    int Groups = 0;
    char Certificate[1024] = {};
    char PrivateKey[1024] = {};
    int CertFallback = 1;
    char Directory[1024] = {};
    int DirectoryTls = 1;
    int ListGame = 0;
};
extern NativeNetOptions NativeOptions;

bool UseLegacyTcp();
bool NativeActive();
bool NativeInGame();
bool NativeSilent();
bool NativeTick();
void NativePoll();
void NativeDisconnect(const std::string& reason);
void NativeShutdown();
bool NativeDialogMessage(MSG *msg);
bool NativeCommand(WORD id);
bool NativeLink(const char *text);
void NativeLoadSlot(const char* filename);
void NativeSendChat(const std::string& text);
