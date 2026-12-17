# Snes9x++ 0.3 (core 1.63)
*Snes9x++ - Super Nintendo Entertainment System (TM) emulator with Kaillera*

This is the official source code repository for the Snes9x++ project.

## Features
 
- **Old font restored** - The classic font has been restored for authentic nostalgia
- **Kaillera added** - Kaillera client support for multiplayer gaming
- **SRAM/savestate/hacks automatic sync through Kaillera** - Automatically syncs SRAM, savestates, and hacks (like Super FX overclock) during Kaillera sessions
- **Netplay fixed** - Netplay functionality has been fixed
- **On-screen chat for Kaillera and netplay** - Built-in on-screen chat for both Kaillera and netplay sessions
- **Matterbridge chat** - Two-way chat with IRC, Discord, and other services during offline games and hosted TCP netplay
- **Kaillera and Netplay won't overwrite your SRAM if you aren't hosting** - Protection against accidental SRAM overwrites when joining games
- **Automatic SMV recording** - Automatic SMV recording for netplay, Kaillera, and offline gameplay
- **SMV to AVI easy conversion** - Easy conversion of SMV movies to AVI format
- **Can save patched ROMs** - Ability to save ROMs that have been patched
- **Automatic multitap type selection on Kaillera** - Automatic multitap type selection during Kaillera sessions
- **Sync improvements** - Netplay host can select the input type for the session, more desync prevention

## Network Play on Windows

1. Open **Netplay → Options** to choose TCP or UDP, the port (default 4046),
   username, encryption, input delay and transfer permissions. Hosts can
   enable rollback and allow spectators. To watch, check **Join as Spectator**.
2. The host loads a ROM and selects **Netplay → Act as Server**. Allow
   inbound traffic for the selected protocol.
3. Guests load the same cartridge, select the same protocol in Options, then
   open **Netplay → Connect to Server** and enter the address and port.
4. When everyone appears in the session window, the host presses **Start Game**.
   Each player uses their first local joypad. Use the chat hotkey during play.
   Reopen the window with **Netplay → Session** or leave with
   **Netplay → Disconnect from Server**.

For older Snes9x peers, disconnect first, then select **Use Legacy TCP** in
**Netplay → Options** and click **OK**. Reopen **Options** for the original
port and synchronization settings. **Connect to Server**, **Act as Server**
and **Disconnect from Server** now use the original Snes9x protocol.
The classic ROM and resync commands replace Waiting Games and Session.
Clear **Use Legacy TCP** in the same dialog to restore your modern settings.
Kaillera remains available from the Netplay menu.

The host can use delay-based play or **Rollback** with an eight-frame prediction
window. Choose Auto or a fixed delay. Up to four players and eight read-only
spectators can connect. Three or four controller slots use the SNES multitap.
Guests keep SRAM write protection until they load an offline ROM. The host
can start from the current state or reset with synchronized SRAM. Joining
during play requires state transfer. The host can load a save slot for
everyone when all peers allow state transfer. Enable optional ROM transfer only for
cartridges you have permission to share. Received ROMs run in memory.
Use trusted hosts for ROMs and states. Stop movie and AVI recording before
connecting.

In **Netplay → Options → Encryption**, choose a level and use **Force Encryption**
to require it. TCP uses wolfSSL TLS 1.3 and UDP uses DTLS 1.3.

| Level | Lobby, chat and transfers | Controller frames |
| --- | --- | --- |
| None | Plaintext | Plaintext |
| Data | Encrypted | Plaintext |
| Game | Encrypted | Encrypted |

Advanced settings control cipher and key exchange preferences and PEM
certificate/key paths. For a direct connection with a generated certificate,
compare the displayed fingerprint with the host over a trusted channel.

In **Netplay → Waiting Games**, enter a directory host or host:port.
Use the separate [ZBattle II 0.3.0 server](https://github.com/horsepijjd/zbattle-ii/releases/tag/v0.3.0) with `snes9xpp` enabled. The default ports
are 7846 for plaintext and 7847 for TLS. Use TLS for encrypted listings and
certificate fingerprint pinning. Hosts check **List My Game When Hosting**
before connecting. Guests press **Refresh**, select a row and join. The
emulator also accepts `snes9xpp://host:4046?transport=udp` as a command-line
argument. To open those links from a browser, optionally run
`scripts/register-links.ps1` for the current Windows account.
[Protocol and build notes](net/README.md) cover the server update
and tests.

## Native netplay on other desktop ports

Load a cartridge first and keep emulation running. GTK, Qt on Linux and macOS
offer **Connect to Server**, **Act as Server**, **Start Game**, **Session**,
**Waiting Games** and **Options** in the Netplay menu. Enter the directory
address in Options before opening Waiting Games. Choose a game to join
using its advertised transport. Use **Session** to check lobby status.
The desktop settings are saved in `~/.snes9xpp-netplay`. Changes take effect
on the next connection. Use **Send Chat** for messages during play.

Unix/X11 and desktop libretro use **Ctrl+T**. Enable Game Focus in RetroArch.
Type one command per line. The following example hosts an encrypted UDP game.

```text
/net set name Alice
/net set protocol UDP
/net set encryption Game
/net set force on
/net set rollback on
/net set late on
/net host
/net status
/net start
```

Guests select the matching transport and use `/net join host:4046` or
`/net join snes9xpp://host:4046?transport=udp`. To watch, set
`/net set spectate on` first. Set `/net set directory example.org`, then
`/net waiting`, `/net show 1` and `/net game 1` to browse and join by number.
Hosts can enable listing with `/net set list on`. Use `/net leave` to end a
session. If the client reports an unverified certificate, compare its
fingerprint with the host before sending `/net trust yes` through chat.

| Option | Values |
| --- | --- |
| protocol, encryption | TCP or UDP, None or Data or Game |
| port, players, delay | 1024–65535, 2–4, auto or 0–20 frames |
| name, directory, cert, key | Username, directory host or host:port, PEM certificate and private key paths |
| rollback, force, separate, spectate, spectators, late | on or off |
| states, current, rom, tls, list | on or off |

The libretro frontend owns the cartridge, so guests load a matching local
ROM. Use this connection mode by itself, with frontend netplay, rewind,
run-ahead and automatic state loading turned off. Console and mobile
libretro targets without desktop networking retain their existing behavior.

## Cartridge titles

Kaillera and native netplay across the desktop ports use the bundled
No-Intro SNES and Satellaview DATs. Keep one dated DAT per system in
`data/` and run `python win32/generate_kaillera_game_names.py` to regenerate
the table. The lookup uses SHA-256 on headerless bytes, with size and CRC32
for the seven entries lacking SHA-256. The cheat database remains available
for cheats.

## Matterbridge chat

Add a dedicated Matterbridge API account to the gateway that contains your IRC,
Discord, or other channels. Set a message buffer and add the API channel in both
directions. Give each concurrently bridged session its own API account because `/api/messages`
consumes that account's message buffer. See the [Matterbridge API setup guide](https://github.com/42wim/matterbridge/wiki/API).

```toml
[api.snes9x]
BindAddress = "127.0.0.1:4242"
Buffer = 100
RemoteNickFormat = "{NICK}"

# Add to the gateway that already contains your external channels.
[[gateway.inout]]
account = "api.snes9x"
channel = "api"
```

With a game loaded, open **Netplay → Chat Options** on Windows, macOS, or the Unix Qt build. On GTK, use **File → Netplay Options → Chat Options**. If you are hosting TCP netplay on Windows or GTK, open it once the room is running. Enter the API base URL, the gateway's name, and the API account's token if configured. Enable Matterbridge and choose **Apply**. Use HTTPS for a remote API that requires a token.

On Windows, use the chat hotkey. On GTK, use **File → Send Netplay Chat**. On Qt and macOS, use **Netplay → Send Chat**. Every player in a hosted TCP room uses their usual game chat. Their messages reach the external channels under their player names, and replies appear in the game chat with a `[Matterbridge]` label. The URL and gateway are saved across restarts. The token stays in memory, and bridging must be enabled for each offline or hosted session.

## Non-Windows ports

GTK, Qt on Linux, macOS, Unix/X11 with zlib, and the Linux and macOS desktop
libretro builds use the bundled native n02 client. The desktop Linux builds
require libcurl development files for Kaillera Reborn's HTTPS directory.

In GTK, Qt, and macOS, open the Kaillera client from the emulator menu.

- On **Servers**, add a favorite or use **Browse Servers** to open the master
  list and waiting games. Select a server to ping it. Load the matching ROM
  before joining a waiting game.
- The connected **Lobby** shows chat, users, and games. **Game Room** has its
  own chat, player list, and controls to start or record the game.
- On **P2P**, load the same ROM on both peers. The host shares their address
  and UDP port. The guest connects to that address. Both select **Ready**.
- **Recordings** shows the `.krec` library and can open a file from another
  folder. Load the matching ROM before playing a recording. KRC1 recordings
  store inputs, chat, and synchronized emulator state.

**Send Chat** also works during TCP netplay. The host can send current save
RAM with **Sync Kaillera SRAM** and load savestates when transfers are enabled.

On Unix/X11 and desktop libretro, open the Kaillera command input with
**Ctrl+T**. Use `/servers` or `/waiting` to load the directory, `/entry N`
to view an entry, and `/select N` to connect. Use `/hostp2p PORT NICK` or
`/joinp2p HOST PORT NICK` and then `/ready`. Use `/recordkrec FILE` to
record the next game, `/playkrec FILE` to replay it, and `/disconnect` to stop.
In RetroArch, enable Game Focus to send keyboard input to the core.

GTK and macOS expose **Use ZSNES text** in Display preferences. Qt exposes it in
the Display settings, and libretro exposes it as a core option. Unix/X11 accepts
`-zsnesfont`. In the desktop ports, chat recorded alongside a movie is stored
in a matching `.chat` file.

Recordings and exports use OpenDML to keep long captures in a single AVI file.
Windows prompts for the video codec. When ACM Compression is enabled, it opens
the system audio codec selector for recordings with sound. Choose PCM for uncompressed audio or
an installed ACM encoder that accepts the recording's sample rate and channel count.
MP3 and AC-3 availability depends on which encoders are installed for the
32-bit or 64-bit application.

On Windows, open **File → Advanced AVI Options** to configure the next recording.

- **OpenDML** is on by default. Turn it off to split long captures into classic
  AVI files near 2 GB. Subsequent files use names such as `game_part2.avi`.
- **ACM Compression** is on by default. Turn it off to record PCM without opening
  the audio codec selector.
- **Use dwStart** is on by default. Measured codec delay is compensated using the
  video stream's start time. Turn it off to hold the first frame instead.
- **Don't add GUI to Image While Recording** is off by default. Turn it on to keep
  on-screen text and indicators out of the AVI while showing them in the preview.

GTK, Qt, and macOS let you toggle lossless PNG video and IMA ADPCM audio
independently when exporting an SMV. Turn either option off to use raw video
or PCM audio. On Unix/X11, add `-avi-raw-video` or `-avi-pcm-audio` to the
`-movieavi` command. PNG requires zlib.

Unix/X11 also accepts `-kaillera HOST PORT NICK`, `-kaillera-servers`,
`-kaillera-waiting`, `-kaillera-p2p-host PORT NICK`,
`-kaillera-p2p-join HOST PORT NICK`, `-recordkrec FILE`, and
`-playkrec FILE`. Configure TCP netplay at build time with
`--enable-netplay`. Use `-saverom FILE.sfc` to export a loaded ROM or
`-playmovie FILE.smv -movieavi FILE.avi` to convert a movie.

## Tests

On Linux with a C++ compiler, run `python3 tests/test_n02_transport.py` to
test server mode and `python3 tests/test_extended.py` to test P2P and KREC.

Run `python3 tests/test_avi_capture.py --large-file` on Linux to check decoded
audio/video timing and seeking past 4 GiB. These tests use FFmpeg and a C++
compiler.
