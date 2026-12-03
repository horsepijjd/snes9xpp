"""Exercise the built-in n02 transport against a loopback-only mock server."""

import pathlib
import re
import socket
import struct
import subprocess
import tempfile
import threading


ROOT = pathlib.Path(__file__).resolve().parents[1]


def build_client(directory):
    callbacks = {
        "kaillera_user_game_create_callback": ("", "created = true;"),
        "kaillera_game_callback": (
            "char *, char player, char players",
            "assert(player == 1 && players == 1); started = true;",
        ),
        "kaillera_game_chat_callback": (
            "char *name, char *message",
            'assert(strcmp(name, "Player") == 0 && strcmp(message, "hello") == 0); received = true;',
        ),
        "kaillera_chat_callback": (
            "char *name, char *message",
            'assert(strcmp(name, "Player") == 0 && strcmp(message, "lobby hello") == 0); lobby = true;',
        ),
    }
    source = r"""
#include "n02/kcore/kaillera_core.h"
#include <cassert>
#include <cstdlib>
#include <cstring>
bool lobby, created, started, received;
int PACKETLOSSCOUNT, SOCK_RECV_PACKETS, SOCK_RECV_BYTES, SOCK_SEND_PACKETS, SOCK_SEND_BYTES, SOCK_SEND_RETR;
void kaillera_core_debug(const char *, ...) {}
void kaillera_error_callback(const char *, ...) {}
"""
    header = (ROOT / "n02/kcore/kaillera_core.h").read_text()
    for name, params in dict.fromkeys(
        re.findall(r"^void (kaillera_\w+_callback)\(([^\n]*)\);", header, re.M)
    ):
        if name == "kaillera_error_callback":
            continue
        params, body = callbacks.get(name, (params, ""))
        source += f"void {name}({params}) {{ {body} }}\n"
    source += r"""
int main(int argc, char **argv) {
    char name[] = "Player", host[] = "127.0.0.1", app[] = "Snes9x++ 0.2";
    assert(argc == 2 && kaillera_core_initialize(0, app, name, 1));
    assert(kaillera_core_connect(host, std::atoi(argv[1])));
    for (int i = 0; i < 10 && !kaillera_logged_in(); ++i) kaillera_step(100);
    assert(kaillera_logged_in());

    char lobby_text[] = "lobby hello";
    kaillera_chat_send(lobby_text);
    for (int i = 0; i < 10 && !lobby; ++i) kaillera_step(100);
    assert(lobby);

    char game[] = "Test Room";
    kaillera_create_game(game);
    for (int i = 0; i < 10 && !created; ++i) kaillera_step(100);
    assert(created);

    kaillera_start_game();
    for (int i = 0; i < 10 && !started; ++i) kaillera_step(100);
    assert(started);

    char text[] = "hello";
    kaillera_game_chat_send(text);
    unsigned char frame[40] = {1, 2, 3, 4, 5};
    assert(kaillera_modify_play_values(frame, 5) == 5);
    for (int i = 0; i < 5; ++i) assert(frame[i] == i + 1);
    assert(received);

    kaillera_leave_game();
    char quit[] = "Goodbye";
    kaillera_disconnect(quit);
    kaillera_core_cleanup();
    assert(!kaillera_is_connected());
}
"""
    (directory / "client.cpp").write_text(source)
    executable = directory / "client"
    subprocess.run(
        [
            "c++", "-std=c++17", "-g", "-fsanitize=address,undefined",
            "-I", str(ROOT), str(directory / "client.cpp"),
            str(ROOT / "n02/common/k_socket.cpp"), str(ROOT / "n02/kcore/kaillera_core.cpp"),
            "-o", str(executable),
        ],
        check=True,
    )
    return executable


def instruction(op, user=b"", payload=b""):
    return bytes([op]) + user + b"\0" + payload


def packet(*entries):
    return bytes([len(entries)]) + b"".join(
        struct.pack("<HH", sequence, len(body)) + body for sequence, body in entries
    )


def run_server(hello, game):
    request, source = hello.recvfrom(1024)
    assert request == b"HELLO0.83\0"
    hello.sendto(b"HELLOD00D" + str(game.getsockname()[1]).encode() + b"\0", source)

    def receive(op):
        for _ in range(30):
            data, peer = game.recvfrom(4096)
            if data[5] == op:
                return data, peer
        raise AssertionError(f"Missing Kaillera opcode {op}")

    login, peer = receive(3)
    assert b"Player\0Snes9x++ 0.2\0\x01" in login
    game.sendto(packet((0, instruction(4, payload=bytes(8)))), peer)
    lobby, _ = receive(7)
    assert b"lobby hello\0" in lobby
    game.sendto(packet((1, instruction(7, b"Player", b"lobby hello\0"))), peer)
    create, _ = receive(10)
    assert b"Test Room\0" in create
    room = b"Test Room\0Snes9x++ 0.2\0" + struct.pack("<I", 7)
    game.sendto(packet((2, instruction(10, b"Player", room))), peer)
    receive(17)
    game.sendto(packet((3, instruction(17, payload=struct.pack("<HBB", 0, 1, 1)))), peer)
    chat, _ = receive(8)
    assert b"hello\0" in chat
    receive(21)
    # Kaillera lists newest instructions first. Chat and ready may arrive together.
    game.sendto(packet((5, instruction(21)), (4, instruction(8, b"Player", b"hello\0"))), peer)
    frame, _ = receive(18)
    payload = b"\x05\x00\x01\x02\x03\x04\x05"
    assert frame[7:14] == payload
    game.sendto(packet((6, instruction(18, payload=payload))), peer)
    receive(11)
    receive(1)


def main():
    with tempfile.TemporaryDirectory(prefix="snes9x-n02-") as temp:
        client = build_client(pathlib.Path(temp))
        with socket.socket(type=socket.SOCK_DGRAM) as hello, socket.socket(type=socket.SOCK_DGRAM) as game:
            for endpoint in (hello, game):
                endpoint.bind(("127.0.0.1", 0))
                endpoint.settimeout(5)
            errors = []

            def server():
                try:
                    run_server(hello, game)
                except Exception as error:
                    errors.append(error)

            thread = threading.Thread(target=server)
            thread.start()
            try:
                result = subprocess.run([str(client), str(hello.getsockname()[1])], timeout=12)
            finally:
                thread.join()
            if errors:
                raise errors[0]
            result.check_returncode()

    print("Native n02 login, lobby chat, room creation, game chat, frame exchange and cleanup passed.")


if __name__ == "__main__":
    main()
