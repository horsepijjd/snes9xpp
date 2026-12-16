/*****************************************************************************\
     Snes9x - Portable Super Nintendo Entertainment System (TM) emulator.
                This file is licensed under the Snes9x License.
   For further information, consult the LICENSE file in the root directory.
\*****************************************************************************/

#include "../chat.h"
#include "../snes9x.h"
#include "../movie.h"
#include "../display.h"
#include "../matterbridge.h"
#include "matterbridge_dialog.h"

#ifdef NETPLAY_SUPPORT
#include "../netplay.h"
#endif

#include <windows.h>
#include "native_netplay.h"
#include <string>

static bool chat_input_active = false;
static bool chat_suppress_enter = false;
static DWORD chat_input_swallow_until_tick = 0;
static std::string chat_input_text;

static void S9xChatInputClearOSD(void)
{
	if (Settings.UseZSNESFont)
		S9xSetInfoStringChat(" ");
	else
		S9xSetInfoString(" ");
}

static void S9xChatInputRefreshOSD(void)
{
	if (!chat_input_active)
		return;

	char buf[512];
	const char *cursor = ((GetTickCount() / 400) & 1) ? "_" : " ";
	snprintf(buf, sizeof(buf), ">%s%s", chat_input_text.c_str(), cursor);
	buf[sizeof(buf) - 1] = '\0';
	if (Settings.UseZSNESFont)
		S9xSetInfoStringChat(buf);
	else
		S9xSetInfoString(buf);
}

static void S9xChatInputBackspace(void)
{
	if (!chat_input_text.empty())
		chat_input_text.erase(chat_input_text.size() - 1);
}

static bool S9xChatInputAppendChar(WPARAM wParam)
{
	if (wParam < 0x20 || wParam == 0x7f)
		return false;

#ifdef UNICODE
	wchar_t wide[2] = {(wchar_t)wParam, 0};
	char mb[8] = {};

	int count =
		WideCharToMultiByte(CP_ACP, 0, wide, 1, mb, sizeof(mb), NULL, NULL);
	if (count <= 0)
		return false;
	if (chat_input_text.size() + (size_t)count > CHAT_INPUT_MAX_LEN)
		return false;
	chat_input_text.append(mb, (size_t)count);
	return true;
#else
	if (chat_input_text.size() >= CHAT_INPUT_MAX_LEN)
		return false;
	chat_input_text.push_back((char)wParam);
	return true;
#endif
}

static bool S9xChatInputMessageHasContent(const std::string &message)
{
	for (size_t i = 0; i < message.size(); i++) {
		unsigned char ch = (unsigned char)message[i];
		if (ch > ' ')
			return true;
	}
	return false;
}

static bool S9xChatInputCanOpen(void)
{
	if (NativeActive()) return true;
#ifdef NETPLAY_SUPPORT
	if (Settings.NetPlay && NetPlay.Connected)
		return true;
#endif
	return (S9xMovieRecording() && Settings.ChatRecordEnabled) ||
		(!Settings.StopEmulation && S9xWinMatterbridgeCanConfigure() &&
		 S9xMatterbridgeEnabled(MatterbridgeMode::Offline));
}

static void S9xChatInputSubmit(const std::string &message)
{
	if (!S9xChatInputMessageHasContent(message))
		return;
	if (NativeActive()) { NativeSendChat(message); return; }

#ifdef NETPLAY_SUPPORT
	if (Settings.NetPlay && NetPlay.Connected) {
		if (!S9xNPSendChat(message.c_str()))
			S9xSetInfoString("Netplay: chat send failed.");
		return;
	}
#endif

	if (!S9xWinMatterbridgeCanConfigure())
		S9xMatterbridgeStop(MatterbridgeMode::Offline);
	S9xChatSubmitOffline(message.c_str());
}

void S9xChatInputClose(void)
{
	chat_input_active = false;
	chat_suppress_enter = false;
	chat_input_swallow_until_tick = 0;
	chat_input_text.clear();
	S9xChatInputClearOSD();
}

bool S9xChatInputOpen(bool swallow_char)
{
	if (!S9xChatInputCanOpen())
		return false;

	chat_input_active = true;
	chat_input_text.clear();
	chat_input_swallow_until_tick = swallow_char ? 1 : 0;
	S9xChatInputRefreshOSD();
	return true;
}

bool S9xChatInputWantsKeyboardCapture(void)
{
	return chat_input_active;
}

bool S9xChatInputShouldSuppressEnter(void)
{
	return chat_suppress_enter;
}

bool S9xChatInputHandleKeyboardMessage(UINT msg, WPARAM wParam, LPARAM /*lParam*/)
{
	if (chat_suppress_enter && !chat_input_active) {
		switch (msg) {
		case WM_KEYDOWN:
		case WM_SYSKEYDOWN:
			if (wParam == VK_RETURN)
				return true;
			return false;
		case WM_KEYUP:
		case WM_SYSKEYUP:
			if (wParam == VK_RETURN) {
				chat_suppress_enter = false;
				return true;
			}
			return false;
		case WM_CHAR:
		case WM_SYSCHAR:
			if (wParam == '\r')
				return true;
			return false;
		}
		return false;
	}

	if (!chat_input_active)
		return false;

	switch (msg) {
	case WM_KEYDOWN:
	case WM_SYSKEYDOWN:
		if (wParam == VK_RETURN) {
			std::string message = chat_input_text;
			chat_suppress_enter = true;
			chat_input_active = false;
			chat_input_swallow_until_tick = 0;
			chat_input_text.clear();
			S9xChatInputClearOSD();
			S9xChatInputSubmit(message);
			return true;
		}
		if (wParam == VK_ESCAPE) {
			S9xChatInputClose();
			return true;
		}
		if (wParam == VK_BACK) {
			S9xChatInputBackspace();
			S9xChatInputRefreshOSD();
			return true;
		}
		if (wParam == VK_DELETE) {
			chat_input_text.clear();
			S9xChatInputRefreshOSD();
			return true;
		}
		return true;

	case WM_KEYUP:
	case WM_SYSKEYUP:
		return true;

	case WM_CHAR:
	case WM_SYSCHAR:
		if (chat_input_swallow_until_tick != 0) {
			chat_input_swallow_until_tick = 0;
			return true;
		}
		chat_input_swallow_until_tick = 0;
		if (wParam == '\r' || wParam == '\b' || wParam == 27)
			return true;
		if (S9xChatInputAppendChar(wParam))
			S9xChatInputRefreshOSD();
		return true;
	}

	return false;
}
