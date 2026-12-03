"""Exercise native n02 P2P and KRC1 recording in Linux without a public server."""

import pathlib
import socket
import struct
import subprocess
import tempfile
import zlib

ROOT = pathlib.Path(__file__).resolve().parents[1]

P2P = r"""
#include "n02/core/p2p_core.h"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

int PACKETLOSSCOUNT, SOCK_RECV_PACKETS, SOCK_RECV_BYTES;
int SOCK_SEND_PACKETS, SOCK_SEND_BYTES, SOCK_SEND_RETR;
bool started, received;
int my_player;
void p2p_chat_callback(char *, char *text) { received |= strcmp(text, "peer input check") == 0; }
int p2p_getSelectedDelay() { return 0; }
void p2p_game_callback(char *, int local, int players)
{
    assert(local == my_player && players == 2);
    started = true;
}
void p2p_end_game_callback() {}
void p2p_client_dropped_callback(char *, int) {}
void p2p_core_debug(const char *, ...) {}
void p2p_hosted_game_callback(char *) {}
void p2p_ping_callback(int) {}
void p2p_ssrv_packet_recv_callback(char *, int, void *) {}
void p2p_peer_left_callback() {}
void p2p_peer_joined_callback() {}
void p2p_peer_info_callback(char *, char *) {}

int main(int argc, char **argv)
{
    assert(argc == 3);
    my_player = std::atoi(argv[1]);
    const bool host = my_player == 1;
    const int port = std::atoi(argv[2]);
    char address[] = "127.0.0.1", app[] = "Snes9x++ 0.2", game[] = "Fixture";
    char name[] = "Player";
    assert(p2p_core_initialize(host, host ? port : 0, app, game, name));
    if (!host)
        assert(p2p_core_connect(address, port));

    const auto now = std::chrono::steady_clock::now;
    const auto deadline = now() + std::chrono::seconds(4);
    while (!started && now() < deadline)
    {
        p2p_step();
        if (p2p_is_connected())
            p2p_set_ready(true);
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
    assert(started);
    if (host)
        p2p_send_chat("peer input check");

    int inputs = 0;
    for (unsigned turn = 0; turn < 100; ++turn)
    {
        unsigned char frame[10] = {static_cast<unsigned char>(my_player), 23, 42};
        const int length = p2p_modify_play_values(frame, 5);
        assert(length == 0 || length == 10);
        if (length)
        {
            assert(frame[0] == 1 && frame[5] == 2 && frame[2] == 42 && frame[7] == 42);
            ++inputs;
        }
    }
    assert(inputs > 90);
    if (!host)
        assert(received);
    p2p_drop_game();
    p2p_disconnect();
    return p2p_core_cleanup() ? 0 : 1;
}
"""

KREC = r"""
#include "kaillera/krec.h"
#include <cassert>
#include <vector>

int main(int argc, char **argv)
{
    assert(argc == 2 || argc == 3);
    std::vector<uint8_t> state(84000, 42);
    const std::vector<uint8_t> frame = {1, 0, 0, 128, 0, 2, 0, 0, 128, 0};
    const char chat[] = "Player\0Hello";
    if (argc == 2)
    {
        KailleraRecording output;
        assert(output.open(argv[1], "Snes9x++ 0.2", "Fixture", 1, 2));
        assert(output.snapshot(state));
        assert(output.add(3, chat, sizeof(chat)));
        assert(output.add(1, frame.data(), frame.size()));
        assert(output.close());
    }

    KailleraReplay input;
    std::vector<uint8_t> data;
    assert(input.open(argv[1]));
    assert(input.app == "Snes9x++ 0.2" && input.game == "Fixture" && input.players == 2);
    assert(input.next(data) == KailleraReplay::Snapshot && data == state);
    assert(input.next(data) == KailleraReplay::Chat && data.size() == sizeof(chat));
    assert(input.next(data) == KailleraReplay::Frame && data == frame);
    assert(input.next(data) == KailleraReplay::End);
}
"""


def compile_fixture(directory, name, source, implementation, libraries=()):
    cpp = directory / f"{name}.cpp"
    cpp.write_text(source)
    binary = directory / name
    subprocess.run([
        "c++", "-std=c++14", "-g", "-O1", "-I", ROOT, cpp,
        *(ROOT / path for path in implementation), *libraries, "-o", binary,
    ], check=True)
    return binary


def main():
    with tempfile.TemporaryDirectory(prefix="s9x-kaillera-") as temp:
        directory = pathlib.Path(temp)
        peer = compile_fixture(directory, "peer", P2P, [
            "n02/common/k_socket.cpp", "n02/core/p2p_core.cpp", "n02/core/p2p_instruction.cpp",
        ], ["-pthread"])
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
            sock.bind(("127.0.0.1", 0))
            port = str(sock.getsockname()[1])
        host = subprocess.Popen([peer, "1", port])
        try:
            subprocess.run([peer, "2", port], check=True, timeout=16)
            assert host.wait(timeout=16) == 0
        finally:
            if host.poll() is None:
                host.kill()
                host.wait()
        print("Loopback n02 peers exchanged ordered game inputs and chat.")
        krec = compile_fixture(directory, "krec", KREC, ["kaillera/krec.cpp"], ["-lz"])
        recorded = directory / "game.krec"
        subprocess.run([krec, recorded], check=True)
        data = recorded.read_bytes()
        header = bytearray(data[:516])
        compressed = zlib.compress(data[516:])
        struct.pack_into("<IB", header, 507, zlib.crc32(compressed), 1)
        alternate = directory / "compressed.krec"
        alternate.write_bytes(header + compressed)
        subprocess.run([krec, alternate, "--verify"], check=True)
        print("KRC1 recording and compressed playback preserved snapshot, chat, and player inputs.")


if __name__ == "__main__":
    main()
