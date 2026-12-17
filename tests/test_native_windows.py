"""Run a Windows host, guest and late spectator with an original 32 KiB LoROM fixture.

Usage: python tests/test_native_windows.py win32/snes9xpp-x64.exe [zbattle-ii.exe]
"""
import ctypes as c
import re
from ctypes import wintypes as w
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import time


def cartridge():
    data = bytearray(32768)
    # SEI, CLC, XCE, then increment a WRAM byte in a loop.
    data[:7] = bytes.fromhex("78 18 fb e6 00 80 fc")
    data[0x7fc0:0x7fd5] = b"SNES NETWORK TEST".ljust(21)
    data[0x7fd5:0x7fdc] = bytes([0x20, 2, 5, 3, 1, 0, 0])
    data[0x7fdc:0x7fe0] = bytes.fromhex("ff ff 00 00")
    data[0x7ffc:0x7ffe] = bytes.fromhex("00 80")
    return data


def run(exe, udp, directory=None):
    user = c.windll.user32
    send = user.SendMessageW
    send.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
    send.restype = c.c_ssize_t
    user.GetDlgItem.restype = w.HWND
    callback = c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
    processes = []
    rooms = []

    def read(hwnd):
        buf = c.create_unicode_buffer(512)
        send(hwnd, 13, len(buf), c.addressof(buf))
        return buf.value

    def set_text(hwnd, item, text):
        control = user.GetDlgItem(hwnd, item)
        buf = c.create_unicode_buffer(text)
        assert send(control, 12, 0, c.addressof(buf))
        assert read(control) == text

    def status():
        return [read(user.GetDlgItem(room, 46725)) for room in rooms]

    def frames():
        return [int(match[1]) if (match := re.search(r"Frame (\d+)", text)) else -1 for text in status()]

    def wait(check):
        end = time.monotonic() + 20
        while time.monotonic() < end:
            value = check()
            if value:
                return value
            if any(proc.poll() is not None for proc in processes):
                raise RuntimeError([p.poll() for p in processes], status())
            time.sleep(.08)
        raise TimeoutError(status(), [windows(p) for p in processes])

    def windows(proc):
        result = {}

        @callback
        def visit(hwnd, _):
            pid = w.DWORD()
            user.GetWindowThreadProcessId(hwnd, c.byref(pid))
            if pid.value == proc.pid:
                result[hwnd] = read(hwnd)
            return True

        user.EnumWindows(visit, 0)
        return result

    def dialog(proc, text):
        return wait(lambda: next((h for h, title in windows(proc).items() if text in title), None))

    def click(dlg, item):
        send(user.GetDlgItem(dlg, item), 0xf5, 0, 0)

    def select(dlg, item, value):
        assert send(user.GetDlgItem(dlg, item), 0x14e, value, 0) == value
        send(dlg, 0x111, item | (1 << 16), user.GetDlgItem(dlg, item))

    def launch(i):
        folder = Path(tmp) / str(i)
        folder.mkdir()
        app = shutil.copy2(exe, folder)
        rom = folder / "fixture.sfc"
        rom.write_bytes(cartridge())
        # Directory guests deliberately start with no game loaded.
        proc = subprocess.Popen([app] if i and directory else [app, str(rom)], cwd=folder)
        processes.append(proc)
        main = dialog(proc, "Snes9x++ 0.3 core 1.63")
        user.PostMessageW(main, 0x111, 40080, 0)  # Options
        options = dialog(proc, "Netplay Options")
        assert "Waiting Games" in read(user.GetDlgItem(options, 46730))
        if i == 1:
            set_text(options, 46708, "Guest One")
        if not directory or not i:
            select(options, 46711, int(udp))
        if directory:
            click(options, 46709)  # opt in to in-memory transfer
        if i == 0:
            set_text(options, 46705, str(port))
            click(options, 46703)
            if directory:
                click(options, 46712)  # start from current state
                select(options, 46706, 1)  # keep a player slot open for the listing
            else:
                click(options, 46704)
                click(options, 46729)
                security = dialog(proc, "Netplay Encryption")
                select(security, 46741, 2 if udp else 1)
                click(security, 46742)
                click(security, 2)
        elif i == 2:
            click(options, 46702)
        click(options, 1)
        if directory:
            user.PostMessageW(main, 0x111, 46852, 0)
            games = dialog(proc, "Waiting Games")
            set_text(games, 46801, directory)
            click(games, 46802)  # plaintext on this loopback server
            if i == 0:
                click(games, 46804)
                click(games, 2)
            else:
                click(games, 46803)
                listing = user.GetDlgItem(games, 46805)
                wait(lambda: send(listing, 0x18b, 0, 0) == 1)
                assert send(listing, 0x186, 0, 0) == 0
                send(games, 0x111, 46805 | (1 << 16), listing)
                click(games, 46807)
        if i == 0:
            user.PostMessageW(main, 0x111, 40077, 0)  # Act as Server
        elif not directory:
            user.PostMessageW(main, 0x111, 40078, 0)  # Connect to Server
            connect = dialog(proc, "Connect to Server")
            set_text(connect, 1086, "127.0.0.1")
            set_text(connect, 1087, str(port))
            click(connect, 1)
        rooms.append(dialog(proc, "Netplay Session"))
        return main

    with socket.socket(type=socket.SOCK_DGRAM if udp else socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
        try:
            host = launch(0)
            wait(lambda: "Waiting" in status()[0])
            if directory:
                wait(lambda: "Listed" in status()[0])
            user.PostMessageW(rooms[0], 0x10, 0, 0)
            wait(lambda: not user.IsWindowVisible(rooms[0]))
            user.PostMessageW(host, 0x111, 46850, 0)  # reopen Session
            wait(lambda: user.IsWindowVisible(rooms[0]))
            launch(1)
            wait(lambda: user.IsWindowEnabled(user.GetDlgItem(rooms[0], 46731)))
            click(rooms[0], 46731)
            wait(lambda: all("Playing" in text for text in status()))
            wait(lambda: min(frames()) >= 30)
            launch(2)
            wait(lambda: "Watching" in status()[2] and all("1 spectator" in text for text in status()))
            baseline = max(frames())
            wait(lambda: min(frames()) >= baseline + 30)
            print("UDP" if udp else "TCP", status(), flush=True)
            level = "None" if directory else ("Game" if udp else "Data")
            mode = "Delay" if directory else "Rollback"
            assert all(mode in text and level in text for text in status())
            user.PostMessageW(host, 0x111, 40079, 0)
            wait(lambda: all("Playing" not in text and "Watching" not in text for text in status()))
        finally:
            for proc in processes:
                for hwnd, title in windows(proc).items():
                    if "Snes9x++ 0.3 core" in title:
                        user.PostMessageW(hwnd, 0x10, 0, 0)
            for proc in processes:
                try:
                    proc.wait(timeout=4)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
        time.sleep(.5)  # Windows may briefly retain a handle to the working directory.
        for guest in ("1", "2"):
            assert not list((Path(tmp) / guest).rglob("*.srm")), "guest wrote SRAM"
        if not directory:
            processes.clear()
            rooms.clear()
            folder = Path(tmp) / "1"
            proc = subprocess.Popen([folder / exe.name], cwd=folder)
            processes.append(proc)
            try:
                main = dialog(proc, "Snes9x++ 0.3 core 1.63")
                user.PostMessageW(main, 0x111, 40080, 0)
                room = dialog(proc, "Netplay Options")
                assert read(user.GetDlgItem(room, 46708)) == "Guest One"
                assert send(user.GetDlgItem(room, 46711), 0x147, 0, 0) == int(udp)
                click(room, 2)
                user.PostMessageW(main, 0x111, 40078, 0)
                connect = dialog(proc, "Connect to Server")
                assert read(user.GetDlgItem(connect, 1086)) == "127.0.0.1"
                assert read(user.GetDlgItem(connect, 1087)) == str(port)
                click(connect, 1088)
                assert not read(user.GetDlgItem(connect, 1086))
                click(connect, 2)

                # Select original TCP, then confirm it survives a restart.
                user.PostMessageW(main, 0x111, 40080, 0)
                options = dialog(proc, "Netplay Options")
                click(options, 46701)
                assert not user.IsWindowEnabled(user.GetDlgItem(options, 46711))
                click(options, 1)
                user.PostMessageW(main, 0x10, 0, 0)
                proc.wait(timeout=5)
                processes.clear()
                # Cover both joining before a cartridge is loaded and normal play.
                def legacy_launch(folder):
                    args = [folder / exe.name]
                    if not udp:
                        args.append(str(folder / "fixture.sfc"))
                    proc = subprocess.Popen(args, cwd=folder)
                    processes.append(proc)
                    prefix = "" if udp else "fixture - "
                    return proc, dialog(proc, prefix + "Snes9x++ 0.3 core 1.63")

                proc, main = legacy_launch(folder)

                def check_menu(legacy):
                    user.GetMenu.restype = w.HMENU
                    user.GetMenuState.argtypes = [w.HMENU, w.UINT, w.UINT]
                    send(main, 0x211, 0, 0)  # WM_ENTERMENULOOP
                    menu = user.GetMenu(main)
                    assert menu
                    assert (user.GetMenuState(menu, 40082, 0) != -1) == legacy
                    assert (user.GetMenuState(menu, 46852, 0) != -1) != legacy
                    send(main, 0x212, 0, 0)

                check_menu(True)
                user.PostMessageW(main, 0x111, 40080, 0)
                classic = dialog(proc, "Netplay Options")
                assert user.GetDlgItem(classic, 1096)
                assert send(user.GetDlgItem(classic, 46701), 0xf0, 0, 0) == 1
                with socket.socket() as sock:
                    sock.bind(("127.0.0.1", 0))
                    port = sock.getsockname()[1]
                set_text(classic, 1099, str(port))
                click(classic, 1)
                user.PostMessageW(main, 0x111, 40078, 0)
                connect = dialog(proc, "Connect to Server")
                assert not user.IsWindowEnabled(main)  # original modal dialog
                assert read(user.GetDlgItem(connect, 1087)) == str(port)
                click(connect, 2)
                user.PostMessageW(main, 0x111, 40077, 0)
                note = dialog(proc, "Note")
                assert str(port) in read(user.GetDlgItem(note, 65535))
                user.PostMessageW(note, 0x10, 0, 0)
                guest, client = legacy_launch(Path(tmp) / "2")
                user.PostMessageW(client, 0x111, 40080, 0)
                options = dialog(guest, "Netplay Options")
                click(options, 46701)
                click(options, 1)
                user.PostMessageW(client, 0x111, 40078, 0)
                connect = dialog(guest, "Connect to Server")
                set_text(connect, 1086, "127.0.0.1")
                set_text(connect, 1087, str(port))
                click(connect, 1)

                def connected():
                    send(client, 0x211, 0, 0)
                    state = user.GetMenuState(user.GetMenu(client), 40079, 0)
                    send(client, 0x212, 0, 0)
                    return (state & 3) == 0

                wait(connected)
                time.sleep(2)  # allow the legacy server to send its initial reset
                assert guest.poll() is None and proc.poll() is None and connected()
                user.PostMessageW(client, 0x111, 40079, 0)
                user.PostMessageW(client, 0x10, 0, 0)
                guest.wait(timeout=5)
                processes.remove(guest)
                user.PostMessageW(main, 0x111, 40079, 0)
                user.PostMessageW(main, 0x111, 40080, 0)
                classic = dialog(proc, "Netplay Options")
                click(classic, 46701)
                click(classic, 1)
                check_menu(False)
                user.PostMessageW(main, 0x111, 40080, 0)
                options = dialog(proc, "Netplay Options")
                assert send(user.GetDlgItem(options, 46711), 0x147, 0, 0) == int(udp)
                click(options, 2)
                print("Legacy TCP menu, settings and original dialogs passed", flush=True)
                user.PostMessageW(main, 0x10, 0, 0)
                proc.wait(timeout=5)
            finally:
                for child in processes:
                    if child.poll() is None:
                        child.kill()
                        child.wait()


if __name__ == "__main__":
    emulator = Path(sys.argv[1]).resolve()
    for transport in (True, False):
        run(emulator, transport)
    if len(sys.argv) > 2:
        with tempfile.TemporaryDirectory() as tmp:
            config = Path(tmp) / "directory.json"
            config.write_text('{"netplay_port":0,"netplay_host":"127.0.0.1"}')
            server = subprocess.Popen([str(Path(sys.argv[2]).resolve()), "--port", "0", "--config", str(config)],
                                      cwd=tmp, stdout=subprocess.PIPE, text=True)
            try:
                server.stdout.readline()
                port = int(server.stdout.readline().split()[-1])
                for transport in (True, False):
                    run(emulator, transport, f"127.0.0.1:{port}")
            finally:
                server.terminate()
                server.wait(timeout=5)
