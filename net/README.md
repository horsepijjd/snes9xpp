# Snes9x++ Network Play

The session, rollback controller, Win32 dialogs and loopback suite are adapted
from FCEUXK revision faef6e83c9e5d71ab829c6c1ba50cefd85521d72. Original
copyright notices are retained. See COPYING, the wolfSSL submodule license,
and the separate Snes9x LICENSE. Review redistribution terms before shipping
a combined binary.

## Build and test

Initialize the project's Git submodules, including `third_party/wolfssl`.
Build `win32/snes9xw.sln` with the v141_xp toolset and CMake 3.16 or newer
on PATH. MSBuild calls `scripts/build-wolfssl.ps1` for the selected platform
and runtime. To prebuild x64 and exercise the engine, use a VS x64 developer
command prompt at the repository root.

```bat
powershell -NoProfile -File scripts\build-wolfssl.ps1 -Platform x64
tests\run_net_tests.cmd
python tests\test_native_windows.py win32\snes9xpp-x64.exe
```

Pass the ZBattle II executable as a second argument to the Windows test to
also test directory registration, browsing and joining over TCP and UDP,
including ROM transfer to empty clients. The tests use temporary profiles
and a generated LoROM. Run `python win32/generate_kaillera_game_names.py
--check` to check the SNES and Satellaview catalogue.

## Protocol

The native game protocol uses an eight-byte S9XPPNET preamble and version 1.
UDP streams have S9U1 framing. Each input is a little-endian 16-bit SNES
joypad bitmap. A confirmed frame carries four bitmaps and an active mask.
The host supplies the loaded cartridge SHA-256, timing settings, and either
SRAM or an in-memory snapshot. Save states include SRAM. The rollback
controller replays mispredictions without presenting intermediate frames
and delivers chat only on confirmation. Spectators consume confirmed frames.

ZBattle II uses separate S9HOST1, S9LIST1, S9PROBE1 and S9PROOF1 commands.
See directory.h for fields. The server is maintained and released separately
at [ZBattle II](https://github.com/horsepijjd/zbattle-ii/releases/tag/v0.3.0).
Use version 0.3.0 or newer to list Snes9x++ games.

## Linux and macOS

Initialize submodules before building. CMake builds the pinned wolfSSL library
with the same TLS and DTLS features on all desktop ports. The GTK and Qt
projects build it automatically. For X11 run `./configure --enable-netplay`
and `make` in unix with zlib and libcurl development files. For desktop
libretro run `make -C libretro`. Use separate source trees for X11 and
libretro since their Makefiles write object files next to their sources.

Before opening the macOS project in Xcode, run these commands at the root
for the architecture you plan to build.

```sh
cmake -S net -B build/net-macos -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64
cmake --build build/net-macos --target net_test --parallel
build/net-macos/net_test
```

The same commands without CMAKE_OSX_ARCHITECTURES also run the standalone
loopback suite on Linux.
