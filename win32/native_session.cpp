// Snes9x++ frontend for the portable session and frame controller.
// Only the emulation thread touches the SNES core.
#include "kaillera.h"
#include "kaillera_game_names.h"
#include "native_netplay.h"
#include "native_session.h"
#include "../net/rollback.h"
#include "../net/netutil.h"
#include "../snes9x.h"
#include "../memmap.h"
#include "../cheats.h"
#include "../movie.h"
#include "../cpuexec.h"
#include "../snapshot.h"
#include "../chat.h"
#include "../display.h"
#include "../stream.h"
#include "../apu/apu.h"
#include "../gfx.h"

extern uint32 joypads[8];
void S9xWinScanJoypads();
void ChangeInputDevice();

using namespace snes9xpp::net;

namespace {
Session session;
FrameController controller;
bool active, playing, silent, startFromState, polling;
bool previousCheats;
int previousController;
uint8_t cartridge[32];
Bytes previousSettings;
std::string lastChat;

#include "../net/core_state.h"

void Run(const uint16_t* pads, uint8_t mask, bool replay)
{
    for (int i = 0; i < 8; ++i)
        MovieSetJoypad(i, i < kMaxPlayers && (mask & (1 << i)) ? pads[i] : 0);
    silent = replay;
    IPPU.RenderThisFrame = !replay;
    S9xMainLoop();
    if (replay) S9xClearSamples();
    silent = false;
}

bool Start(StartInfo& info)
{
    if (!info.rom.empty()) {
        if (info.rom.size() < 0x8000) return false;
        if (!Settings.StopEmulation && !GUI.BlockSRAMSave)
            Memory.SaveSRAM(S9xGetFilename(".srm", SRAM_DIR).c_str());
        GUI.BlockSRAMSave = true;
        Settings.StopEmulation = !Memory.LoadROMMem(info.rom.data(), (uint32)info.rom.size(), "NetworkGame.sfc");
    }
    if (Settings.StopEmulation || memcmp(info.romSha, Memory.ROMSHA256, 32) ||
        (!info.save.empty() && info.save.size() != Memory.SRAM_SIZE)) return false;
    previousSettings = CaptureSettings();
    if (!ApplySettings(info.settings)) return false;

    playing = true;
    previousController = GUI.ControllerOption;
    previousCheats = Settings.ApplyCheats;
    if (previousCheats) {
        Settings.ApplyCheats = false;
        S9xCheatsDisable();
    }
    if (!info.host) GUI.BlockSRAMSave = true;
    GUI.ControllerOption = info.players > 2 ? SNES_MULTIPLAYER5 : SNES_JOYPAD;
    ChangeInputDevice();
    Settings.Paused = Settings.FrameAdvance = Settings.Rewinding = false;
    S9xClearPause(PAUSE_INACTIVE_WINDOW);
    if (info.state.empty()) {
        if (info.save.size() != Memory.SRAM_SIZE) return false;
        memcpy(Memory.SRAM, info.save.data(), info.save.size());
        S9xReset();
    }
    FrameCallbacks callbacks;
    callbacks.saveState = SaveState;
    callbacks.loadState = [](uint32_t, const Bytes& state) { return LoadState(state, true); };
    callbacks.loadHostState = [](uint32_t, const Bytes& state) { return LoadState(state, false); };
    callbacks.runVisible = [](uint32_t, const uint16_t* pads, uint8_t mask) { Run(pads, mask, false); };
    callbacks.runSilent = [](uint32_t, const uint16_t* pads, uint8_t mask) { Run(pads, mask, true); };
    callbacks.confirmed = [](const ConfirmedFrame& frame) {
        for (const auto& line : frame.chat) S9xChatDisplay(line.nick.c_str(), line.text.c_str());
    };
    if (!controller.Start(session, info, callbacks)) return false;
    S9xSetSoundMute(GUI.Mute || Settings.ForcedPause);
    SetForegroundWindow(GUI.hWnd);
    return true;
}
} // namespace

Session& NativeSession() { return session; }
bool NativeActive() { return active; }
bool NativeInGame() { return playing; }
bool NativeSilent() { return silent; }

bool NativeBegin(Setup options, std::string& error)
{
    if (active || Settings.NetPlay || Settings.NetPlayServer || S9xKailleraIsClientOpen() ||
        S9xKailleraIsActive() || S9xMovieActive() || GUI.AVIOut) {
        error = "Close the current network session, movie or recording first.";
        return false;
    }
    if (!Settings.StopEmulation) {
        memcpy(options.romSha, Memory.ROMSHA256, 32);
        options.pal = Settings.PAL;
    }
    if (options.host) {
        if (Settings.StopEmulation) { error = "Load a cartridge first."; return false; }
        memcpy(cartridge, options.romSha, 32);
        const char* name = KailleraGameNameForSHA256(cartridge);
        if (!name) name = KailleraGameNameForCRC(Memory.CalculatedSize, Memory.ROMCRC32);
        options.title = name ? name : Memory.ROMName;
        if (options.allowRomTransfer)
            options.rom.assign(Memory.ROM, Memory.ROM + Memory.CalculatedSize);
        if (options.allowLateJoin && !options.allowStateTransfer) {
            error = "Enable state transfer for joins during play.";
            return false;
        }
    }
    startFromState = options.startFromState;
    lastChat.clear();
    active = session.Begin(options);
    if (!active) error = session.Error();
    return active;
}

bool NativeStartGame(std::string& error)
{
    StartData start;
    if (Settings.StopEmulation || memcmp(Memory.ROMSHA256, cartridge, 32)) {
        error = "The hosted cartridge changed. Reconnect to host it.";
        return false;
    }
    start.settings = CaptureSettings();
    if (startFromState) {
        if (!SaveState(0, start.state)) { error = "Unable to capture the current state."; return false; }
    } else {
        start.save.assign(Memory.SRAM, Memory.SRAM + Memory.SRAM_SIZE);
    }
    if (session.StartGame(start)) return true;
    error = "Wait for all players to finish connecting.";
    return false;
}

void NativeDisconnect(const std::string& reason)
{
    if (!active) return;
    active = false;
    session.Close();
    if (playing) {
        playing = false;
        ApplySettings(previousSettings);
        GUI.ControllerOption = previousController;
        ChangeInputDevice();
        Settings.ApplyCheats = previousCheats;
        if (previousCheats) S9xCheatsEnable();
        for (int i = 0; i < 8; ++i) MovieSetJoypad(i, 0);
        Settings.Rewinding = false;
        // Guests keep save protection until their next offline ROM load.
    }
    if (!reason.empty()) {
        NativeNotify(reason);
        S9xChatDisplay(nullptr, reason.c_str());
    }
}

void NativePoll()
{
    if (!active || polling) return;
    polling = true;
    Event event;
    while (active && session.PollEvent(event)) {
        switch (event.type) {
        case EventType::TrustPrompt: {
            bool trusted = NativeTrust(session.GetLobby().pendingFingerprint);
            if (active) session.ConfirmFingerprint(trusted);
            break;
        }
        case EventType::Started: {
            StartInfo info;
            if (!session.TakeStartInfo(info) || !Start(info))
                NativeDisconnect("Could not synchronize the cartridge, settings or state.");
            break;
        }
        case EventType::LobbyChat:
            lastChat = event.text;
            S9xChatDisplay(nullptr, event.text.c_str());
            break;
        case EventType::Ended:
            NativeDisconnect(event.text.empty() ? "Session ended." : event.text);
            break;
        default: break;
        }
    }
    polling = false;
}

bool NativeTick()
{
    S9xWinScanJoypads();
    const auto result = controller.Tick((uint16_t)joypads[0], 4);
    if (result == TickResult::Failed) NativeDisconnect(controller.Error());
    if (result == TickResult::Ended) NativeDisconnect(session.Error().empty() ? "Session ended." : session.Error());
    return result == TickResult::Ran;
}

void NativeLoadSlot(const char* filename)
{
    if (!playing || !session.IsHost() || !session.StatesAllowed()) {
        S9xSetInfoString("State loading requires a host and state transfer on every peer.");
        return;
    }
    // Queue the decompressed snapshot for the same confirmed frame on every
    // peer. Never load it into the host's speculative timeline first.
    STREAM stream = nullptr;
    if (!S9xOpenSnapshotFile(filename, TRUE, &stream)) {
        S9xSetInfoString("Cannot open the save state.");
        return;
    }
    Bytes state;
    uint8_t block[16384];
    while (state.size() <= kStateLimit) {
        size_t n = stream->read(block, sizeof(block));
        if (n == 0 || n > sizeof(block)) break;
        state.insert(state.end(), block, block + n);
    }
    S9xCloseSnapshotFile(stream);
    if (!session.RequestStateLoad(state))
        S9xSetInfoString("Could not queue the save state.");
}

void NativeSendChat(const std::string& text)
{
    if (session.Spectating()) S9xChatDisplay(nullptr, "Spectators cannot send chat.");
    else session.SendChat(text);
}

std::string NativeStatusText()
{
    LobbyInfo lobby = session.GetLobby();
    if (lobby.phase == Phase::Connecting) return "Connecting...";
    std::string status = playing ? (session.Spectating() ? "Watching" : "Playing") :
        (lobby.starting ? "Starting..." : "Waiting");
    status += "  " + std::to_string(lobby.players) + (lobby.players == 1 ? " player, " : " players, ") +
        std::to_string(lobby.spectators) + (lobby.spectators == 1 ? " spectator" : " spectators") +
        "  |  " + (lobby.rollback ? "Rollback" : "Delay") + "  |  " + EncryptionName(lobby.encryption);
    if (playing) status += "  |  Frame " + std::to_string(controller.ConfirmedFrames());
    if (!lobby.directoryStatus.empty()) status += "  |  " + lobby.directoryStatus;
    if (!playing && !lastChat.empty()) status += "\r\n" + lastChat;
    return status;
}
