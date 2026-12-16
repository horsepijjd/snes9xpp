"""Exercise desktop netplay over loopback via the real libretro core and Ctrl+T."""
import ctypes as c
import multiprocessing as mp
import os
from pathlib import Path
import socket
import sys
import tempfile
import time

from test_native_windows import cartridge


class Game(c.Structure):
    _fields_ = [("path", c.c_char_p), ("data", c.c_void_p),
                ("size", c.c_size_t), ("meta", c.c_char_p)]


def peer(path, home, control):
    os.environ["HOME"] = home
    core = c.CDLL(path)
    keyboard_type = c.CFUNCTYPE(None, c.c_bool, c.c_uint, c.c_uint, c.c_uint16)
    keyboard = None

    @c.CFUNCTYPE(c.c_bool, c.c_uint, c.c_void_p)
    def environment(command, data):
        nonlocal keyboard
        if command == 12:  # RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK
            keyboard = c.cast(data, c.POINTER(keyboard_type))[0]
            return True
        return command == 10  # accept RGB565

    presented = 0

    @c.CFUNCTYPE(None, c.c_void_p, c.c_uint, c.c_uint, c.c_size_t)
    def video(*_):
        nonlocal presented
        presented += 1

    @c.CFUNCTYPE(c.c_size_t, c.c_void_p, c.c_size_t)
    def audio(_, frames):
        return frames

    @c.CFUNCTYPE(None)
    def poll():
        pass

    @c.CFUNCTYPE(c.c_int16, c.c_uint, c.c_uint, c.c_uint, c.c_uint)
    def buttons(*_):
        return 0

    core.retro_set_environment(environment)
    core.retro_set_video_refresh(video)
    core.retro_set_audio_sample_batch(audio)
    core.retro_set_input_poll(poll)
    core.retro_set_input_state(buttons)
    core.retro_init()
    core.retro_get_memory_size.restype = c.c_size_t
    core.retro_load_game.restype = c.c_bool
    rom = c.create_string_buffer(bytes(cartridge()))
    game = Game(b"fixture.sfc", c.addressof(rom), len(rom)-1, None)
    assert keyboard
    loaded = core.retro_load_game(c.byref(game))
    assert loaded
    assert core.retro_get_memory_size(0) > 0
    control.send("ready")
    try:
        while True:
            if control.poll():
                cmd = control.recv()
                if cmd == "stop":
                    break
                if cmd == "check":
                    control.send((presented, core.retro_get_memory_size(0)))
                else:
                    keyboard(True, ord("t"), 0, 2)
                    for ch in "/net " + cmd:
                        keyboard(True, ord(ch), ord(ch), 0)
                    keyboard(True, 13, 0, 0)
            core.retro_run()
            time.sleep(.008)
    finally:
        core.retro_unload_game()
        core.retro_deinit()


def run(core):
    with tempfile.TemporaryDirectory() as tmp:
        peers = []
        clients = []
        with socket.socket(type=socket.SOCK_DGRAM) as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]

        def start(i):
            home = Path(tmp) / str(i)
            home.mkdir()
            (home / ".snes9xpp-netplay").write_text(
                f"port={port}\nprotocol=UDP\nencryption=Game\nforce=on\nrollback=on\n"
                f"late=on\nspectate={'on' if i == 2 else 'off'}\n")
            conn, child = mp.Pipe()
            proc = mp.Process(target=peer, args=(core, str(home), child))
            proc.start()
            child.close()
            peers.append(proc)
            clients.append(conn)
            if not conn.poll(20):
                raise TimeoutError(f"Peer {i} did not load the cartridge")
            try:
                assert conn.recv() == "ready"
            except EOFError as exc:
                proc.join(2)
                raise RuntimeError(f"Peer {i} exited during startup ({proc.exitcode})") from exc
            conn.send("host" if i == 0 else "join 127.0.0.1")

        def state(i):
            clients[i].send("check")
            assert clients[i].poll(10)
            return clients[i].recv()

        def wait_guest(i):
            until = time.monotonic() + 35
            while time.monotonic() < until:
                if i == 1:
                    clients[0].send("start")
                time.sleep(.35)
                if state(i)[1] == 0:
                    return
            raise TimeoutError(f"Peer {i} never entered a protected game")

        try:
            start(0)
            time.sleep(.5)
            start(1)
            wait_guest(1)
            start(2)
            wait_guest(2)
            before = [state(i)[0] for i in range(3)]
            deadline = time.monotonic() + 20
            while time.monotonic() < deadline:
                time.sleep(.3)
                after = [state(i) for i in range(3)]
                if all(a[0] >= b + 30 for a, b in zip(after, before)):
                    break
            else:
                raise TimeoutError((before, after))
            assert after[0][1] > 0 and after[1][1] == after[2][1] == 0
            clients[0].send("leave")
            time.sleep(.3)
            assert state(1)[1] == state(2)[1] == 0
            print("UDP Game, rollback, late spectator and SRAM protection passed", before, after)
        finally:
            for conn in clients:
                try:
                    conn.send("stop")
                except (BrokenPipeError, EOFError):
                    pass
            for proc in peers:
                proc.join(5)
                if proc.is_alive():
                    proc.kill()
                    proc.join()
        assert all(p.exitcode == 0 for p in peers)


if __name__ == "__main__":
    mp.set_start_method("spawn")
    run(str(Path(sys.argv[1]).resolve()))
