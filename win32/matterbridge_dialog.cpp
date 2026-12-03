/*****************************************************************************\
     Snes9x - Portable Super Nintendo Entertainment System (TM) emulator.
                This file is licensed under the Snes9x License.
   For further information, consult the LICENSE file in the root directory.
\*****************************************************************************/

#include "../snes9x.h"
#include "../chat.h"
#include "../matterbridge.h"
#include "kaillera.h"
#include "matterbridge_dialog.h"
#include "rsrc/resource.h"
#include <tchar.h>

TCHAR MatterbridgeUrl[512] = TEXT("http://127.0.0.1:4242");
TCHAR MatterbridgeGateway[128] = TEXT("");

namespace
{
TCHAR token[256];

MatterbridgeMode current_mode()
{
    return S9xMatterbridgeGameMode(S9xKailleraIsClientOpen() || S9xKailleraIsActive());
}

std::string to_utf8(const TCHAR *text)
{
#ifdef UNICODE
    const int length = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (length <= 1)
        return {};
    std::string result(length, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, &result[0], length, nullptr, nullptr);
    result.pop_back();
    return result;
#else
    return text;
#endif
}
}

bool S9xWinMatterbridgeCanConfigure()
{
    return current_mode() != MatterbridgeMode::Off;
}

void S9xWinMatterbridgeUpdate()
{
    const auto mode = current_mode();
    if (mode != MatterbridgeMode::Host)
        S9xMatterbridgeStop(MatterbridgeMode::Host);
    if (mode == MatterbridgeMode::Offline)
    {
        if (!S9xChatInputWantsKeyboardCapture())
            S9xChatReceiveOffline();
    }
    else
        S9xMatterbridgeStop(MatterbridgeMode::Offline);
}

INT_PTR CALLBACK S9xWinMatterbridgeDialog(HWND dialog, UINT message, WPARAM wParam, LPARAM)
{
    switch (message)
    {
        case WM_INITDIALOG:
            SendDlgItemMessage(dialog, IDC_MATTERBRIDGE_URL, EM_SETLIMITTEXT, _countof(MatterbridgeUrl) - 1, 0);
            SendDlgItemMessage(dialog, IDC_MATTERBRIDGE_GATEWAY, EM_SETLIMITTEXT, _countof(MatterbridgeGateway) - 1, 0);
            SendDlgItemMessage(dialog, IDC_MATTERBRIDGE_TOKEN, EM_SETLIMITTEXT, _countof(token) - 1, 0);
            SetDlgItemText(dialog, IDC_MATTERBRIDGE_URL, MatterbridgeUrl);
            SetDlgItemText(dialog, IDC_MATTERBRIDGE_GATEWAY, MatterbridgeGateway);
            SetDlgItemText(dialog, IDC_MATTERBRIDGE_TOKEN, token);
            CheckDlgButton(dialog, IDC_MATTERBRIDGE_ENABLE, S9xMatterbridgeEnabled(current_mode()) ? BST_CHECKED : BST_UNCHECKED);
            SetDlgItemTextA(dialog, IDC_MATTERBRIDGE_STATUS, S9xMatterbridgeStatus().c_str());
            SetTimer(dialog, MatterbridgeTimer, 250, nullptr);
            return TRUE;
        case WM_TIMER:
            if (wParam != MatterbridgeTimer)
                return FALSE;
            SetDlgItemTextA(dialog, IDC_MATTERBRIDGE_STATUS, S9xMatterbridgeStatus().c_str());
            return TRUE;
        case WM_COMMAND:
            if (LOWORD(wParam) == IDCANCEL)
            {
                EndDialog(dialog, IDCANCEL);
                return TRUE;
            }
            if (LOWORD(wParam) == IDOK || LOWORD(wParam) == IDC_MATTERBRIDGE_APPLY)
            {
                const auto mode = current_mode();
                if (mode == MatterbridgeMode::Off)
                {
                    EndDialog(dialog, IDCANCEL);
                    return TRUE;
                }
                TCHAR url[_countof(MatterbridgeUrl)], gateway[_countof(MatterbridgeGateway)], secret[_countof(token)];
                GetDlgItemText(dialog, IDC_MATTERBRIDGE_URL, url, _countof(url));
                GetDlgItemText(dialog, IDC_MATTERBRIDGE_GATEWAY, gateway, _countof(gateway));
                GetDlgItemText(dialog, IDC_MATTERBRIDGE_TOKEN, secret, _countof(secret));
                if (IsDlgButtonChecked(dialog, IDC_MATTERBRIDGE_ENABLE) == BST_CHECKED)
                {
                    if (!S9xMatterbridgeConfigure({to_utf8(url), to_utf8(gateway), to_utf8(secret)}, mode))
                    {
                        MessageBox(dialog, TEXT("Enter an HTTP or HTTPS API URL and a gateway name. The optional token must contain no spaces."),
                                   TEXT("Matterbridge"), MB_OK | MB_ICONWARNING);
                        return TRUE;
                    }
                }
                else
                    S9xMatterbridgeStop(mode);
                lstrcpy(MatterbridgeUrl, url);
                lstrcpy(MatterbridgeGateway, gateway);
                lstrcpy(token, secret);
                if (LOWORD(wParam) == IDOK)
                    EndDialog(dialog, IDOK);
                return TRUE;
            }
            break;
    }
    return FALSE;
}
