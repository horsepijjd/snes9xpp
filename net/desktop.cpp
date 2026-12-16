// Desktop Snes9x++ adapter. All core calls run on the emulation thread.
#include "desktop.h"
#include "rollback.h"
#include "netutil.h"
#include "../snes9x.h"
#include "../memmap.h"
#include "../kaillera/native.h"
#include "../movie.h"
#include "../controls.h"
#include "../cpuexec.h"
#include "../snapshot.h"
#include "../chat.h"
#include "../display.h"
#include "../stream.h"
#include "../apu/apu.h"
#include "../gfx.h"
#include "../cheats.h"
#include "../win32/kaillera_game_names.h"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>

namespace s9desktop {
using namespace snes9xpp::net;
namespace {
#include "core_state.h"

Session session;
FrameController controller;
std::atomic<bool> connected(false);
bool playing, replaying, executing, fromState;
bool oldCheats, oldMultitap;
struct Port { controllers type; int8 a,b,c,d; } ports[2];
Bytes previous;
uint8_t hosted[32];
std::mutex guard;
std::string message = "Disconnected";
std::vector<ListedGame> entries;
struct Request { std::string command; ListedGame listed; };
std::vector<Request> pending;

std::string configPath()
{
    const auto home = std::getenv("HOME");
    return home ? std::string(home) + "/.snes9xpp-netplay" : "";
}

bool valid(const Option &field)
{
    const auto &s = field.value;
    if (s.size() > 255 || s.find_first_of("\r\n") != std::string::npos) return false;
    if (field.key == "port")
        return s.size() <= 5 && s.find_first_not_of("0123456789") == std::string::npos &&
               atoi(s.c_str()) >= 1024 && atoi(s.c_str()) <= 65535;
    return field.choices.empty() ||
        std::find(field.choices.begin(), field.choices.end(), s) != field.choices.end();
}

Options load()
{
    const std::vector<std::string> toggle = {"off","on"};
    std::vector<std::string> delays{"auto"};
    for (int n=0; n<=kMaxDelay; ++n) delays.push_back(std::to_string(n));
    Options result = {
        {"name","Username","Player",{}}, {"port","Port","4046",{}},
        {"protocol","Protocol","TCP",{"TCP","UDP"}},
        {"encryption","Encryption","None",{"None","Data","Game"}},
        {"force","Force encryption","off",toggle},
        {"rollback","Rollback","off",toggle}, {"delay","Input delay","auto",delays},
        {"players","Maximum players","2",{"2","3","4"}},
        {"separate","Individual delays","off",toggle},
        {"spectate","Join as spectator","off",toggle},
        {"spectators","Allow spectators","on",toggle},
        {"late","Allow joins during play","off",toggle},
        {"states","Allow state transfer","on",toggle},
        {"current","Start from current state","off",toggle},
        {"rom","Allow ROM transfer","off",toggle},
        {"directory","Directory address","",{}},
        {"tls","TLS directory","on",toggle},
        {"list","List my game","off",toggle},
        {"cert","Certificate (PEM)","",{}}, {"key","Private key file","",{}}
    };
    std::ifstream file(configPath());
    std::string line;
    while (std::getline(file,line))
        for (auto &field : result)
            if (line.find(field.key + "=") == 0)
            {
                auto changed = field;
                changed.value = line.substr(field.key.size()+1);
                if (valid(changed)) field = changed;
            }
    return result;
}

Options &prefs()
{
    static Options fields = load();
    return fields;
}

std::string get(const Options &fields, const std::string &key)
{
    for (const auto &field : fields)
        if (field.key == key) return field.value;
    return {};
}

void notify(const std::string &text)
{
    { std::lock_guard<std::mutex> lock(guard); message = text; }
    S9xChatDisplay(nullptr, text.c_str());
}

void stop(const std::string &reason)
{
    if (!connected.exchange(false)) return;
    session.Close();
    if (playing)
    {
        playing = false;
        ApplySettings(previous);
        Settings.MultiPlayer5Master = oldMultitap;
        for (int i=0; i<2; ++i)
        {
            const auto &p = ports[i];
            S9xSetController(i,p.type,p.a,p.b,p.c,p.d);
        }
        S9xVerifyControllers();
        Settings.ApplyCheats = oldCheats;
        if (oldCheats) S9xCheatsEnable();
    }
    if (!reason.empty()) notify(reason);
}

void run(const uint16_t *pads, uint8_t mask, bool replay)
{
    uint16 local[8];
    for (int i=0; i<8; ++i)
    {
        local[i] = MovieGetJoypad(i);
        MovieSetJoypad(i, i < kMaxPlayers && (mask & (1 << i)) ? pads[i] : 0);
    }
    executing = true;
    replaying = replay;
    IPPU.RenderThisFrame = !replay;
    S9xMainLoop();
    replaying = executing = false;
    for (int i=0; i<8; ++i) MovieSetJoypad(i,local[i]);
}

bool start(StartInfo &info)
{
    if (!info.rom.empty())
    {
#ifdef __LIBRETRO__
        // The frontend owns the loaded image and persistent memory.
        return false;
#else
        if (info.rom.size() < 0x8000) return false;
        if (!Settings.BlockSRAMSave && Memory.CalculatedSize)
            Memory.SaveSRAM(S9xGetFilename(".srm",SRAM_DIR).c_str());
        Settings.BlockSRAMSave = true;
        if (!Memory.LoadROMMem(info.rom.data(),(uint32)info.rom.size(),"NetworkGame.sfc")) return false;
#endif
    }
    if (memcmp(info.romSha,Memory.ROMSHA256,32) ||
        (info.state.empty() && info.save.size() != Memory.SRAM_SIZE)) return false;
    previous = CaptureSettings();
    if (!ApplySettings(info.settings)) return false;
    playing = true;
    oldCheats = Settings.ApplyCheats;
    if (oldCheats) { Settings.ApplyCheats = false; S9xCheatsDisable(); }
    oldMultitap = Settings.MultiPlayer5Master;
    for (int i=0; i<2; ++i)
    {
        auto &p = ports[i];
        S9xGetController(i,&p.type,&p.a,&p.b,&p.c,&p.d);
    }
    Settings.MultiPlayer5Master = info.players > 2;
    S9xSetController(0,CTL_JOYPAD,0,-1,-1,-1);
    if (info.players > 2) S9xSetController(1,CTL_MP5,1,2,3,4);
    else S9xSetController(1,CTL_JOYPAD,1,-1,-1,-1);
    S9xVerifyControllers();
    if (!info.host) Settings.BlockSRAMSave = true;
    Settings.Paused = Settings.FrameAdvance = Settings.Rewinding = false;
    if (info.state.empty())
    {
        memcpy(Memory.SRAM,info.save.data(),info.save.size());
        S9xReset();
    }
    FrameCallbacks cb;
    cb.saveState = SaveState;
    cb.loadState = [](uint32_t,const Bytes &s) { return LoadState(s,true); };
    cb.loadHostState = [](uint32_t,const Bytes &s) { return LoadState(s,false); };
    cb.runVisible = [](uint32_t,const uint16_t *p,uint8_t m) { run(p,m,false); };
    cb.runSilent = [](uint32_t,const uint16_t *p,uint8_t m) { run(p,m,true); };
    cb.confirmed = [](const ConfirmedFrame &f) {
        for (const auto &line : f.chat) S9xChatDisplay(line.nick.c_str(),line.text.c_str());
    };
    return controller.Start(session,info,cb);
}

void begin(bool host, std::string address, const ListedGame *listed)
{
    if (connected || Settings.NetPlay || Settings.NetPlayServer || S9xKailleraConnected() ||
        S9xKailleraIsActive() || S9xMovieActive())
        return notify("Leave the current session or movie first.");
    if (!Memory.CalculatedSize || Settings.StopEmulation) return notify("Load a cartridge first.");
    const auto fields = options();
    auto value = [&](const char *key) { return get(fields,key); };
    auto enabled = [&](const char *key) { return value(key) == "on"; };
    Setup setup;
    setup.host = host;
    setup.nick = value("name");
    setup.transport = value("protocol") == "UDP" ? Transport::Udp : Transport::Tcp;
    setup.port = (uint16_t)atoi(value("port").c_str());
    setup.inputDelay = value("delay") == "auto" ? -1 : atoi(value("delay").c_str());
    setup.allowStateTransfer = enabled("states");
    setup.allowRomTransfer = enabled("rom");
#ifdef __LIBRETRO__
    if (!host) setup.allowRomTransfer = false;
#endif
    setup.encryption.level = value("encryption") == "Game" ? Encryption::All :
        value("encryption") == "Data" ? Encryption::Data : Encryption::None;
    setup.encryption.force = enabled("force");
    setup.encryption.certificateFile = value("cert");
    setup.encryption.privateKeyFile = value("key").empty() ? value("cert") : value("key");
    setup.encryption.fallbackToGeneratedCertificate = value("cert").empty();
    setup.maxPlayers = atoi(value("players").c_str());
    setup.allowSpectators = enabled("spectators");
    setup.allowLateJoin = enabled("late");
    setup.startFromState = enabled("current");
    setup.rollback = enabled("rollback");
    setup.separateDelay = setup.maxPlayers>2 && enabled("separate");
    setup.spectate = !host && enabled("spectate");
    setup.pal = Settings.PAL;
    memcpy(setup.romSha,Memory.ROMSHA256,32);
    if (host)
    {
        if ((setup.allowLateJoin || setup.startFromState) && !setup.allowStateTransfer)
            return notify("Enable state transfer for current state or late joins.");
        memcpy(hosted,setup.romSha,32);
        setup.title = S9xKailleraGameName();
        if (setup.allowRomTransfer) setup.rom.assign(Memory.ROM,Memory.ROM+Memory.CalculatedSize);
        if (enabled("list"))
        {
            setup.directory = value("directory");
            if (setup.directory.empty()) return notify("Enter a directory address in Options.");
            setup.directoryTls = enabled("tls");
        }
    }
    else if (listed)
    {
        setup.address = listed->address;
        setup.transport = listed->transport;
        setup.expectedFingerprint = listed->fingerprint;
    }
    else if (IsJoinLink(address.c_str()))
    {
        std::string error;
        if (!ParseJoinLink(address,setup.address,setup.transport,error)) return notify(error);
    }
    else setup.address = address;
    fromState = setup.startFromState;
    connected = session.Begin(setup);
    notify(connected ? (host ? "Hosting. Use Start Game when ready." : "Connecting...") : session.Error());
}

void command(const Request &request)
{
    std::istringstream stream(request.command);
    std::string verb, arg;
    stream >> verb;
    std::getline(stream >> std::ws,arg);
    if (verb == "host") return begin(true,{},nullptr);
    if (verb == "join") return begin(false,arg,nullptr);
    if (verb == "listed") return begin(false,{},&request.listed);
    if (verb == "leave") return stop("Disconnected");
    if (verb == "status") return notify(status());
    if (verb == "trust" && connected && !session.GetLobby().pendingFingerprint.empty())
        return session.ConfirmFingerprint(arg == "yes");
    if (verb == "chat" && connected)
    {
        if (!session.Spectating()) session.SendChat(arg);
        return;
    }
    if (verb == "start")
    {
        if (!connected || !session.IsHost() || !session.CanStart())
            return notify("Wait for the players to join.");
        if (memcmp(hosted,Memory.ROMSHA256,32)) return stop("Hosted cartridge changed.");
        StartData data;
        data.settings = CaptureSettings();
        if (fromState)
        {
            if (!SaveState(0,data.state)) return notify("Could not capture state.");
        }
        else data.save.assign(Memory.SRAM,Memory.SRAM + Memory.SRAM_SIZE);
        if (!session.StartGame(data)) notify("Could not start the game.");
        return;
    }
    if (verb == "set")
    {
        auto fields = options();
        for (auto &field : fields)
        {
            if (arg.find(field.key + " ") != 0) continue;
            field.value = arg.substr(field.key.size()+1);
            auto error = configure(fields);
            return notify(error.empty() ? field.label+" = "+field.value : error);
        }
        return notify("Use /net set option value. See README for option names.");
    }
    if (verb == "waiting")
    {
        auto result = waiting(entries);
        if (!result.empty()) return notify(result);
        for (size_t i=0; i<entries.size(); ++i)
            notify(std::to_string(i+1)+" "+describe(entries[i]));
        return notify(std::to_string(entries.size())+" waiting games. /net game N to join.");
    }
    if (verb == "game" || verb == "show")
    {
        const auto n = std::strtoul(arg.c_str(),nullptr,10);
        if (!n || n>entries.size()) return notify("Select a listed game by number.");
        if (verb == "show") return notify(describe(entries[n-1]));
        return begin(false,{},&entries[n-1]);
    }
    notify("/net host | join HOST:PORT | start | waiting | game N | set KEY VALUE | status | leave");
}
} // namespace

Options options()
{
    std::lock_guard<std::mutex> lock(guard);
    return prefs();
}

std::string configure(Options values)
{
    for (const auto &field : values)
        if (!valid(field)) return "Invalid "+field.label;
    std::lock_guard<std::mutex> lock(guard);
    prefs() = values;
    std::ofstream file(configPath());
    for (const auto &field : values) file << field.key << '=' << field.value << '\n';
    file.close();
    return file ? "" : "Options applied for this run only.";
}

void submit(const std::string &text)
{
    std::lock_guard<std::mutex> lock(guard);
    pending.push_back({text,{}});
}

void join(const ListedGame &game)
{
    std::lock_guard<std::mutex> lock(guard);
    pending.push_back({"listed",game});
}

std::string waiting(std::vector<ListedGame> &games)
{
    const auto fields = options();
    const auto address = get(fields,"directory");
    games.clear();
    if (address.empty()) return "Set the directory address in Netplay Options first.";
    std::string error;
    if (!ListGames(address,get(fields,"tls")=="on",games,error)) return error;
    return games.empty() ? "No waiting games." : "";
}

std::string describe(const ListedGame &game)
{
    return game.title+" - "+game.nick+" ("+std::to_string(game.players)+"/"+
        std::to_string(game.maxPlayers)+") "+(game.transport==Transport::Udp ? "UDP " : "TCP ")+
        EncryptionName(game.encryption)+" "+game.address;
}

std::string status()
{
    std::lock_guard<std::mutex> lock(guard);
    return message;
}

bool active() { return connected; }
bool silent() { return replaying; }
void disconnect()
{
    { std::lock_guard<std::mutex> lock(guard); pending.clear(); }
    stop("Disconnected");
}

bool loadSlot(const char *filename)
{
    if (!playing || !session.IsHost() || !session.StatesAllowed()) return false;
    STREAM stream = nullptr;
    if (!S9xOpenSnapshotFile(filename,TRUE,&stream)) return false;
    Bytes state;
    uint8_t block[16384];
    while (state.size() <= kStateLimit)
    {
        size_t n = stream->read(block,sizeof(block));
        if (!n || n>sizeof(block)) break;
        state.insert(state.end(),block,block+n);
    }
    S9xCloseSnapshotFile(stream);
    return session.RequestStateLoad(state);
}

bool frame()
{
    if (executing) return false;
    std::vector<Request> requests;
    { std::lock_guard<std::mutex> lock(guard); requests.swap(pending); }
    for (const auto &request : requests) command(request);
    if (!connected) return false;
    Event event;
    while (connected && session.PollEvent(event))
    {
        if (event.type == EventType::Ended)
            stop(event.text.empty() ? "Session ended." : event.text);
        else if (event.type == EventType::Started)
        {
            StartInfo info;
            if (!session.TakeStartInfo(info) || !start(info)) stop("Could not synchronize cartridge or state.");
            else notify(session.Spectating() ? "Watching" : "Playing");
        }
        else if (event.type == EventType::LobbyChat) S9xChatDisplay(nullptr,event.text.c_str());
        else if (event.type == EventType::TrustPrompt)
            notify("Unverified host. Check SHA-256 before /net trust yes\n"+session.GetLobby().pendingFingerprint);
        else if (event.type == EventType::LobbyChanged && !playing)
        {
            const auto lobby = session.GetLobby();
            if (!lobby.pendingFingerprint.empty()) continue;
            std::string text = std::to_string(lobby.players)+" players, "+std::to_string(lobby.spectators)+
                " spectators  "+EncryptionName(lobby.encryption)+" "+lobby.directoryStatus;
            if (lobby.canStart) text += "  Ready to start";
            if (status()!=text) notify(text);
        }
    }
    if (!playing) return false;
    const auto result = controller.Tick(MovieGetJoypad(0),4);
    if (result == TickResult::Failed) stop(controller.Error());
    else if (result == TickResult::Ended) stop("Session ended.");
    return true;
}
} // namespace s9desktop
