// Snes9x++ network dialogs adapted from FCEUXK.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING); GPL-3.0-or-later when
// linked with wolfSSL. Dialog design ported from VirtuaNES-K's KDialogs.cpp by the same author.

#include "kaillera.h"
#include "native_netplay.h"
#include "native_session.h"
#include "rsrc/resource.h"
#include "rsrc/native_netplay_res.h"
#include "../snes9x.h"
#include "../chat.h"
#include "../net/net.h"
#include <commdlg.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <thread>
#include <vector>

using namespace snes9xpp::net;

NativeNetOptions NativeOptions;
static HWND netwin, optionsWin, connectWin;
static int linkTransport = -1;
static void ShowNetplayConsole();
template<size_t N>
static void SetCfg(char (&slot)[N], const std::string &value)
{
    strncpy_s(slot, value.c_str(), _TRUNCATE);
}

static int Clamp(int v, int lo, int hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

static Choice ChoiceAt(int packed, int index)
{
	const int v = (packed >> (2 * index)) & 3;
	return v == 1 ? Choice::Prefer : v == 2 ? Choice::Disallow : Choice::Allow;
}

static void SetChoiceAt(int &packed, int index, int choice)
{
	packed = (packed & ~(3 << (2 * index))) | ((Clamp(choice, 0, 2)) << (2 * index));
}


static EncryptionSettings EncryptionFromConfig(void)
{
	EncryptionSettings e;
	e.level = (Encryption)Clamp(NativeOptions.Encryption, 0, 2);
	e.force = NativeOptions.ForceEncryption != 0;
	for (int i = 0; i < kCipherCount; i++)
		e.ciphers[i] = ChoiceAt(NativeOptions.Ciphers, i);
	for (int i = 0; i < kGroupCount; i++)
		e.groups[i] = ChoiceAt(NativeOptions.Groups, i);
	e.certificateFile = NativeOptions.Certificate;
	e.privateKeyFile = NativeOptions.PrivateKey;
	if (e.privateKeyFile.empty())
		e.privateKeyFile = e.certificateFile;
	e.fallbackToGeneratedCertificate = NativeOptions.CertFallback != 0;
	return e;
}

// ---- text helpers ----------------------------------------------------------------------------------
static std::wstring Wide(const std::string &utf8, UINT cp = CP_UTF8)
{
	int n = MultiByteToWideChar(cp, 0, utf8.c_str(), -1, NULL, 0);
	std::wstring w(n > 0 ? n : 1, L'\0');
	if (n > 0)
		MultiByteToWideChar(cp, 0, utf8.c_str(), -1, &w[0], n);
	w.resize(wcslen(w.c_str()));
	return w;
}

static std::string Narrow(const std::wstring &w, UINT cp = CP_UTF8)
{
	int n = WideCharToMultiByte(cp, 0, w.c_str(), -1, NULL, 0, NULL, NULL);
	std::string s(n > 0 ? n : 1, '\0');
	if (n > 0)
		WideCharToMultiByte(cp, 0, w.c_str(), -1, &s[0], n, NULL, NULL);
	s.resize(strlen(s.c_str()));
	return s;
}

static std::string GetText(HWND dlg, int id)
{
	HWND item = GetDlgItem(dlg, id);
	if (!item)
		return std::string();
	const int len = GetWindowTextLengthW(item);
	std::wstring w(len + 1, L'\0');
	GetWindowTextW(item, &w[0], len + 1);
	w.resize(wcslen(w.c_str()));
	return Narrow(w);
}

static void SetText(HWND dlg, int id, const std::string &utf8)
{
	HWND item = GetDlgItem(dlg, id);
	if (!item)
		return;
	const std::wstring w = Wide(utf8);
	const int len = GetWindowTextLengthW(item);
	std::wstring old(len + 1, L'\0');
	GetWindowTextW(item, &old[0], len + 1);
	old.resize(wcslen(old.c_str()));
	if (old != w)
		SetWindowTextW(item, w.c_str());
}

static bool Checked(HWND dlg, int id) { return IsDlgButtonChecked(dlg, id) == BST_CHECKED; }
static void Check(HWND dlg, int id, bool on) { CheckDlgButton(dlg, id, on ? BST_CHECKED : BST_UNCHECKED); }
static void Enable(HWND dlg, int id, bool on)
{
	HWND item = GetDlgItem(dlg, id);
	if (item && (IsWindowEnabled(item) != 0) != on)
		EnableWindow(item, on ? TRUE : FALSE);
}
static LRESULT Item(HWND dlg, int id, UINT msg, WPARAM w, LPARAM l) { return SendDlgItemMessageA(dlg, id, msg, w, l); }

// ---- windows -----------------------------------------------------------------------------------------
static HWND securityWin = 0, advancedWin = 0, directoryWin = 0;
static const UINT_PTR kTimer = 46790;
static const UINT kListDone = WM_APP + 0x4670;

struct Listed
{
	std::vector<ListedGame> games;
	std::string error;
	bool ok;
};

static std::vector<ListedGame> listedGames;
static std::string listedFingerprint;
static std::thread listThread;
static bool listing = false;
static bool trustOpen = false;

static void UpdateNetwin(void);
static void UpdateSecurity(void);
static void UpdateAdvanced(void);
static void UpdateDirectory(void);


static void SetStatus(const std::string &text)
{
	if (netwin)
		SetText(netwin, IDC_FKN_STATUS, text);
}

void NativeNotify(const std::string& text)
{
    SetStatus(text);
    UpdateNetwin();
    UpdateSecurity();
    UpdateDirectory();
}

bool NativeTrust(const std::string& fingerprint)
{
    if (trustOpen) return false;
    trustOpen = true;
    const std::string prompt = "The host certificate could not be verified. Continue for this session?\n\nSHA-256\n" + fingerprint;
    int answer = MessageBoxW(netwin ? netwin : GUI.hWnd, Wide(prompt).c_str(), L"Network Play",
                             MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING);
    trustOpen = false;
    return answer == IDYES;
}

// ---- Network Play ------------------------------------------------------------------------------------
static int MaxPlayers(HWND dlg)
{
	const LRESULT sel = Item(dlg, IDC_FKN_MAX_PLAYERS, CB_GETCURSEL, 0, 0);
	return sel >= 0 && sel <= 2 ? (int)sel + 2 : 2;
}

static void ShowChild(HWND &win, int id, DLGPROC proc);
static INT_PTR CALLBACK SecurityProc(HWND, UINT, WPARAM, LPARAM);
static INT_PTR CALLBACK AdvancedProc(HWND, UINT, WPARAM, LPARAM);
static INT_PTR CALLBACK DirectoryProc(HWND, UINT, WPARAM, LPARAM);

static int ChosenDelay(HWND dlg, int id)
{
	const LRESULT sel = Item(dlg, id, CB_GETCURSEL, 0, 0);
	return sel <= 0 ? -1 : Clamp((int)sel - 1, 0, kMaxDelay);
}

static void InitDelay(HWND dlg, int id, int value)
{
	Item(dlg, id, CB_ADDSTRING, 0, (LPARAM)"Auto");
	for (int n = 0; n <= kMaxDelay; n++)
	{
		char text[24];
		sprintf(text, "%d %s", n, n == 1 ? "frame" : "frames");
		Item(dlg, id, CB_ADDSTRING, 0, (LPARAM)text);
	}
	Item(dlg, id, CB_SETCURSEL, Clamp(value, -1, kMaxDelay) + 1, 0);
}

static int ReadPort(HWND dlg, int id)
{
	BOOL parsed = FALSE;
	UINT port = GetDlgItemInt(dlg, id, &parsed, FALSE);
	if (parsed && port >= 1024 && port <= 65535)
		return (int)port;
	MessageBoxW(dlg, L"Enter a port number between 1024 and 65535.", L"Netplay", MB_ICONWARNING);
	SetFocus(GetDlgItem(dlg, id));
	return 0;
}

static void PopulateAddresses(HWND dlg)
{
	Item(dlg, IDC_HOSTNAME, CB_RESETCONTENT, 0, 0);
	for (const auto& address : NativeOptions.Address)
		if (*address)
			SendDlgItemMessageW(dlg, IDC_HOSTNAME, CB_ADDSTRING, 0, (LPARAM)Wide(address).c_str());
	SetText(dlg, IDC_HOSTNAME, NativeOptions.Address[0]);
}

static void RememberAddress(const std::string& address)
{
	auto& history = NativeOptions.Address;
	size_t i = 0;
	while (i + 1 < _countof(history) && address != history[i]) ++i;
	for (; i > 0; --i)
		strcpy_s(history[i], history[i - 1]);
	SetCfg(history[0], address);
}

bool UseLegacyTcp()
{
#ifdef NETPLAY_SUPPORT
	return !NativeActive() && (NativeOptions.LegacyTcp || Settings.NetPlay || Settings.NetPlayServer);
#else
	return false;
#endif
}

static void InitOptions(HWND dlg)
{
#ifndef NETPLAY_SUPPORT
	ShowWindow(GetDlgItem(dlg, IDC_S9_LEGACY_TCP), SW_HIDE);
#endif
	Item(dlg, IDC_FKN_NICK, EM_SETLIMITTEXT, kNickLimit, 0);
	Item(dlg, IDC_FKN_PORT, EM_SETLIMITTEXT, 5, 0);
	SetDlgItemInt(dlg, IDC_FKN_PORT, Clamp(NativeOptions.Port, 1024, 65535), FALSE);
	std::string nick = std::string(NativeOptions.Nick);
	if (nick.empty())
		nick = Settings.NetplayUsername;
	SetText(dlg, IDC_FKN_NICK, nick);
	for (int p = 2; p <= kMaxPlayers; p++)
	{
		char text[4] = { (char)('0' + p), 0 };
		Item(dlg, IDC_FKN_MAX_PLAYERS, CB_ADDSTRING, 0, (LPARAM)text);
	}
	Item(dlg, IDC_FKN_MAX_PLAYERS, CB_SETCURSEL, Clamp(NativeOptions.MaxPlayers, 2, kMaxPlayers) - 2, 0);
	Item(dlg, IDC_FKN_PROTOCOL, CB_ADDSTRING, 0, (LPARAM)"TCP");
	Item(dlg, IDC_FKN_PROTOCOL, CB_ADDSTRING, 0, (LPARAM)"UDP");
	Item(dlg, IDC_FKN_PROTOCOL, CB_SETCURSEL, NativeOptions.Udp ? 1 : 0, 0);
	InitDelay(dlg, IDC_FKN_DELAY, NativeOptions.GuestDelay);
	InitDelay(dlg, IDC_FKN_HOST_DELAY, NativeOptions.HostDelay);
	Check(dlg, IDC_FKN_SPECTATE, NativeOptions.Spectate != 0);
	Check(dlg, IDC_FKN_LATE_JOIN, NativeOptions.LateJoin != 0);
	Check(dlg, IDC_FKN_ROLLBACK, NativeOptions.Rollback != 0);
	Check(dlg, IDC_FKN_ROM, NativeOptions.RomTransfer != 0);
	Check(dlg, IDC_FKN_STATE, NativeOptions.StateTransfer != 0);
	Check(dlg, IDC_FKN_START_STATE, NativeOptions.StartState != 0);
	Check(dlg, IDC_FKN_SPECTATORS, NativeOptions.Spectators != 0);
	Check(dlg, IDC_FKN_SAME_DELAY, NativeOptions.SameDelay != 0);
}

static void UpdateOptions(HWND dlg)
{
	const bool idle = !NativeActive();
	const LobbyInfo lobby = NativeSession().GetLobby();
	const bool waiting = !idle && !lobby.starting && lobby.phase == Phase::Lobby;
	Enable(dlg, IDC_S9_LEGACY_TCP, idle);
	const bool legacy = idle && Checked(dlg, IDC_S9_LEGACY_TCP);
	Enable(dlg, IDC_FKN_OPEN_SECURITY, !legacy);
	Enable(dlg, IDC_FKN_OPEN_DIRECTORY, !legacy);
	const bool state = idle && !legacy && Checked(dlg, IDC_FKN_STATE);
	for (int id : { IDC_FKN_PORT, IDC_FKN_NICK, IDC_FKN_PROTOCOL, IDC_FKN_SPECTATE,
		IDC_FKN_ROM, IDC_FKN_STATE, IDC_FKN_MAX_PLAYERS, IDC_FKN_ROLLBACK, IDC_FKN_SPECTATORS })
		Enable(dlg, id, idle && !legacy);
	Enable(dlg, IDC_FKN_LATE_JOIN, state);
	Enable(dlg, IDC_FKN_START_STATE, state);
	Enable(dlg, IDC_FKN_HOST_DELAY, (idle && !legacy) || (waiting && lobby.host));
	Enable(dlg, IDC_FKN_DELAY, (idle && !legacy) || (waiting && !lobby.host && lobby.separateDelay &&
		lobby.selfSlot > 0 && lobby.selfSlot < kMaxPlayers));
	Enable(dlg, IDC_FKN_SAME_DELAY, ((idle && !legacy) || (waiting && lobby.host)) && MaxPlayers(dlg) > 2);
}

static bool SaveOptions(HWND dlg)
{
	if (!NativeActive())
	{
		if (Checked(dlg, IDC_S9_LEGACY_TCP))
		{
			NativeOptions.LegacyTcp = 1;
			if (connectWin) DestroyWindow(connectWin);
			for (HWND child : { directoryWin, advancedWin, securityWin, netwin })
				if (child) ShowWindow(child, SW_HIDE);
			return true;
		}
		int port = ReadPort(dlg, IDC_FKN_PORT);
		if (!port) return false;
		NativeOptions.Port = port;
		NativeOptions.Udp = Item(dlg, IDC_FKN_PROTOCOL, CB_GETCURSEL, 0, 0) == 1;
		SetCfg(NativeOptions.Nick, GetText(dlg, IDC_FKN_NICK));
		NativeOptions.RomTransfer = Checked(dlg, IDC_FKN_ROM);
		NativeOptions.StateTransfer = Checked(dlg, IDC_FKN_STATE);
		NativeOptions.MaxPlayers = MaxPlayers(dlg);
		NativeOptions.Spectators = Checked(dlg, IDC_FKN_SPECTATORS);
		NativeOptions.LateJoin = NativeOptions.StateTransfer && Checked(dlg, IDC_FKN_LATE_JOIN);
		NativeOptions.StartState = NativeOptions.StateTransfer && Checked(dlg, IDC_FKN_START_STATE);
		NativeOptions.Rollback = Checked(dlg, IDC_FKN_ROLLBACK);
		NativeOptions.Spectate = Checked(dlg, IDC_FKN_SPECTATE);
	}
	if (IsWindowEnabled(GetDlgItem(dlg, IDC_FKN_HOST_DELAY)))
	{
		NativeOptions.HostDelay = ChosenDelay(dlg, IDC_FKN_HOST_DELAY);
		NativeOptions.SameDelay = MaxPlayers(dlg) == 2 || Checked(dlg, IDC_FKN_SAME_DELAY);
		if (NativeActive())
		{
			NativeSession().SetSeparateDelay(!NativeOptions.SameDelay);
			NativeSession().SetInputDelay(NativeOptions.HostDelay);
		}
	}
	if (IsWindowEnabled(GetDlgItem(dlg, IDC_FKN_DELAY)))
	{
		NativeOptions.GuestDelay = ChosenDelay(dlg, IDC_FKN_DELAY);
		if (NativeActive()) NativeSession().SetInputDelay(NativeOptions.GuestDelay);
	}
	return true;
}

static INT_PTR CALLBACK OptionsProc(HWND dlg, UINT msg, WPARAM wp, LPARAM)
{
	switch (msg)
	{
	case WM_INITDIALOG:
		InitOptions(dlg);
		UpdateOptions(dlg);
		return TRUE;
	case WM_CLOSE:
		DestroyWindow(dlg);
		return TRUE;
	case WM_DESTROY:
		optionsWin = NULL;
		break;
	case WM_COMMAND:
		switch (LOWORD(wp))
		{
		case IDOK:
			if (SaveOptions(dlg)) DestroyWindow(dlg);
			return TRUE;
		case IDCANCEL:
			DestroyWindow(dlg);
			return TRUE;
		case IDC_FKN_OPEN_SECURITY:
			ShowChild(securityWin, IDD_FKN_SECURITY, SecurityProc);
			return TRUE;
		case IDC_FKN_OPEN_DIRECTORY:
			ShowChild(directoryWin, IDD_FKN_DIRECTORY, DirectoryProc);
			return TRUE;
		case IDC_S9_LEGACY_TCP:
		case IDC_FKN_MAX_PLAYERS:
		case IDC_FKN_STATE:
			UpdateOptions(dlg);
			return TRUE;
		}
	}
	return FALSE;
}

static void UpdateNetwin(void)
{
	if (optionsWin) UpdateOptions(optionsWin);
	HWND dlg = netwin;
	if (!dlg) return;
	const bool active = NativeActive();
	const LobbyInfo lobby = NativeSession().GetLobby();
	const bool running = NativeInGame();
	const bool starting = lobby.starting || lobby.phase == Phase::Starting || running;

	for (int p = 0; p < kMaxPlayers; p++)
	{
		const PlayerInfo &pi = lobby.slots[p];
		std::string name;
		char tag[8];
		sprintf(tag, "P%d", p + 1);
		name = tag;
		if (p == 0)
			name += " (host)";
		if (active && pi.present && !pi.nick.empty())
			name = std::string(tag) + " " + pi.nick;
		SetText(dlg, IDC_FKN_NAME1 + p, name);
		char text[64] = "--";
		if (active && pi.present)
		{
			if (p == lobby.selfSlot && lobby.host)
				strcpy(text, pi.delayChoice < 0 ? "host, Auto" : "host");
			else if (pi.pingMs >= 0)
				sprintf(text, "%d ms", pi.pingMs);
			else
				strcpy(text, "...");
			if (running && pi.delay >= 0)
				sprintf(text + strlen(text), ", %d fr", pi.delay);
			if (pi.needsRom)
				strcat(text, ", ROM");
		}
		SetText(dlg, IDC_FKN_PING1 + p, text);
	}

	Enable(dlg, IDC_FKN_CONNECT, active && lobby.host && !starting && lobby.canStart);
	SetText(dlg, IDC_FKN_CANCEL, active ? "Disconnect" : "Close");
	if (active) SetStatus(NativeStatusText());
	else KillTimer(dlg, kTimer);
}

static Transport PreferredTransport()
{
	return NativeOptions.Udp ? Transport::Udp : Transport::Tcp;
}

static bool Begin(bool host, const std::string& address, int port, Transport transport,
                  const std::string& fingerprint = std::string())
{
	if (NativeActive()) return false;
	Setup o;
	o.host = host;
	o.nick = *NativeOptions.Nick ? NativeOptions.Nick : Settings.NetplayUsername;
	o.transport = transport;
	o.port = (uint16_t)Clamp(port, 1024, 65535);
	o.inputDelay = host ? NativeOptions.HostDelay : NativeOptions.GuestDelay;
	o.allowRomTransfer = NativeOptions.RomTransfer != 0;
	o.allowStateTransfer = NativeOptions.StateTransfer != 0;
	o.encryption = EncryptionFromConfig();
	o.maxPlayers = Clamp(NativeOptions.MaxPlayers, 2, kMaxPlayers);
	o.separateDelay = o.maxPlayers > 2 && !NativeOptions.SameDelay;
	o.allowSpectators = NativeOptions.Spectators != 0;
	o.allowLateJoin = NativeOptions.LateJoin != 0;
	o.startFromState = NativeOptions.StartState && o.allowStateTransfer;
	o.rollback = NativeOptions.Rollback != 0;
	if (host && NativeOptions.ListGame) o.directory = NativeOptions.Directory;
	o.directoryTls = NativeOptions.DirectoryTls != 0;
	o.address = address;
	o.spectate = !host && NativeOptions.Spectate;
	o.expectedFingerprint = fingerprint;
	std::string error;
	if (host && NativeOptions.ListGame && o.directory.empty())
		error = "Enter a directory in Waiting Games before listing a game.";
	if (!error.empty() || !NativeBegin(o, error))
	{
		MessageBoxW(GUI.hWnd, Wide(error).c_str(), L"Netplay", MB_ICONWARNING);
		return false;
	}
	NativeOptions.Host = host;
	if (connectWin) DestroyWindow(connectWin);
	if (directoryWin) ShowWindow(directoryWin, SW_HIDE);
	ShowNetplayConsole();
	if (!netwin || !SetTimer(netwin, kTimer, 250, NULL))
	{
		NativeDisconnect("Unable to open the session window.");
		return false;
	}
	return true;
}

static INT_PTR CALLBACK ConnectProc(HWND dlg, UINT msg, WPARAM wp, LPARAM)
{
	switch (msg)
	{
	case WM_INITDIALOG:
		Item(dlg, IDC_HOSTNAME, CB_LIMITTEXT, 255, 0);
		Item(dlg, IDC_PORTNUMBER, EM_SETLIMITTEXT, 5, 0);
		SetDlgItemInt(dlg, IDC_PORTNUMBER, Clamp(NativeOptions.Port, 1024, 65535), FALSE);
		PopulateAddresses(dlg);
		SetFocus(GetDlgItem(dlg, IDC_HOSTNAME));
		return FALSE;
	case WM_CLOSE:
		DestroyWindow(dlg);
		return TRUE;
	case WM_DESTROY:
		connectWin = NULL;
		linkTransport = -1;
		break;
	case WM_COMMAND:
		switch (LOWORD(wp))
		{
		case IDC_CLEARHISTORY:
			memset(NativeOptions.Address, 0, sizeof(NativeOptions.Address));
			PopulateAddresses(dlg);
			return TRUE;
		case IDCANCEL:
			DestroyWindow(dlg);
			return TRUE;
		case IDOK:
		{
			std::string address = GetText(dlg, IDC_HOSTNAME);
			address.erase(0, address.find_first_not_of(" \t"));
			address.erase(address.find_last_not_of(" \t") + 1);
			if (address.empty())
			{
				SetFocus(GetDlgItem(dlg, IDC_HOSTNAME));
				return TRUE;
			}
			const int port = ReadPort(dlg, IDC_PORTNUMBER);
			const Transport transport = linkTransport < 0 ? PreferredTransport() : (Transport)linkTransport;
			if (port && Begin(false, address, port, transport))
			{
				NativeOptions.Port = port;
				RememberAddress(address);
			}
			return TRUE;
		}
		}
	}
	return FALSE;
}

static INT_PTR CALLBACK NetProc(HWND dlg, UINT msg, WPARAM wParam, LPARAM)
{
	switch (msg)
	{
	case WM_INITDIALOG:
		netwin = dlg;
		UpdateNetwin();
		return TRUE;
	case WM_TIMER:
		if (wParam == kTimer)
		{
			UpdateNetwin();
			UpdateSecurity();
			UpdateDirectory();
			return TRUE;
		}
		break;
	case WM_CLOSE:
		ShowWindow(dlg, SW_HIDE);   // the session continues; Disconnect ends it
		return TRUE;
	case WM_DESTROY:
		KillTimer(dlg, kTimer);
		netwin = 0;
		break;
	case WM_COMMAND:
	{
		const int id = LOWORD(wParam);
		switch (id)
		{
		case IDC_FKN_CONNECT:
		case IDOK:
			if (NativeActive() && NativeSession().IsHost() && !NativeInGame())
			{
				std::string error;
				if (!NativeStartGame(error))
					MessageBoxW(dlg, Wide(error).c_str(), L"Netplay", MB_ICONWARNING);
				UpdateNetwin();
			}
			return TRUE;
		case IDCANCEL:
			ShowWindow(dlg, SW_HIDE);
			return TRUE;
		case IDC_FKN_CANCEL:
			if (NativeActive())
			{
				if (NativeInGame() && MessageBoxW(dlg, L"Leave the online game?", L"Network Play", MB_YESNO | MB_ICONQUESTION) != IDYES)
					return TRUE;
				NativeDisconnect("You left the session.");
			}
			else
				ShowWindow(dlg, SW_HIDE);
			UpdateNetwin();
			return TRUE;

		}
		break;
	}
	}
	return FALSE;
}

static void ShowNetplayConsole(void)
{
	if (!netwin)
		CreateDialog(GetModuleHandle(NULL), MAKEINTRESOURCE(IDD_S9_SESSION), GUI.hWnd, NetProc);
	if (netwin)
	{
		ShowWindow(netwin, SW_SHOW);
		SetForegroundWindow(netwin);
		UpdateNetwin();
	}
}

// ---- child windows -----------------------------------------------------------------------------------
static void ShowChild(HWND &win, int id, DLGPROC proc)
{
	if (!win)
		win = CreateDialog(GetModuleHandle(NULL), MAKEINTRESOURCE(id), GUI.hWnd, proc);
	if (win)
	{
		ShowWindow(win, SW_SHOW);
		SetForegroundWindow(win);
	}
}

// Netplay Encryption.
static void UpdateSecurity(void)
{
	HWND dlg = securityWin;
	if (!dlg || !IsWindowVisible(dlg))
		return;
	const bool idle = !NativeActive();
	const bool tls = EncryptionAvailable();
	Enable(dlg, IDC_FKN_ENCRYPTION, idle && tls);
	Enable(dlg, IDC_FKN_FORCE, idle && tls);
	const LobbyInfo lobby = NativeSession().GetLobby();
	if (!idle)
	{
		Item(dlg, IDC_FKN_ENCRYPTION, CB_SETCURSEL, (WPARAM)lobby.encryption, 0);
		std::string fp = lobby.hostFingerprint;
		if (fp.empty())
			fp = lobby.pendingFingerprint;
		SetText(dlg, IDC_FKN_FINGERPRINT, fp);
		std::string info;
		for (size_t i = 0; i < lobby.connections.size(); i++)
		{
			const PeerSecurity &c = lobby.connections[i];
			if (!info.empty())
				info += "\r\n";
			info += c.label + "  " + c.transport + "  " + c.security;
		}
		SetText(dlg, IDC_FKN_CONNECTIONS, info.empty() ? "No peers connected." : info);
		std::string note = std::string("Level now: ") + EncryptionName(lobby.encryption) +
			(lobby.encryptionReady ? " (locked)" : "") + (lobby.forcedByPeer ? ", forced by a peer" : "") +
			(lobby.customCertificateFailed ? ", generated certificate (the custom one failed)" : "");
		SetText(dlg, IDC_FKN_SECURITY_NOTE, note);
	}
	else
	{
		Item(dlg, IDC_FKN_ENCRYPTION, CB_SETCURSEL, Clamp(NativeOptions.Encryption, 0, 2), 0);
		SetText(dlg, IDC_FKN_FINGERPRINT, listedFingerprint);
		SetText(dlg, IDC_FKN_CONNECTIONS, "Not connected.");
		SetText(dlg, IDC_FKN_SECURITY_NOTE, tls ? (NativeOptions.ForceEncryption ?
			"Force Encryption: peers that disagree with this level are refused." :
			"Game encrypts everything. Data leaves controller frames unencrypted.") : "This build has no TLS support.");
	}
}

static INT_PTR CALLBACK SecurityProc(HWND dlg, UINT msg, WPARAM wParam, LPARAM)
{
	switch (msg)
	{
	case WM_INITDIALOG:
		for (int i = 0; i <= 2; i++)
			Item(dlg, IDC_FKN_ENCRYPTION, CB_ADDSTRING, 0, (LPARAM)EncryptionName((Encryption)i));
		Item(dlg, IDC_FKN_ENCRYPTION, CB_SETCURSEL, Clamp(NativeOptions.Encryption, 0, 2), 0);
		Check(dlg, IDC_FKN_FORCE, NativeOptions.ForceEncryption != 0);
		securityWin = dlg;
		UpdateSecurity();
		return TRUE;
	case WM_SHOWWINDOW:
		if (wParam)
			PostMessage(dlg, WM_APP, 0, 0);
		break;
	case WM_APP:
		UpdateSecurity();
		return TRUE;
	case WM_CLOSE:
		ShowWindow(dlg, SW_HIDE);
		return TRUE;
	case WM_DESTROY:
		securityWin = 0;
		break;
	case WM_COMMAND:
		switch (LOWORD(wParam))
		{
		case IDCANCEL:
		case IDOK:
			ShowWindow(dlg, SW_HIDE);
			return TRUE;
		case IDC_FKN_ENCRYPTION:
			if (HIWORD(wParam) == CBN_SELCHANGE && !NativeActive())
				NativeOptions.Encryption = Clamp((int)Item(dlg, IDC_FKN_ENCRYPTION, CB_GETCURSEL, 0, 0), 0, 2);
			return TRUE;
		case IDC_FKN_FORCE:
			if (!NativeActive())
				NativeOptions.ForceEncryption = Checked(dlg, IDC_FKN_FORCE);
			UpdateSecurity();
			return TRUE;
		case IDC_FKN_OPEN_ADVANCED:
			ShowChild(advancedWin, IDD_FKN_ADVANCED, AdvancedProc);
			return TRUE;
		}
		break;
	}
	return FALSE;
}

// Advanced Encryption.
static const char *kChoiceNames[] = { "Allow", "Prefer", "Disallow" };

static void UpdateAdvanced(void)
{
	HWND dlg = advancedWin;
	if (!dlg)
		return;
	const bool edit = !NativeActive() && EncryptionAvailable();
	for (int i = 0; i < kCipherCount; i++)
		Enable(dlg, IDC_FKN_CIPHER0 + i, edit);
	for (int i = 0; i < kGroupCount; i++)
		Enable(dlg, IDC_FKN_GROUP0 + i, edit);
	Enable(dlg, IDC_FKN_CERTIFICATE, edit);
	Enable(dlg, IDC_FKN_CERT_FALLBACK, edit);
	bool cipher = false, group = false;
	for (int i = 0; i < kCipherCount; i++)
		cipher |= ChoiceAt(NativeOptions.Ciphers, i) != Choice::Disallow;
	for (int i = 0; i < kGroupCount; i++)
		group |= ChoiceAt(NativeOptions.Groups, i) != Choice::Disallow;
	SetText(dlg, IDC_FKN_ALGO_STATUS, !cipher ? "Allow at least one cipher suite." :
		!group ? "Allow at least one key exchange group." : "");
	SetText(dlg, IDC_FKN_CERT_STATUS, *NativeOptions.Certificate ?
		std::string("Custom certificate: ") + NativeOptions.Certificate :
		std::string("A certificate is generated for each hosted game; guests trust it on first use."));
}

static void ChooseCertificate(HWND dlg)
{
	HMENU menu = CreatePopupMenu();
	if (!menu)
		return;
	AppendMenuA(menu, MF_STRING, 1, "Choose certificate and key...");
	AppendMenuA(menu, MF_STRING | (*NativeOptions.Certificate ? 0 : MF_CHECKED), 2, "Use generated certificate");
	RECT r;
	GetWindowRect(GetDlgItem(dlg, IDC_FKN_CERTIFICATE), &r);
	const int choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, r.left, r.bottom, 0, dlg, NULL);
	DestroyMenu(menu);
	if (choice == 1)
	{
		// UTF-8 in snes9x.conf; the TLS code opens the files with wide paths.
		WCHAR cert[MAX_PATH] = L"", key[MAX_PATH] = L"";
		lstrcpynW(cert, Wide(NativeOptions.Certificate).c_str(), MAX_PATH);
		OPENFILENAMEW ofn;
		memset(&ofn, 0, sizeof(ofn));
		ofn.lStructSize = sizeof(ofn);
		ofn.hwndOwner = dlg;
		ofn.lpstrFilter = L"PEM files\0*.pem;*.crt;*.key\0All files\0*.*\0";
		ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
		ofn.lpstrTitle = L"Choose the certificate or full chain in PEM format";
		ofn.lpstrFile = cert;
		ofn.nMaxFile = MAX_PATH;
		if (!GetOpenFileNameW(&ofn))
			return;
		const std::string keyPath = NativeOptions.PrivateKey;
		lstrcpynW(key, keyPath.empty() ? cert : Wide(keyPath).c_str(), MAX_PATH);
		ofn.lpstrTitle = L"Choose the private key, or the same PEM file if it contains both";
		ofn.lpstrFile = key;
		if (!GetOpenFileNameW(&ofn))
			return;
		SetCfg(NativeOptions.Certificate, Narrow(cert));
		SetCfg(NativeOptions.PrivateKey, Narrow(key));
	}
	else if (choice == 2)
	{
		SetCfg(NativeOptions.Certificate, "");
		SetCfg(NativeOptions.PrivateKey, "");
	}
	UpdateAdvanced();
}

static INT_PTR CALLBACK AdvancedProc(HWND dlg, UINT msg, WPARAM wParam, LPARAM lParam)
{
	switch (msg)
	{
	case WM_INITDIALOG:
		for (int i = 0; i < kCipherCount; i++)
		{
			SetText(dlg, IDC_FKN_CIPHER_NAME0 + i, CipherName(i));
			for (int c = 0; c < 3; c++)
				Item(dlg, IDC_FKN_CIPHER0 + i, CB_ADDSTRING, 0, (LPARAM)kChoiceNames[c]);
			Item(dlg, IDC_FKN_CIPHER0 + i, CB_SETCURSEL, (WPARAM)ChoiceAt(NativeOptions.Ciphers, i), 0);
		}
		for (int i = 0; i < kGroupCount; i++)
		{
			SetText(dlg, IDC_FKN_GROUP_NAME0 + i, GroupName(i));
			for (int c = 0; c < 3; c++)
				Item(dlg, IDC_FKN_GROUP0 + i, CB_ADDSTRING, 0, (LPARAM)kChoiceNames[c]);
			Item(dlg, IDC_FKN_GROUP0 + i, CB_SETCURSEL, (WPARAM)ChoiceAt(NativeOptions.Groups, i), 0);
		}
		Check(dlg, IDC_FKN_CERT_FALLBACK, NativeOptions.CertFallback != 0);
		advancedWin = dlg;
		UpdateAdvanced();
		return TRUE;
	case WM_CTLCOLORSTATIC:
	{
		const int id = GetDlgCtrlID((HWND)lParam);
		if (id >= IDC_FKN_GROUP_NAME0 && id < IDC_FKN_GROUP_NAME0 + 3)
		{
			// Hybrid ML-KEM groups (post-quantum), as in VirtuaNES-K.
			HDC dc = (HDC)wParam;
			const COLORREF bg = GetSysColor(COLOR_3DFACE);
			const bool dark = GetRValue(bg) + GetGValue(bg) + GetBValue(bg) < 384;
			SetTextColor(dc, dark ? RGB(128, 234, 163) : RGB(0, 105, 52));
			SetBkColor(dc, bg);
			return (INT_PTR)GetSysColorBrush(COLOR_3DFACE);
		}
		break;
	}
	case WM_CLOSE:
		ShowWindow(dlg, SW_HIDE);
		return TRUE;
	case WM_DESTROY:
		advancedWin = 0;
		break;
	case WM_COMMAND:
	{
		const int id = LOWORD(wParam);
		if (HIWORD(wParam) == CBN_SELCHANGE && !NativeActive())
		{
			const int sel = (int)Item(dlg, id, CB_GETCURSEL, 0, 0);
			if (id >= IDC_FKN_CIPHER0 && id < IDC_FKN_CIPHER0 + kCipherCount)
				SetChoiceAt(NativeOptions.Ciphers, id - IDC_FKN_CIPHER0, sel);
			else if (id >= IDC_FKN_GROUP0 && id < IDC_FKN_GROUP0 + kGroupCount)
				SetChoiceAt(NativeOptions.Groups, id - IDC_FKN_GROUP0, sel);
			UpdateAdvanced();
			return TRUE;
		}
		switch (id)
		{
		case IDCANCEL:
		case IDOK:
			ShowWindow(dlg, SW_HIDE);
			return TRUE;
		case IDC_FKN_CERTIFICATE:
			ChooseCertificate(dlg);
			return TRUE;
		case IDC_FKN_CERT_FALLBACK:
			NativeOptions.CertFallback = Checked(dlg, IDC_FKN_CERT_FALLBACK);
			return TRUE;
		}
		break;
	}
	}
	return FALSE;
}

// Waiting Games.
static void UpdateDirectory(void)
{
	HWND dlg = directoryWin;
	if (!dlg)
		return;
	const bool idle = !NativeActive();
	Enable(dlg, IDC_FKN_REFRESH, !listing);
	Enable(dlg, IDC_FKN_LIST_GAME, idle);
	Enable(dlg, IDC_FKN_DIRECTORY, idle && !listing);
	Enable(dlg, IDC_FKN_DIRECTORY_TLS, idle && !listing && EncryptionAvailable());
	Enable(dlg, IDC_FKN_JOIN_LISTED, idle && Item(dlg, IDC_FKN_GAMES, LB_GETCURSEL, 0, 0) != LB_ERR);
	if (!idle && NativeSession().IsHost())
	{
		const LobbyInfo lobby = NativeSession().GetLobby();
		if (!lobby.directoryStatus.empty())
			SetText(dlg, IDC_FKN_DIRECTORY_STATUS, "Your game: " + lobby.directoryStatus);
	}
}

static void ReadDirectoryFields(HWND dlg)
{
	std::string dir = GetText(dlg, IDC_FKN_DIRECTORY);
	while (!dir.empty() && dir[dir.size() - 1] == ' ')
		dir.erase(dir.size() - 1);
	SetCfg(NativeOptions.Directory, dir);
	NativeOptions.DirectoryTls = Checked(dlg, IDC_FKN_DIRECTORY_TLS);
	NativeOptions.ListGame = Checked(dlg, IDC_FKN_LIST_GAME);
}

static void Refresh(HWND dlg)
{
	if (listing)
		return;
	ReadDirectoryFields(dlg);
	const std::string dir = NativeOptions.Directory;
	if (dir.empty())
	{
		SetText(dlg, IDC_FKN_DIRECTORY_STATUS, "Enter the waiting-games directory address.");
		return;
	}
	if (listThread.joinable())
		listThread.join();
	listing = true;
	listedGames.clear();
	Item(dlg, IDC_FKN_GAMES, LB_RESETCONTENT, 0, 0);
	SetText(dlg, IDC_FKN_DIRECTORY_STATUS, "Reading the waiting games...");
	const bool tls = NativeOptions.DirectoryTls != 0;
	HWND target = dlg;
	try
	{
		listThread = std::thread([dir, tls, target]() {
			Listed *result = new Listed();
			result->ok = ListGames(dir, tls, result->games, result->error);
			if (!PostMessage(target, kListDone, 0, (LPARAM)result))
				delete result;
		});
	}
	catch (...)
	{
		listing = false;
		SetText(dlg, IDC_FKN_DIRECTORY_STATUS, "Could not start the directory request.");
	}
	UpdateDirectory();
}

static void ShowListed(HWND dlg, Listed *result)
{
	listing = false;
	if (listThread.joinable())
		listThread.join();
	Item(dlg, IDC_FKN_GAMES, LB_RESETCONTENT, 0, 0);
	listedGames.clear();
	if (!result->ok)
	{
		SetText(dlg, IDC_FKN_DIRECTORY_STATUS, result->error.empty() ? "Could not read the waiting-game directory." : result->error);
		UpdateDirectory();
		return;
	}
	listedGames = result->games;
	for (size_t i = 0; i < listedGames.size(); i++)
	{
		const ListedGame &gm = listedGames[i];
		char counts[32] = "";
		if (gm.maxPlayers)
			sprintf(counts, " (%d/%d)", gm.players, gm.maxPlayers);
		std::string row = "v" + gm.version + "  " + (gm.title.empty() ? std::string("(untitled)") : gm.title) + " - " + gm.nick + counts + "  " +
			(gm.transport == Transport::Udp ? "UDP" : "TCP") + "  " + EncryptionName(gm.encryption) +
			(gm.forced ? " (forced)" : "") + "  " + gm.address;
		Item(dlg, IDC_FKN_GAMES, LB_SETHORIZONTALEXTENT, 1800, 0);
		SendDlgItemMessageW(dlg, IDC_FKN_GAMES, LB_ADDSTRING, 0, (LPARAM)Wide(row).c_str());
	}
	SetText(dlg, IDC_FKN_DIRECTORY_STATUS, listedGames.empty() ? "No games are waiting." : "Select a game to join.");
	UpdateDirectory();
}

static void SelectListed(HWND dlg, bool join)
{
	const LRESULT row = Item(dlg, IDC_FKN_GAMES, LB_GETCURSEL, 0, 0);
	if (row < 0 || (size_t)row >= listedGames.size())
		return;
	const ListedGame &gm = listedGames[row];
	listedFingerprint = gm.fingerprint;
	UpdateDirectory();
	UpdateSecurity();
	if (join && !NativeActive())
		Begin(false, gm.address, NativeOptions.Port, gm.transport, gm.fingerprint);
}

static INT_PTR CALLBACK DirectoryProc(HWND dlg, UINT msg, WPARAM wParam, LPARAM lParam)
{
	switch (msg)
	{
	case WM_INITDIALOG:
		Item(dlg, IDC_FKN_DIRECTORY, EM_SETLIMITTEXT, 127, 0);
		SetText(dlg, IDC_FKN_DIRECTORY, NativeOptions.Directory);
		Check(dlg, IDC_FKN_DIRECTORY_TLS, NativeOptions.DirectoryTls != 0 && EncryptionAvailable());
		Check(dlg, IDC_FKN_LIST_GAME, NativeOptions.ListGame != 0);
		Item(dlg, IDC_FKN_GAMES, LB_SETHORIZONTALEXTENT, 1200, 0);
		directoryWin = dlg;
		UpdateDirectory();
		return TRUE;
	case WM_CLOSE:
		ShowWindow(dlg, SW_HIDE);
		return TRUE;
	case WM_DESTROY:
		directoryWin = 0;
		break;
	default:
		if (msg == kListDone)
		{
			Listed *result = (Listed *)lParam;
			ShowListed(dlg, result);
			delete result;
			return TRUE;
		}
		break;
	case WM_COMMAND:
		switch (LOWORD(wParam))
		{
		case IDCANCEL:
		case IDOK:
			ReadDirectoryFields(dlg);
			ShowWindow(dlg, SW_HIDE);
			return TRUE;
		case IDC_FKN_REFRESH:
			Refresh(dlg);
			return TRUE;
		case IDC_FKN_DIRECTORY_TLS:
		case IDC_FKN_LIST_GAME:
			if (!NativeActive())
				ReadDirectoryFields(dlg);
			return TRUE;
		case IDC_FKN_DIRECTORY:
			if (HIWORD(wParam) == EN_KILLFOCUS && !NativeActive())
				ReadDirectoryFields(dlg);
			return TRUE;
		case IDC_FKN_GAMES:
			if (HIWORD(wParam) == LBN_SELCHANGE)
				SelectListed(dlg, false);
			else if (HIWORD(wParam) == LBN_DBLCLK)
				SelectListed(dlg, true);
			return TRUE;
		case IDC_FKN_JOIN_LISTED:
			SelectListed(dlg, true);
			return TRUE;
		}
		break;
	}
	return FALSE;
}

// ---- main window and main loop --------------------------------------------------------------------------
static bool IsLink(const char *text)
{
	return IsJoinLink(text);
}

static void OpenLink(const char *link)
{
	if (UseLegacyTcp())
	{
		MessageBoxW(GUI.hWnd, L"Turn off Legacy TCP in Netplay Options to use join links.", L"Netplay", MB_ICONINFORMATION);
		return;
	}
	std::string address, error;
	Transport transport;
	if (!ParseJoinLink(link ? link : "", address, transport, error))
	{
		MessageBoxW(GUI.hWnd, Wide(error).c_str(), L"Network Play", MB_OK | MB_ICONWARNING);
		return;
	}
	if (NativeActive())
	{
		ShowNetplayConsole();
		return;
	}
	ShowChild(connectWin, IDD_NETCONNECT, ConnectProc);
	if (!connectWin) return;
	const size_t colon = address.rfind(':');
	SetText(connectWin, IDC_HOSTNAME, address.substr(0, colon));
	SetText(connectWin, IDC_PORTNUMBER, address.substr(colon + 1));
	linkTransport = (int)transport;
	SetWindowTextW(connectWin, transport == Transport::Udp ? L"Connect to Server (UDP)" : L"Connect to Server (TCP)");
}

bool NativeDialogMessage(MSG *msg)
{
	HWND wins[] = { netwin, optionsWin, connectWin, securityWin, advancedWin, directoryWin };
	for (size_t i = 0; i < _countof(wins); i++)
	{
		if (wins[i] && (msg->hwnd == wins[i] || IsChild(wins[i], msg->hwnd)) && IsDialogMessage(wins[i], msg))
			return true;
	}
	return false;
}

bool NativeLink(const char *text)
{
    if (!IsLink(text)) return false;
    OpenLink(text);
    return true;
}

void NativeShutdown()
{
    NativeDisconnect("");
    if (listThread.joinable()) listThread.join();
    MSG msg;
    while (PeekMessage(&msg, NULL, kListDone, kListDone, PM_REMOVE))
        delete reinterpret_cast<Listed *>(msg.lParam);
}

bool NativeCommand(WORD id)
{
	// Leave the original commands to the Win32 Snes9x handlers in legacy mode.
	if (UseLegacyTcp())
		return id == ID_S9_WAITING_GAMES || id == ID_S9_SESSION;
	switch (id)
	{
	case ID_NETPLAY_SERVER:
		if (!NativeActive())
			Begin(true, "", NativeOptions.Port, PreferredTransport());
		else if (NativeSession().IsHost())
			NativeDisconnect("You stopped hosting.");
		return true;
	case ID_NETPLAY_CONNECT:
		if (!NativeActive())
			ShowChild(connectWin, IDD_NETCONNECT, ConnectProc);
		return true;
	case ID_NETPLAY_OPTIONS:
		ShowChild(optionsWin, IDD_S9_OPTIONS, OptionsProc);
		return true;
	case ID_S9_SESSION:
		if (NativeActive()) ShowNetplayConsole();
		return true;
	case ID_S9_WAITING_GAMES:
		ShowChild(directoryWin, IDD_FKN_DIRECTORY, DirectoryProc);
		return true;
	case ID_NETPLAY_DISCONNECT:
		NativeDisconnect("You left the session.");
		return true;
	default:
		return false;
	}
}
