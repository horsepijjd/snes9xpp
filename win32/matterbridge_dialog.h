#ifndef SNES9X_WIN_MATTERBRIDGE_DIALOG_H
#define SNES9X_WIN_MATTERBRIDGE_DIALOG_H

#include <windows.h>

extern TCHAR MatterbridgeUrl[512];
extern TCHAR MatterbridgeGateway[128];
constexpr UINT_PTR MatterbridgeTimer = 31;

bool S9xWinMatterbridgeCanConfigure();
void S9xWinMatterbridgeUpdate();
INT_PTR CALLBACK S9xWinMatterbridgeDialog(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam);

#endif
