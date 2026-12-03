#include "native.h"
#include "directory.h"
#include "krec.h"
#include "../n02/core/p2p_core.h"

#include "../n02/kcore/kaillera_core.h"
#include "bml.h"
#include "chat.h"
#include "cheats.h"
#include "controls.h"
#include "cpuexec.h"
#include "display.h"
#include "memmap.h"
#include "movie.h"
#include "snes9x.h"
#include "snapshot.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <sstream>
#include <zlib.h>

namespace
{
constexpr char app_name[] = "Snes9x++ 0.2";
constexpr int payload_size = 5;
constexpr int max_players = 8;
constexpr uint32 max_startup_size = 0x82000;
constexpr uint32 sync_state_bit = 0x20000000;
constexpr uint32 max_snapshot_size = 32 * 1024 * 1024;

enum TransferPhase : uint8
{
    TransferNone,
    TransferBegin,
    TransferChunk,
    TransferEnd
};

using Frame = std::array<uint8, payload_size * max_players>;
using Clock = std::chrono::steady_clock;

std::vector<S9xKailleraRoom> rooms;
std::vector<std::string> lobby_chat;
std::vector<std::string> room_chat;
std::vector<S9xKailleraUser> lobby_users, room_users;
std::string connection_address, notice;
bool peer_ready = false;
std::string nickname;
std::string room_name;
std::string cached_rom_path;
std::string cached_game_name;
std::array<uint8, 32> cached_rom_hash;
std::array<std::string, max_players> player_names;
Clock::time_point login_deadline;
bool connected = false;
bool in_room = false;
bool hosting = false;
std::atomic<bool> active{false};
bool starting = false;
bool peer_mode = false;
bool peer_lost = false;
bool lobby_compatible = true;
bool replay_mode = false;
std::vector<uint8> original_sram;
bool original_sram_block = false;
bool original_sram_modified = false;
std::string pending_game;
std::string pending_owner;
std::string next_recording;
KailleraDirectory command_results;
int command_request = -1;
KailleraRecording krec;
KailleraReplay replay;
bool playing = false;
bool recording = false;
bool state_transfer_disabled = false;
bool state_signal_seen = false;
std::vector<uint8> outgoing_state;
int player = 0;
int players = 0;

struct Port
{
    controllers type;
    int8 ids[4];
};

Port original_ports[2];
SSettings prior_settings;
bool have_prior_settings = false;

struct SRAMTransfer
{
    std::vector<uint8> bytes;
    uint32 id = 0;
    size_t offset = 0;
    uint8 acknowledgments = 0;
    TransferPhase phase = TransferNone;
    bool sending = false;
    Clock::time_point deadline;
    Clock::time_point retry;
};
SRAMTransfer sram_transfer;
uint32 transfer_serial = 0;

void status(const char *message)
{
    notice = message;
    S9xSetInfoString(message);
}

bool apply_snapshot(const std::vector<uint8> &data);

std::vector<uint8> freeze_state()
{
    const auto size = S9xFreezeSize();
    if (!size || size > max_snapshot_size)
        return {};
    std::vector<uint8> raw(size);
    uLongf length = compressBound(size);
    std::vector<uint8> data(4 + length);
    WRITE_DWORD(data.data(), size);
    if (!S9xFreezeGameMem(raw.data(), size) || compress(data.data() + 4, &length, raw.data(), size) != Z_OK)
        return {};
    data.resize(4 + length);
    return data;
}

void save_recorded_state()
{
    if (krec && !krec.snapshot(freeze_state()))
    {
        krec.close();
        status("Unable to save state in the Kaillera recording.");
    }
}

void end_game()
{
    if (!active)
        return;

    const bool was_replay = replay_mode;
    active = false;
    if (!krec.close())
        status("Unable to finish the Kaillera recording.");
    if (replay_mode)
    {
        if (original_sram.size() == Memory.SRAMStorage.size())
            std::copy(original_sram.begin(), original_sram.end(), Memory.SRAMStorage.begin());
        original_sram.clear();
        Settings.BlockSRAMSave = original_sram_block;
        CPU.SRAMModified = original_sram_modified;
        replay_mode = false;
        replay = {};
    }
    starting = false;
    outgoing_state.clear();
    state_signal_seen = false;
    sram_transfer = {};
    if (have_prior_settings)
    {
        Settings.SuperFXClockMultiplier = prior_settings.SuperFXClockMultiplier;
        Settings.InterpolationMethod = prior_settings.InterpolationMethod;
        Settings.OverclockMode = prior_settings.OverclockMode;
        Settings.OneClockCycle = prior_settings.OneClockCycle;
        Settings.OneSlowClockCycle = prior_settings.OneSlowClockCycle;
        Settings.TwoClockCycles = prior_settings.TwoClockCycles;
        Settings.MaxSpriteTilesPerLine = prior_settings.MaxSpriteTilesPerLine;
        Settings.BlockInvalidVRAMAccessMaster = prior_settings.BlockInvalidVRAMAccessMaster;
        Settings.BlockInvalidVRAMAccess = prior_settings.BlockInvalidVRAMAccess;
        Settings.SeparateEchoBuffer = prior_settings.SeparateEchoBuffer;
        Settings.MultiPlayer5Master = prior_settings.MultiPlayer5Master;
        Settings.ApplyCheats = prior_settings.ApplyCheats;
        if (Settings.ApplyCheats)
            S9xCheatsEnable();
        have_prior_settings = false;
    }
    if (playing)
    {
        if (Settings.AutoStopMovieOnNetplayEnd && recording && S9xMovieRecording())
            S9xMovieStop(false);
        for (int i = 0; i < 2; i++)
        {
            const auto &port = original_ports[i];
            S9xSetController(i, port.type, port.ids[0], port.ids[1], port.ids[2], port.ids[3]);
        }
        S9xVerifyControllers();
    }
    playing = false;
    recording = false;
    status(was_replay ? "Kaillera recording ended." : "Kaillera game ended.");
}

void drop_game()
{
    if (replay_mode)
        end_game();
    else if (peer_mode)
        p2p_drop_game();
    else
        kaillera_game_drop();
}

int play_next(Frame &frame)
{
    std::vector<uint8> data;
    for (;;)
    {
        switch (replay.next(data))
        {
        case KailleraReplay::Frame:
            if (data.size() > frame.size() || data.size() % payload_size)
                return -1;
            std::copy(data.begin(), data.end(), frame.begin());
            return data.size();
        case KailleraReplay::Snapshot:
            if (!apply_snapshot(data))
                return -1;
            Settings.BlockSRAMSave = true;
            break;
        case KailleraReplay::Chat:
        {
            const auto split = std::find(data.begin(), data.end(), 0);
            if (split != data.end() && data.back() == 0 && split + 1 < data.end())
                S9xChatDisplay(reinterpret_cast<const char *>(data.data()),
                               reinterpret_cast<const char *>(data.data() + (split - data.begin()) + 1));
            break;
        }
        default:
            return -1;
        }
    }
}

int exchange(Frame &frame)
{
    if (!active)
        return -1;
    const int length = replay_mode ? play_next(frame) : peer_mode ? p2p_modify_play_values(frame.data(), payload_size) :
                                 kaillera_modify_play_values(frame.data(), payload_size);
    if (length < 0 || (length > 0 && (length % payload_size || length > (int)frame.size())))
    {
        if (active)
            drop_game();
        return -1;
    }
    if (krec && !krec.add(1, frame.data(), length))
    {
        krec.close();
        status("Unable to write the Kaillera recording.");
    }
    return length / payload_size;
}

void record_chat(const char *name, const char *message)
{
    if (krec)
    {
        std::string entry(name);
        entry += char(0);
        entry += message;
        entry += char(0);
        if (!krec.add(3, entry.data(), entry.size()))
        {
            krec.close();
            status("Unable to write the Kaillera recording.");
        }
    }
}

void display_lobby_chat(const char *name, const char *message, bool room = false)
{
    auto &chat = room ? room_chat : lobby_chat;
    if (chat.size() >= 80)
        chat.erase(chat.begin());
    chat.emplace_back(std::string(name) + ": " + message);
    S9xChatDisplay(name, message);
}

size_t sram_size()
{
    return Memory.SRAMMask ? std::min<size_t>(Memory.SRAMMask + size_t(1), Memory.SRAMStorage.size()) : 0;
}

std::vector<uint8> startup_data()
{
    const size_t name_size = std::min<size_t>(nickname.size(), 31);
    std::vector<uint8> data(37 + name_size);
    data[5] = Settings.KailleraDisableStateTransfer;
    data[36] = static_cast<uint8>(name_size);
    std::copy_n(nickname.begin(), name_size, data.begin() + 37);

    if (player == 1)
    {
        data[0] = 4; // Clear SRAM unless the host sends its data.
        data[1] = 1;
        data[2] = Settings.BlockInvalidVRAMAccessMaster;
        data[3] = Settings.BlockInvalidVRAMAccess;
        data[4] = Settings.SeparateEchoBuffer;
        const uint32 hacks[] = {Settings.SuperFXClockMultiplier, uint32(Settings.InterpolationMethod),
            uint32(Settings.OverclockMode),
            uint32(Settings.OneClockCycle ? Settings.OneClockCycle : 6),
            uint32(Settings.OneSlowClockCycle ? Settings.OneSlowClockCycle : 8),
            uint32(Settings.TwoClockCycles ? Settings.TwoClockCycles : 12),
            uint32(Settings.MaxSpriteTilesPerLine)};
        for (size_t i = 0; i < sizeof(hacks) / sizeof(hacks[0]); i++)
            WRITE_DWORD(data.data() + 6 + i * 4, hacks[i]);

        const auto raw_size = static_cast<uLong>(sram_size());
        if (Settings.KailleraTransferSRAM && raw_size)
        {
            const size_t offset = data.size();
            uLongf compressed = compressBound(raw_size);
            data.resize(offset + 8 + compressed);
            if (compress(data.data() + offset + 8, &compressed, Memory.SRAM, raw_size) == Z_OK)
            {
                data[0] = 1;
                WRITE_DWORD(data.data() + offset, raw_size);
                WRITE_DWORD(data.data() + offset + 4, compressed);
                data.resize(offset + 8 + compressed);
            }
            else
                data.resize(offset);
        }
    }

    data.resize(((data.size() + 3) & ~size_t(3)) + 4);
    return data;
}

std::vector<std::vector<uint8>> exchange_blob(const std::vector<uint8> &data,
                                                int extra_padding, uint32 size_limit)
{
    uint32 sizes[max_players] = {};
    std::vector<std::vector<uint8>> received(players);

    // Snes9x++ exchanges sizes and four-byte chunks with padding for frame delay.
    for (int step = 0; step < 61 + extra_padding; step++)
    {
        Frame frame{};
        if (step == 30 + extra_padding)
        {
            frame[0] = 5;
            WRITE_DWORD(frame.data() + 1, data.size());
        }
        int count = exchange(frame);
        if (count < 0)
            return {};
        for (int p = 0; p < std::min(count, players); p++)
        {
            const auto *input = frame.data() + p * payload_size;
            if (input[0] == 5)
                sizes[p] = READ_DWORD(input + 1);
        }
    }

    const uint32 bytes = *std::max_element(sizes, sizes + players);
    if (bytes > size_limit)
        return {};
    for (uint32 step = 0; step < (bytes + 3) / 4 + 30; step++)
    {
        Frame frame{};
        if (step * 4 < data.size() && step * 4 < bytes)
        {
            frame[0] = 6;
            std::copy_n(data.data() + step * 4, 4, frame.data() + 1);
        }
        int count = exchange(frame);
        if (count < 0)
            return {};
        for (int p = 0; p < std::min(count, players); p++)
        {
            const auto *input = frame.data() + p * payload_size;
            if (input[0] == 6 && received[p].size() < sizes[p])
                received[p].insert(received[p].end(), input + 1, input + payload_size);
        }
    }


    for (int p = 0; p < players; p++)
    {
        if (received[p].size() < sizes[p])
            return {};
        received[p].resize(sizes[p]);
    }
    return received;
}

bool synchronize_startup()
{
    auto received = exchange_blob(startup_data(), 30, max_startup_size);
    if (received.empty())
        return false;

    state_transfer_disabled = !replay_mode && Settings.KailleraDisableStateTransfer;
    for (int p = 0; p < players; p++)
    {
        const auto &packet = received[p];
        if (packet.size() < 37 || packet[36] > packet.size() - 37)
            return false;
        state_transfer_disabled |= packet[5] != 0;
        player_names[p].assign(packet.begin() + 37, packet.begin() + 37 + packet[36]);
    }

    const auto &host = received[0];
    const bool clear = host[0] == 4;
    if (!host[1] || (!clear && host[0] != 1))
        return false;

    if (player != 1)
    {
        const uint32 multiplier = READ_DWORD(host.data() + 6);
        const uint32 interpolation = READ_DWORD(host.data() + 10);
        const uint32 overclock = READ_DWORD(host.data() + 14);
        for (size_t offset = 18; offset <= 26; offset += 4)
        {
            const uint32 cycles = READ_DWORD(host.data() + offset);
            if ((!cycles && overclock) || cycles > 32)
                return false;
        }
        if (multiplier < 1 || multiplier > 1000 || interpolation > 4 || overclock > 3)
            return false;
        Settings.BlockInvalidVRAMAccessMaster = host[2];
        Settings.BlockInvalidVRAMAccess = host[3];
        Settings.SeparateEchoBuffer = host[4];
        Settings.SuperFXClockMultiplier = READ_DWORD(host.data() + 6);
        Settings.InterpolationMethod = READ_DWORD(host.data() + 10);
        Settings.OverclockMode = READ_DWORD(host.data() + 14);
        const auto fast_cycles = READ_DWORD(host.data() + 18);
        const auto slow_cycles = READ_DWORD(host.data() + 22);
        const auto two_cycles = READ_DWORD(host.data() + 26);
        Settings.OneClockCycle = fast_cycles ? fast_cycles : 6;
        Settings.OneSlowClockCycle = slow_cycles ? slow_cycles : 8;
        Settings.TwoClockCycles = two_cycles ? two_cycles : 12;
        Settings.MaxSpriteTilesPerLine = std::max<uint32>(1, std::min<uint32>(READ_DWORD(host.data() + 30), 128));

        if (!clear)
        {
            const size_t offset = 37 + host[36];
            if (host.size() - offset < 8)
                return false;
            const uint32 raw = READ_DWORD(host.data() + offset);
            const uint32 compressed = READ_DWORD(host.data() + offset + 4);
            if (!raw || raw != sram_size() || compressed > host.size() - offset - 8)
                return false;
            std::vector<uint8> sram(raw);
            uLongf length = raw;
            if (uncompress(sram.data(), &length, host.data() + offset + 8, compressed) != Z_OK ||
                length != raw)
                return false;
            std::copy(sram.begin(), sram.end(), Memory.SRAM);
        }
    }

    if (clear)
        Memory.ClearSRAM(false);
    Settings.BlockSRAMSave |= !Settings.AllowNetplaySRAMSave && (clear || player != 1);
    CPU.SRAMModified = false;
    return true;
}

void start_game()
{
    starting = false;
    if (S9xMovieActive())
        S9xMovieStop(false);
    prior_settings = Settings;
    have_prior_settings = true;
    if (Settings.ApplyCheats)
        S9xCheatsDisable();
    Settings.ApplyCheats = false;

    if (!replay_mode && !next_recording.empty())
    {
        const auto path = std::move(next_recording);
        next_recording.clear();
        if (!krec.open(path, app_name, room_name, player, players))
            status("Unable to create the Kaillera recording.");
    }

    if (players > 1 && !synchronize_startup())
    {
        if (active)
            drop_game();
        status("Kaillera startup synchronization failed.");
        return;
    }

    if (players == 1)
    {
        player_names[0] = nickname;
        state_transfer_disabled = Settings.KailleraDisableStateTransfer;
        Memory.ClearSRAM(false);
        Settings.BlockSRAMSave = !Settings.AllowNetplaySRAMSave;
        CPU.SRAMModified = false;
    }
    for (int i = 0; i < 2; i++)
    {
        auto &port = original_ports[i];
        S9xGetController(i, &port.type, &port.ids[0], &port.ids[1], &port.ids[2], &port.ids[3]);
    }

    if (players > 5)
        S9xSetController(0, CTL_MP5, 0, 1, 2, 3);
    else
        S9xSetController(0, CTL_JOYPAD, 0, -1, -1, -1);
    if (players > 2 && players <= 5)
        S9xSetController(1, CTL_MP5, 1, 2, 3, 4);
    else if (players > 5)
        S9xSetController(1, CTL_MP5, 4, 5, 6, 7);
    else
        S9xSetController(1, CTL_JOYPAD, 1, -1, -1, -1);
    Settings.MultiPlayer5Master = true;
    S9xVerifyControllers();
    S9xReset();
    playing = true;

    save_recorded_state();
#ifndef __LIBRETRO__
    if (!replay_mode && Settings.AutoRecordNetplayMovie && players > 1)
        recording = S9xMovieAutoRecord((1u << players) - 1, MOVIE_OPT_FROM_RESET, L"Kaillera");
#endif
    status(replay_mode ? "Playing Kaillera recording." : "Kaillera game started.");
}

// The Windows client uses a Kaillera chat escape for in-game SRAM updates.
size_t sram_chunk_size()
{
    return peer_mode ? 162 : 171;
}

void send_transfer_packet(const std::vector<uint8> &packet)
{
    std::string message("\r\nDA");
    for (size_t i = 0; i < packet.size(); i += 3)
    {
        const uint8 a = packet[i];
        const uint8 b = i + 1 < packet.size() ? packet[i + 1] : 0;
        const uint8 c = i + 2 < packet.size() ? packet[i + 2] : 0;
        message += char(0x30 + (a >> 2));
        message += char(0x30 + ((a & 3) << 4 | b >> 4));
        message += char(0x30 + ((b & 15) << 2 | c >> 6));
        message += char(0x30 + (c & 63));
    }
    if (peer_mode)
        p2p_send_chat(message.c_str());
    else
        kaillera_game_chat_send(&message[0]);
}

void send_sram_ack(uint32 id, TransferPhase phase, uint32 index)
{
    std::vector<uint8> packet(11);
    packet[0] = 5;
    packet[1] = player;
    WRITE_DWORD(packet.data() + 2, id);
    packet[6] = phase;
    WRITE_DWORD(packet.data() + 7, index);
    send_transfer_packet(packet);
}

void service_sram_transfer()
{
    auto &transfer = sram_transfer;
    if (transfer.bytes.empty())
        return;
    const auto now = Clock::now();
    if (now >= transfer.deadline)
    {
        transfer = {};
        status("Kaillera SRAM transfer timed out.");
        return;
    }
    if (!transfer.sending || now < transfer.retry)
        return;

    const size_t length = std::min(sram_chunk_size(), transfer.bytes.size() - transfer.offset);
    std::vector<uint8> packet(transfer.phase == TransferBegin ? 11 :
                              transfer.phase == TransferChunk ? 15 + length : 6);
    packet[0] = transfer.phase == TransferBegin ? 3 : transfer.phase == TransferChunk ? 4 : 6;
    packet[1] = player;
    WRITE_DWORD(packet.data() + 2, transfer.id);
    if (transfer.phase == TransferBegin)
    {
        WRITE_DWORD(packet.data() + 6, transfer.bytes.size());
    }
    else if (transfer.phase == TransferChunk)
    {
        WRITE_DWORD(packet.data() + 6, transfer.offset);
        WRITE_DWORD(packet.data() + 10, transfer.offset / sram_chunk_size());
        packet[14] = length;
        std::copy_n(transfer.bytes.data() + transfer.offset, length, packet.data() + 15);
    }
    transfer.retry = now + std::chrono::milliseconds(250);
    send_transfer_packet(packet);
}

void receive_sram_packet(const char *name, const char *text)
{
    const size_t size = strlen(text);
    if (!playing || size < 8 || size > 256 || size % 4)
        return;
    std::vector<uint8> packet;
    for (size_t i = 0; i < size; i += 4)
    {
        unsigned int a = uint8(text[i]) - 0x30u;
        unsigned int b = uint8(text[i + 1]) - 0x30u;
        unsigned int c = uint8(text[i + 2]) - 0x30u;
        unsigned int d = uint8(text[i + 3]) - 0x30u;
        if ((a | b | c | d) > 63)
            return;
        packet.push_back((a << 2) | (b >> 4));
        packet.push_back((b << 4) | (c >> 2));
        packet.push_back((c << 6) | d);
    }

    const int sender = packet[1];
    if (sender < 1 || sender > players || sender == player || player_names[sender - 1] != name)
        return;

    auto &transfer = sram_transfer;
    const uint32 id = READ_DWORD(packet.data() + 2);
    if (player == 1)
    {
        if (!transfer.sending || id != transfer.id || packet[0] != 5 || packet.size() < 11 ||
            packet[6] != transfer.phase ||
            (transfer.phase == TransferChunk && READ_DWORD(packet.data() + 7) != transfer.offset / sram_chunk_size()))
            return;

        transfer.acknowledgments |= 1u << (sender - 1);
        const unsigned int peers = (1u << players) - 2;
        if (transfer.acknowledgments != peers)
            return;

        transfer.acknowledgments = 0;
        transfer.retry = {};
        transfer.deadline = Clock::now() + std::chrono::seconds(10);
        if (transfer.phase == TransferBegin)
            transfer.phase = TransferChunk;
        else if (transfer.phase == TransferChunk)
        {
            transfer.offset += std::min(sram_chunk_size(), transfer.bytes.size() - transfer.offset);
            if (transfer.offset == transfer.bytes.size())
                transfer.phase = TransferEnd;
        }
        else
        {
            transfer = {};
            status("Kaillera SRAM synchronized.");
        }
        return;
    }

    if (sender != 1)
        return;
    if (packet[0] == 3 && packet.size() >= 11 && packet[10] == 0)
    {
        const size_t total = READ_DWORD(packet.data() + 6);
        if (!sram_size() || total < 5 || total > 4 + compressBound(sram_size()))
            return;
        if (transfer.id != id || transfer.phase == TransferNone)
        {
            if (!transfer.bytes.empty())
                return;
            transfer = {};
            transfer.id = id;
            transfer.bytes.resize(total);
            transfer.phase = TransferBegin;
        }
        send_sram_ack(id, TransferBegin, 0);
    }
    else if (packet[0] == 4 && packet.size() >= 15 && transfer.id == id)
    {
        const size_t offset = READ_DWORD(packet.data() + 6);
        const uint32 index = READ_DWORD(packet.data() + 10);
        const size_t length = packet[14];
        if (offset >= transfer.bytes.size() || offset > transfer.offset ||
            offset % sram_chunk_size() || index != offset / sram_chunk_size() ||
            length != std::min(sram_chunk_size(), transfer.bytes.size() - offset) ||
            length > packet.size() - 15)
            return;

        if (offset == transfer.offset)
        {
            std::copy_n(packet.data() + 15, length, transfer.bytes.data() + offset);
            transfer.offset += length;
        }
        send_sram_ack(id, TransferChunk, index);
    }
    else if (packet[0] == 6 && transfer.phase != TransferNone && transfer.id == id &&
             transfer.offset == transfer.bytes.size())
    {
        if (!transfer.bytes.empty())
        {
            uLongf length = sram_size();
            std::vector<uint8> raw(length);
            if (READ_DWORD(transfer.bytes.data()) != length ||
                uncompress(raw.data(), &length, transfer.bytes.data() + 4, transfer.bytes.size() - 4) != Z_OK ||
                length != raw.size())
                return;
            std::copy(raw.begin(), raw.end(), Memory.SRAM);
            Settings.BlockSRAMSave |= !Settings.AllowNetplaySRAMSave;
            CPU.SRAMModified = false;
            transfer.phase = TransferEnd;
            transfer.bytes.clear();
            transfer.offset = 0;
            save_recorded_state();
            status("Kaillera SRAM synchronized.");
        }
        send_sram_ack(id, TransferEnd, 0);
    }
    transfer.deadline = Clock::now() + std::chrono::seconds(10);
}

bool apply_snapshot(const std::vector<uint8> &data)
{
    if (data.size() < 4)
        return false;

    if (data[0] == 0x1f && data[1] == 0x8b)
    {
        z_stream stream{};
        std::vector<uint8> raw(std::min<uint32>(S9xFreezeSize() + 1024 * 1024, max_snapshot_size));
        stream.next_in = const_cast<uint8 *>(data.data());
        stream.avail_in = data.size();
        stream.next_out = raw.data();
        stream.avail_out = raw.size();
        if (inflateInit2(&stream, MAX_WBITS + 16) != Z_OK)
            return false;
        const int result = inflate(&stream, Z_FINISH);
        inflateEnd(&stream);
        return result == Z_STREAM_END && S9xUnfreezeGameMem(raw.data(), stream.total_out) == SUCCESS;
    }

    const auto size = READ_DWORD(data.data());
    if (!size || size > max_snapshot_size)
        return false;
    std::vector<uint8> raw(size);
    uLongf length = raw.size();
    return uncompress(raw.data(), &length, data.data() + 4, data.size() - 4) == Z_OK &&
           length == size && S9xUnfreezeGameMem(raw.data(), length) == SUCCESS;
}

void synchronize_state()
{
    status("Kaillera: synchronizing savestate.");
    if (S9xMovieActive())
        S9xMovieStop(false);

    auto received = exchange_blob(outgoing_state, 0, max_snapshot_size);
    if (received.empty() || (player != 1 && !apply_snapshot(received[0])))
    {
        if (active)
            drop_game();
        status("Kaillera savestate synchronization failed.");
        return;
    }

    for (int i = 0; i < 30; i++)
    {
        Frame padding{};
        if (exchange(padding) < 0)
            return;
    }

    outgoing_state.clear();
    state_signal_seen = false;
    save_recorded_state();
#ifndef __LIBRETRO__
    if (!replay_mode && Settings.AutoRecordNetplayMovie)
        recording = S9xMovieAutoRecord((1u << players) - 1, MOVIE_OPT_FROM_SNAPSHOT, L"Kaillera");
#endif
    status("Kaillera savestate synchronized.");
}
}

bool S9xKailleraConnectToListing(const KailleraListing &entry, const std::string &name)
{
    return S9xKailleraConnectToListing(entry, name, 1);
}

bool S9xKailleraConnectToListing(const KailleraListing &entry, const std::string &name, int speed)
{
    if (!entry.emulator.empty() && (entry.emulator != app_name || entry.name != S9xKailleraGameName()))
    {
        status("Load the matching Snes9x++ ROM before joining this waiting game.");
        return false;
    }
    if (!S9xKailleraConnect(entry.host, entry.port, name, speed))
        return false;
    if (!entry.emulator.empty())
    {
        pending_game = entry.name;
        pending_owner = entry.owner;
    }
    return true;
}

bool S9xKailleraOpenPeer(const std::string &host, int port, const std::string &name)
{
    const auto game = S9xKailleraGameName();
    if (Settings.NetPlay || game.empty() || name.empty() || port < 1 || port > 65535)
        return false;
    S9xKailleraDisconnect();
    nickname = name.substr(0, 31);
    auto address = host;
    auto emulator = std::string(app_name);
    auto title = game;
    hosting = address.empty();
    if (!p2p_core_initialize(hosting, hosting ? port : 0, &emulator[0], &title[0], &nickname[0]))
        return false;
    peer_mode = true;
    if (!hosting && !p2p_core_connect(&address[0], port))
    {
        S9xKailleraDisconnect();
        return false;
    }
    connected = true;
    room_name = game;
    connection_address = (hosting ? std::string("UDP ") : address + ":") + std::to_string(port);
    login_deadline = Clock::now() + std::chrono::seconds(10);
    status(hosting ? "Waiting for a Kaillera peer." : "Connecting to Kaillera peer.");
    return true;
}

bool S9xKailleraPeerMode() { return peer_mode; }

void S9xKailleraRecordNextGame(const std::string &path)
{
    next_recording = path;
    status(path.empty() ? "Kaillera recording cleared." : "The next Kaillera game will be recorded.");
}

bool S9xKailleraPlayRecording(const std::string &path)
{
    if (Settings.NetPlay || Settings.StopEmulation)
        return false;
    KailleraReplay candidate;
    if (!candidate.open(path) || candidate.app != app_name || candidate.game != S9xKailleraGameName())
    {
        status("Unable to play this Kaillera recording. Load the matching ROM and emulator version.");
        return false;
    }
    S9xKailleraDisconnect();
    replay = std::move(candidate);
    replay_mode = true;
    original_sram = Memory.SRAMStorage;
    original_sram_block = Settings.BlockSRAMSave;
    original_sram_modified = CPU.SRAMModified;
    Settings.BlockSRAMSave = true;
    players = replay.players;
    player = 0;
    starting = active = true;
    return true;
}

bool S9xKailleraCommand(const std::string &text)
{
    std::istringstream input(text);
    std::string command;
    input >> command;
    if (command == "/servers" || command == "/waiting")
    {
        command_request = command == "/waiting";
        S9xKailleraRequestDirectory(command_request);
        status("Loading Kaillera directory.");
    }
    else if (command == "/entry")
    {
        size_t index = 0;
        if ((input >> index) && index > 0 && index <= command_results.entries.size())
        {
            const auto &entry = command_results.entries[index - 1];
            const auto line = std::to_string(index) + "/" + std::to_string(command_results.entries.size()) +
                              " " + entry.name + "\n" + entry.host + ":" + std::to_string(entry.port);
            status(line.c_str());
        }
        else
            status("Enter /entry NUMBER after /servers or /waiting.");
    }
    else if (command == "/select")
    {
        size_t index = 0;
        if (!(input >> index) || index == 0 || index > command_results.entries.size() ||
            !S9xKailleraConnectToListing(command_results.entries[index - 1], Settings.NetplayUsername[0] ? Settings.NetplayUsername : "Player"))
            status("Unable to connect to that Kaillera listing.");
    }
    else if (command == "/hostp2p" || command == "/joinp2p" || command == "/connect")
    {
        std::string address, name;
        int port = 0;
        if (command != "/hostp2p")
            input >> address;
        input >> port;
        if (!(input >> name))
            name = Settings.NetplayUsername[0] ? Settings.NetplayUsername : "Player";
        if (!(command == "/connect" ? S9xKailleraConnect(address, port, name) : S9xKailleraOpenPeer(address, port, name)))
            status("Unable to open the Kaillera connection.");
    }
    else if (command == "/recordkrec" || command == "/playkrec")
    {
        std::string path;
        std::getline(input >> std::ws, path);
        if (command == "/recordkrec")
            S9xKailleraRecordNextGame(path);
        else if (!S9xKailleraPlayRecording(path))
            status("Unable to play this Kaillera recording.");
    }
    else if (command == "/rooms")
    {
        for (const auto &room : rooms)
            puts((std::to_string(room.id) + "  " + room.name + "  (" + room.owner + ")").c_str());
        status("Kaillera rooms listed in the terminal.");
    }
    else if (command == "/create")
        S9xKailleraCreateRoom();
    else if (command == "/join")
    {
        unsigned id;
        if (input >> id)
            S9xKailleraJoinRoom(id);
    }
    else if (command == "/start" || command == "/ready")
        S9xKailleraStartGame();
    else if (command == "/leave")
        S9xKailleraLeaveRoom();
    else if (command == "/sram")
        S9xKailleraSendSRAM();
    else if (command == "/disconnect" || command == "/stopkrec")
        S9xKailleraDisconnect();
    else if (command == "/help")
        status("Kaillera: /servers /waiting /select /hostp2p /joinp2p /recordkrec /playkrec");
    else if (connected)
        S9xKailleraSendChat(text);
    else
        return false;
    return true;
}

bool S9xKailleraConnect(const std::string &host, int port, const std::string &name)
{
    return S9xKailleraConnect(host, port, name, 1);
}

bool S9xKailleraConnect(const std::string &host, int port, const std::string &name, int speed)
{
    if (Settings.NetPlay || host.empty() || name.empty() || port < 1 || port > 65535 || speed < 1 || speed > 6)
        return false;
    S9xKailleraDisconnect();
    nickname = name.substr(0, 31);
    std::string emulator = app_name;
    std::string address = host;
    connected = kaillera_core_initialize(0, &emulator[0], &nickname[0], static_cast<char>(speed)) &&
                kaillera_core_connect(&address[0], port);
    if (!connected)
        kaillera_core_cleanup();
    else
    {
        connection_address = host + ":" + std::to_string(port);
        login_deadline = Clock::now() + std::chrono::seconds(10);
        status("Logging in to Kaillera...");
    }
    return connected;
}

void S9xKailleraDisconnect()
{
    if (peer_mode && active)
        p2p_drop_game();
    end_game();
    if (peer_mode)
    {
        if (p2p_is_connected())
            p2p_disconnect();
        p2p_core_cleanup();
        peer_mode = peer_lost = false;
        lobby_compatible = true;
    }
    else if (connected)
    {
        char quit[] = "Snes9x exiting";
        kaillera_disconnect(quit);
        kaillera_core_cleanup();
    }
    pending_game.clear();
    pending_owner.clear();
    rooms.clear();
    lobby_chat.clear();
    room_chat.clear();
    lobby_users.clear();
    room_users.clear();
    connection_address.clear();
    notice.clear();
    peer_ready = false;
    connected = in_room = hosting = false;
    room_name.clear();
}

void S9xKailleraPoll()
{
    if (command_request >= 0 && S9xKailleraReadDirectory(command_request == 1, command_results))
    {
        command_request = -1;
        size_t index = 0;
        for (const auto &entry : command_results.entries)
            printf("%zu  %s  %s:%d  %s\n", ++index, entry.name.c_str(), entry.host.c_str(), entry.port, entry.details.c_str());
        if (!command_results.error.empty())
            status(command_results.error.c_str());
        else
            status(index ? "Kaillera: /entry NUMBER to view, /select NUMBER to connect." : "No Kaillera entries listed.");
        fflush(stdout);
    }
    if (peer_mode)
    {
        if (!active)
            p2p_step();
        if (peer_lost || (!hosting && !in_room && Clock::now() >= login_deadline))
        {
            S9xKailleraDisconnect();
            status("Kaillera peer disconnected or unavailable.");
        }
        return;
    }
    if (connected && !active)
    {
        const bool logged_in = kaillera_logged_in();
        kaillera_step(0);
        if (!logged_in && kaillera_logged_in())
            status("Logged in to Kaillera.");
        if (kaillera_logged_in() && !pending_game.empty())
        {
            const auto found = std::find_if(rooms.begin(), rooms.end(), [](const S9xKailleraRoom &room) {
                return room.name == pending_game && room.owner == pending_owner && room.emulator == app_name;
            });
            if (found != rooms.end())
            {
                S9xKailleraJoinRoom(found->id);
                pending_game.clear();
            }
            else if (Clock::now() >= login_deadline)
            {
                pending_game.clear();
                status("This waiting game is no longer listed on the server.");
            }
        }
        if (!kaillera_logged_in() && Clock::now() >= login_deadline)
        {
            S9xKailleraDisconnect();
            status("Kaillera login timed out.");
        }
    }
}

bool S9xKailleraConnected() { return connected; }
bool S9xKailleraIsActive() { return active; }
bool S9xKailleraInRoom() { return in_room; }

bool S9xKailleraCanLoadState()
{
    if (!active)
        return true;
    if (replay_mode || !playing || player != 1 || state_transfer_disabled || !outgoing_state.empty())
    {
        status("Kaillera: only the host can load a savestate when transfers are enabled.");
        return false;
    }
    return true;
}

void S9xKailleraPrepareStateLoad()
{
    if (playing && S9xMovieActive())
        S9xMovieStop(false);
}

void S9xKailleraSendSRAM()
{
    if (!playing || player != 1 || players < 2 || !Settings.KailleraTransferSRAM ||
        !sram_size() || !sram_transfer.bytes.empty())
        return;

    uLongf size = compressBound(sram_size());
    sram_transfer.bytes.resize(4 + size);
    WRITE_DWORD(sram_transfer.bytes.data(), sram_size());
    if (compress(sram_transfer.bytes.data() + 4, &size, Memory.SRAM, sram_size()) != Z_OK)
    {
        sram_transfer = {};
        return;
    }
    sram_transfer.bytes.resize(4 + size);
    sram_transfer.id = ++transfer_serial;
    sram_transfer.phase = TransferBegin;
    sram_transfer.sending = true;
    sram_transfer.deadline = Clock::now() + std::chrono::seconds(10);
    status("Kaillera: sending SRAM.");
}

void S9xKailleraStateLoaded()
{
    if (!playing || players < 2)
        return;

    auto size = S9xFreezeSize();
    if (size == 0 || size > max_snapshot_size)
    {
        drop_game();
        return;
    }
    std::vector<uint8> raw(size);
    uLongf length = compressBound(size);
    outgoing_state.resize(4 + length);
    WRITE_DWORD(outgoing_state.data(), size);
    if (!S9xFreezeGameMem(raw.data(), size) ||
        compress(outgoing_state.data() + 4, &length, raw.data(), size) != Z_OK)
    {
        drop_game();
        return;
    }
    outgoing_state.resize(4 + length);
}
const std::vector<S9xKailleraRoom> &S9xKailleraRooms() { return rooms; }
const std::vector<std::string> &S9xKailleraLobbyChat() { return lobby_chat; }

std::string S9xKailleraGameName()
{
    if (Settings.StopEmulation || !Memory.CalculatedSize)
        return {};
    if (cached_rom_path == Memory.ROMFilename &&
        std::equal(cached_rom_hash.begin(), cached_rom_hash.end(), Memory.ROMSHA256))
        return cached_game_name;

    cached_rom_path = Memory.ROMFilename;
    std::copy_n(Memory.ROMSHA256, cached_rom_hash.size(), cached_rom_hash.begin());
    std::string digest;
    for (auto byte : cached_rom_hash)
    {
        constexpr char hex[] = "0123456789abcdef";
        digest += hex[byte >> 4];
        digest += hex[byte & 15];
    }
    const std::string databases[] = {
#ifdef DATADIR
        std::string(DATADIR) + "/cheats.bml",
#endif
        S9xGetDirectory(DEFAULT_DIR) + "/cheats.bml",
        "data/cheats.bml"
    };
    for (const auto &path : databases)
    {
        bml_node database;
        if (!database.parse_file(path))
            continue;
        for (auto &cartridge : database.child)
        {
            auto *hash = cartridge.find_subnode("sha256");
            auto *name = cartridge.find_subnode("name");
            if (cartridge.name == "cartridge" && hash && name && hash->data == digest && !name->data.empty())
                return cached_game_name = name->data.substr(0, 127);
        }
        break;
    }

    constexpr const char *regions[] = {"JPN", "USA", "EUR", "SWE", "FIN", "DNK", "FRA",
                                      "NLD", "ESP", "DEU", "ITA", "HKG", "IDN", "KOR"};
    const auto region = Memory.ROMRegion;
    char name[128];
    snprintf(name, sizeof(name), "%s (%s) v1.%u [%08X]", Memory.ROMName,
             region < sizeof(regions) / sizeof(regions[0]) ? regions[region] : "UNK",
             static_cast<unsigned int>(Memory.ROMRevision), Memory.ROMCRC32);
    return cached_game_name = name;
}

void S9xKailleraCreateRoom()
{
    auto name = S9xKailleraGameName();
    if (!peer_mode && !active && !in_room && kaillera_logged_in() && !name.empty())
    {
        room_name = name;
        hosting = true;
        kaillera_create_game(&name[0]);
    }
}

void S9xKailleraJoinRoom(unsigned int id)
{
    if (peer_mode || active || in_room || !kaillera_logged_in())
        return;
    auto room = std::find_if(rooms.begin(), rooms.end(), [id](const S9xKailleraRoom &entry) {
        return entry.id == id;
    });
    if (room == rooms.end() || room->emulator != app_name || room->name != S9xKailleraGameName())
    {
        status("Load the room's ROM before joining.");
        return;
    }
    room_name = room->name;
    hosting = false;
    kaillera_join_game(id);
}

void S9xKailleraStartGame()
{
    if (!in_room || active || room_name != S9xKailleraGameName())
        return;
    if (peer_mode)
    {
        peer_ready = !peer_ready;
        p2p_set_ready(peer_ready);
    }
    else if (hosting)
        kaillera_start_game();
}

void S9xKailleraLeaveRoom()
{
    if (peer_mode)
    {
        S9xKailleraDisconnect();
        return;
    }
    if (active)
        drop_game();
    if (in_room)
        kaillera_leave_game();
}

void S9xKailleraSendChat(const std::string &text)
{
    S9xKailleraSendRoomOrLobbyChat(text, in_room);
}

void S9xKailleraSendRoomOrLobbyChat(const std::string &text, bool room)
{
    if (text.empty())
        return;
    if (peer_mode)
    {
        if (in_room)
            p2p_send_chat(text.substr(0, 240).c_str());
        return;
    }
    if (!connected || !kaillera_logged_in() || (room && !in_room))
        return;
    auto message = text.substr(0, CHAT_INPUT_MAX_LEN);
    if (room)
        kaillera_game_chat_send(&message[0]);
    else
        kaillera_chat_send(&message[0]);
}

S9xKailleraView S9xKailleraGetView()
{
    return {connected, connected && (peer_mode ? in_room : kaillera_logged_in()), peer_mode, in_room,
            hosting, active, peer_ready, !Settings.StopEmulation, connection_address, room_name,
            notice, next_recording, !peer_mode && active ? kaillera_get_delay() : -1};
}

const std::vector<S9xKailleraUser> &S9xKailleraUsers(bool room)
{
    return room ? room_users : lobby_users;
}

const std::vector<std::string> &S9xKailleraRoomChat() { return room_chat; }

void S9xKailleraKickPlayer(unsigned short id)
{
    const auto target = std::find_if(room_users.begin(), room_users.end(), [id](const S9xKailleraUser &user) {
        return user.id == id && user.name != nickname;
    });
    if (connected && in_room && hosting && !peer_mode && !active && target != room_users.end())
        kaillera_kick_user(id);
}

int S9xKailleraPing(const std::string &host, int port)
{
    if (host.empty() || port < 1 || port > 65535)
        return -1;
    auto address = host;
    return kaillera_ping_server(&address[0], port, 450);
}

S9xKailleraFrame::S9xKailleraFrame()
{
    S9xKailleraPoll();
    if (!active)
        return;
    if (starting)
        start_game();
    if (!playing)
    {
        ready = false;
        return;
    }

    Frame frame{};
    const uint32 flags = outgoing_state.empty() ? 0 : sync_state_bit;
    WRITE_DWORD(frame.data(), 0x80000000u | flags | MovieGetJoypad(0));
    const int count = exchange(frame);
    ready = active && count >= 0;
    if (!ready)
        return;

    service_sram_transfer();

    const bool remote_state = count > 0 && (READ_DWORD(frame.data()) & sync_state_bit);
    if (state_signal_seen)
    {
        synchronize_state();
        ready = false;
        return;
    }
    if (remote_state)
    {
        if (state_transfer_disabled || (player == 1 && outgoing_state.empty()))
            drop_game();
        else
            state_signal_seen = true;
    }
    if (remote_state || flags)
    {
        ready = false;
        return;
    }

    for (int i = 0; i < max_players; i++)
    {
        local[i] = MovieGetJoypad(i);
        MovieSetJoypad(i, i < count ? READ_WORD(frame.data() + i * payload_size) : 0);
    }
    restore = true;
}

S9xKailleraFrame::~S9xKailleraFrame()
{
    if (restore)
        for (int i = 0; i < max_players; i++)
            MovieSetJoypad(i, local[i]);
}

void kaillera_game_add_callback(char *name, unsigned int id, char *emulator, char *owner, char *count, char state)
{
    auto room = std::find_if(rooms.begin(), rooms.end(), [id](const S9xKailleraRoom &entry) {
        return entry.id == id;
    });
    if (room == rooms.end())
        rooms.push_back({id, name, emulator, owner, count ? count : "1", state});
    else
        *room = {id, name, emulator, owner, count ? count : "1", state};
}

void kaillera_game_create_callback(char *name, unsigned int id, char *emulator, char *owner)
{
    kaillera_game_add_callback(name, id, emulator, owner, nullptr, 0);
}

void kaillera_game_close_callback(unsigned int id)
{
    rooms.erase(std::remove_if(rooms.begin(), rooms.end(), [id](const S9xKailleraRoom &room) {
        return room.id == id;
    }), rooms.end());
}

void kaillera_game_callback(char *, char local, char total)
{
    if (!in_room || total < 1 || total > max_players || local < 1 || local > total ||
        room_name != S9xKailleraGameName())
    {
        drop_game();
        status("Kaillera could not start the selected game.");
        return;
    }
    player = local;
    players = total;
    player_names.fill({});
    active = starting = true;
}

void kaillera_chat_callback(char *name, char *message)
{
    display_lobby_chat(name, message);
}

void kaillera_game_chat_callback(char *name, char *message)
{
    if (strncmp(message, "\r\nDA", 4) == 0)
    {
        receive_sram_packet(name, message + 4);
        return;
    }
    if (playing)
    {
        auto index = std::find(player_names.begin(), player_names.end(), name) - player_names.begin();
        S9xChatWrite(index < players ? index + 1 : 0, name, message);
    }
    record_chat(name, message);
    display_lobby_chat(name, message, true);
}

void kaillera_motd_callback(char *name, char *message) { display_lobby_chat(name, message); }
void kaillera_player_dropped_callback(char *, int) { if (active) kaillera_game_drop(); }
void kaillera_end_game_callback() { end_game(); }
void kaillera_user_game_create_callback() { in_room = true; status("Kaillera room created."); }
void kaillera_user_game_joined_callback() { in_room = true; status("Kaillera room joined."); }
void kaillera_user_game_closed_callback()
{
    end_game();
    in_room = hosting = false;
    room_name.clear();
    room_chat.clear();
    room_users.clear();
}
void kaillera_user_kicked_callback() { kaillera_user_game_closed_callback(); }
void kaillera_core_debug(const char *, ...) {}
void kaillera_error_callback(const char *, ...) { status("Kaillera connection failed."); }
namespace
{
void upsert_user(std::vector<S9xKailleraUser> &users, S9xKailleraUser user)
{
    auto existing = std::find_if(users.begin(), users.end(), [&](const S9xKailleraUser &entry) {
        return entry.id == user.id;
    });
    if (existing == users.end())
        users.push_back(std::move(user));
    else
        *existing = std::move(user);
}

void remove_user(std::vector<S9xKailleraUser> &users, unsigned short id)
{
    users.erase(std::remove_if(users.begin(), users.end(), [id](const S9xKailleraUser &user) {
        return user.id == id;
    }), users.end());
}
}

void kaillera_user_add_callback(char *name, int ping, int state, unsigned short id, char speed)
{
    upsert_user(lobby_users, {id, name, ping, speed, state});
}
void kaillera_user_join_callback(char *name, int ping, unsigned short id, char speed)
{
    kaillera_user_add_callback(name, ping, 1, id, speed);
}
void kaillera_user_leave_callback(char *, char *, unsigned short id) { remove_user(lobby_users, id); }
void kaillera_game_status_change_callback(unsigned int id, char state, int count, int total)
{
    auto room = std::find_if(rooms.begin(), rooms.end(), [id](const S9xKailleraRoom &entry) {
        return entry.id == id;
    });
    if (room != rooms.end())
    {
        room->status = state;
        room->players = std::to_string(count) + "/" + std::to_string(total);
    }
}
void kaillera_player_add_callback(char *name, int ping, unsigned short id, char speed)
{
    upsert_user(room_users, {id, name, ping, speed, 0});
}
void kaillera_player_joined_callback(char *name, int ping, unsigned short id, char speed)
{
    kaillera_player_add_callback(name, ping, id, speed);
}
void kaillera_player_left_callback(char *, unsigned short id) { remove_user(room_users, id); }
void kaillera_login_stat_callback(char *message) { status(message); }
void kaillera_game_netsync_wait_callback(int) {}

int PACKETLOSSCOUNT = 0;
int SOCK_RECV_PACKETS = 0;
int SOCK_RECV_BYTES = 0;
int SOCK_SEND_PACKETS = 0;
int SOCK_SEND_BYTES = 0;
int SOCK_SEND_RETR = 0;


void p2p_core_debug(const char *, ...) {}
int p2p_getSelectedDelay() { return 0; }
void p2p_ping_callback(int ping)
{
    if (room_users.size() > 1)
        room_users[1].ping = ping;
}
void p2p_fodipp_callback(char *) {}
void p2p_ssrv_packet_recv_callback(char *data, int size, void *sender)
{
    if (size == 7 && memcmp(data, "PINGRQ", 7) == 0)
    {
        char reply[] = "PINGRS";
        p2p_send_ssrv_packet(reply, sizeof(reply), sender);
    }
}
void p2p_peer_info_callback(char *name, char *app)
{
    lobby_compatible = strcmp(app, app_name) == 0;
    room_users = {{0, nickname, 0, 0, 0}, {1, name, -1, 0, 0}};
}
void p2p_hosted_game_callback(char *game) { lobby_compatible = game == room_name; }
void p2p_peer_joined_callback()
{
    if (!lobby_compatible)
    {
        peer_lost = true;
        status("Kaillera peer uses a different ROM or emulator.");
        return;
    }
    in_room = true;
    status("Kaillera peer connected. Both players must select Ready.");
}
void p2p_peer_left_callback()
{
    in_room = peer_ready = false;
    room_users.clear();
    room_chat.clear();
    end_game();
    if (!hosting)
        peer_lost = true;
}
void p2p_chat_callback(char *name, char *text)
{
    kaillera_game_chat_callback(name, text);
}
void p2p_game_callback(char *game, int local, int count)
{
    if (lobby_compatible && !active)
        kaillera_game_callback(game, local, count);
}
void p2p_client_dropped_callback(char *, int) {}
void p2p_end_game_callback() { peer_ready = false; end_game(); }

int PACKETMISOTDERCOUNT = 0;
int SOCK_RECV_RETR = 0;
