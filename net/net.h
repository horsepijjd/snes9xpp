// Snes9x++ native netplay: public API.
// Copyright (C) 2026 the FCEUXK authors. GPL-2.0-or-later (see COPYING); GPL-3.0-or-later when
// linked with wolfSSL. Design ported from VirtuaNES-K's KNet by the same author.
//
// See README.md in this directory for the wire protocol and a usage walkthrough.
// All strings are UTF-8. Only Session::Close, Session::WaitConfirmed and ListGames block.

#ifndef SNES9XPP_NET_NET_H
#define SNES9XPP_NET_NET_H

#include <stddef.h>
#include <stdint.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace snes9xpp {
namespace net {

typedef std::vector<uint8_t> Bytes;

enum {
	kMaxPlayers = 4,
	kSpectatorSlot = 4,       // selfSlot of a spectator
	kMaxDelay = 20,           // frames
	kMaxSpectators = 8,
	kDefaultRollbackFrames = 8,
	kMaxRollbackFrames = 16,
	kDefaultPort = 4046,
	kDirectoryPort = 7846,    // ZBattle II, plaintext
	kDirectoryTlsPort = 7847, // ZBattle II, TLS
	kRomLimit = 16 * 1024 * 1024,
	kStateLimit = 8 * 1024 * 1024,
	kSaveLimit = 1024 * 1024,
	kSettingsLimit = 64 * 1024,
	kChatLimit = 160,         // bytes per message
	kNickLimit = 32,          // bytes per nickname
	kTitleLimit = 160         // bytes of the waiting-game title
};

enum class Transport : uint8_t { Tcp = 0, Udp = 1 };

// None: plaintext. Data: lobby, transfers and chat over TLS/DTLS, controller frames plaintext on a
// second connection. All: everything over TLS/DTLS.
enum class Encryption : uint8_t { None = 0, Data = 1, All = 2 };

enum class Choice : uint8_t { Allow = 0, Prefer = 1, Disallow = 2 };

enum Cipher { kAes128Gcm, kAes256Gcm, kChaCha20Poly1305, kCipherCount };
enum Group { kP256MlKem768, kX25519MlKem768, kP384MlKem1024, kX25519, kP256, kP384, kGroupCount };
const char* CipherName(int cipher); // "AES-128-GCM", ...
const char* GroupName(int group);   // "P-256 + ML-KEM-768", ...
const char* EncryptionName(Encryption level); // "None", "Data", "All"

struct EncryptionSettings {
	EncryptionSettings();   // None, not forced, every algorithm allowed (VirtuaNES-K's default ranking)
	Encryption level;
	// With force set, this level applies to everyone and conflicting peers are refused.
	bool force;
	// Preferred entries rank first, then allowed ones, each group in the enum order.
	Choice ciphers[kCipherCount];
	Choice groups[kGroupCount];
	// Host: PEM certificate (or full chain) and unencrypted PEM key, UTF-8 paths on every platform.
	// Empty: generated certificate.
	std::string certificateFile, privateKeyFile;
	// Host: use a generated certificate if the custom one cannot be loaded (reported in LobbyInfo).
	bool fallbackToGeneratedCertificate;
};

struct Setup {
	Setup();
	bool host;
	std::string nick;
	Transport transport;   // Host: the game's transport. Guest: must match the host's.
	uint16_t port;         // Host: listen port (0 picks one). Guest: port used when address has none.
	int inputDelay;        // -1 Auto (from ping), 0..kMaxDelay.
	bool allowRomTransfer;
	bool allowStateTransfer;
	EncryptionSettings encryption;
	uint8_t romSha[32];    // RomIdentity() of the loaded ROM. All zero: none loaded (guest).

	// Host only.
	int maxPlayers;        // 2..4 including the host.
	bool separateDelay;    // With 3-4 players, each player picks their own delay.
	bool allowSpectators;
	bool allowLateJoin;    // Players and spectators may join a running game.
	bool startFromState;   // StartGame sends StartData::state; every guest must allow state transfer.
	bool rollback;         // Rollback netplay; false selects delay-based play.
	int rollbackFrames;    // Rollback window, 1..kMaxRollbackFrames.
	bool pal;              // Auto delay counts 50 frames per second instead of 60.
	bool loopbackOnly;     // Listen on 127.0.0.1 only (tests).
	Bytes rom;             // ROM file for transfer. Needed only with allowRomTransfer.
	std::string title;     // Game name for the waiting-games list.
	std::string directory; // ZBattle II address ("host" or "host:port"). Empty: not listed.
	bool directoryTls;     // TLS directory port 7847 instead of plain 7846. Required with Data/All.
	std::string directoryTrustPem; // Extra trusted root for the TLS directory (tests).

	// Guest only.
	std::string address;   // "host" or "host:port".
	bool spectate;
	std::string expectedFingerprint; // From a TLS ZBattle II listing. Mismatch fails the join.
	// Called on the network thread when the host offers a ROM the guest has not loaded.
	// Return true and the path when a ROM with this RomIdentity is available locally.
	std::function<bool(const uint8_t sha[32], std::string& path)> findRom;
};

enum class Phase { Idle, Connecting, Lobby, Starting, Running, Ended };

struct PlayerInfo {
	PlayerInfo() : present(false), pingMs(-1), delayChoice(-1), delay(0), needsRom(false) {}
	bool present;
	std::string nick;
	int pingMs;            // round trip to the host, -1 unknown
	int delayChoice;       // the player's choice, -1 Auto
	int delay;             // frames, final once the game runs
	bool needsRom;
};

struct PeerSecurity {
	std::string label;     // "Host", "Player 2", "Spectator 1"
	std::string transport; // "TCP" or "UDP"
	std::string security;  // "Plaintext" or e.g. "TLSv1.3  TLS13-AES128-GCM-SHA256  SecP256r1MLKEM768[  + plaintext gameplay]"
};

struct LobbyInfo {
	LobbyInfo();
	Phase phase;
	bool host;
	int selfSlot;          // 0..3, kSpectatorSlot, or -1 before the host assigns one
	int maxPlayers;
	uint16_t port;         // Host: the game port in use.
	Transport transport;
	bool rollback;
	int players;           // connected players including the host
	int spectators;
	PlayerInfo slots[kMaxPlayers];
	bool separateDelay;
	bool starting;
	bool canStart;         // Host: StartGame would be accepted.
	Encryption encryption; // The level that applies now (locked once encryptionReady).
	bool encryptionReady;
	bool forcedByPeer;     // A peer's Force Encryption decides the level.
	std::string hostFingerprint;    // SHA-256 of the host certificate (hex), when TLS is used.
	bool customCertificateFailed;   // Host fell back to a generated certificate.
	std::string pendingFingerprint; // Guest: the host's custom certificate failed verification. Call ConfirmFingerprint.
	std::vector<PeerSecurity> connections;
	std::string directoryStatus;    // Host: "Listing...", "Listed", "Closed" or an error.
	std::string error;
};

struct ChatLine {
	ChatLine() : slot(0) {}
	int slot;
	std::string nick;
	std::string text;
	// "<nick>: <text>", the form used for movie subtitles.
	std::string Format() const { return nick + ": " + text; }
};

struct ConfirmedFrame {
	ConfirmedFrame() : frame(0), activeMask(0) { pads[0] = pads[1] = pads[2] = pads[3] = 0; }
	uint32_t frame;
	uint16_t pads[kMaxPlayers];
	uint8_t activeMask;        // bit n: player n is connected and controls port n
	std::vector<ChatLine> chat;
	Bytes state;               // Host-initiated state load, applied before this frame runs.
};

struct StartData {
	Bytes settings; // Opaque emulation settings from the host (Stream A's format).
	Bytes save;     // Host battery save sent to everyone.
	Bytes state;    // Required with Setup::startFromState: everyone starts from this state.
};

struct StartInfo {
	StartInfo();
	bool host, spectator;
	int selfSlot;
	int players;              // controller ports in use; 3 or 4 means the SNES multitap
	uint32_t startFrame;      // first frame this peer runs (late joiners start later than 0)
	uint8_t activeMask;       // players present at startFrame
	uint8_t delay[kMaxPlayers];
	bool rollback;
	int rollbackFrames;
	bool stateTransfer;       // Host may load states for everyone during play.
	Encryption encryption;
	Transport transport;
	uint8_t romSha[32];
	std::string localRomPath; // Guest: matching ROM found through Setup::findRom.
	Bytes rom;                // Guest: transferred ROM (verified against romSha).
	Bytes settings, save, state; // state: load before startFrame (start state or late-join state)
	std::string names[kMaxPlayers];
	std::string hostAddress;  // Guest: host address as dialed. Host: empty.
};

enum class EventType {
	LobbyChanged,   // GetLobby() changed
	LobbyChat,      // text: "<nick>: <message>" said before the game started; slot: sender
	Started,        // TakeStartInfo() is ready
	RosterChanged,  // a player joined (text: nick) or left (text empty) a running game; slot
	TrustPrompt,    // guest: decide on LobbyInfo::pendingFingerprint
	CertificateFallback, // host: the custom certificate failed, a generated one is used
	Ended           // the session ended; text has the reason
};

struct Event {
	Event() : type(EventType::LobbyChanged), slot(-1) {}
	EventType type;
	int slot;
	std::string text;
};

// Per-frame interface used by the FrameController (rollback.h). Session implements it.
class FrameSource {
public:
	virtual ~FrameSource() {}
	// Local controller input for a frame (already including the input delay). Frames in order.
	virtual void SubmitInput(uint32_t frame, uint16_t pad) = 0;
	// The next confirmed frame in order, if one arrived.
	virtual bool TakeConfirmed(ConfirmedFrame& frame) = 0;
	// The session ended or failed and no confirmed frames are left.
	virtual bool Ended() const = 0;
	// Waits up to ms for a confirmed frame or the end of the session.
	virtual bool WaitConfirmed(unsigned ms) = 0;
	// Host: a late joiner needs the state at the start of `frame`. Answer with ProvideJoinState.
	virtual bool JoinStateWanted(uint32_t& frame) { (void)frame; return false; }
	virtual void ProvideJoinState(uint32_t frame, const Bytes& state, const Bytes& save) { (void)frame; (void)state; (void)save; }
};

class Session : public FrameSource {
public:
	Session();
	~Session();

	// Validates the setup and starts the network thread (host: listen; guest: connect).
	bool Begin(const Setup& setup);
	// Leaves the session and waits for the network thread. Safe to call repeatedly.
	void Close();

	Phase GetPhase() const;
	LobbyInfo GetLobby() const;
	std::string Error() const;
	bool PollEvent(Event& event);

	// Lobby.
	void SetInputDelay(int delay);       // -1 Auto, 0..kMaxDelay
	void SetSeparateDelay(bool enabled); // host
	bool CanStart() const;               // host
	bool StartGame(const StartData& data); // host
	void ConfirmFingerprint(bool trusted); // guest, after EventType::TrustPrompt

	// Lobby and game. Spectators cannot chat.
	void SendChat(const std::string& text);

	// Game.
	bool TakeStartInfo(StartInfo& info);
	bool IsHost() const;
	bool Spectating() const;
	bool StatesAllowed() const;
	// Host: load this state on every peer at the next confirmed frame. Requires StatesAllowed().
	bool RequestStateLoad(const Bytes& state);

	// FrameSource
	void SubmitInput(uint32_t frame, uint16_t pad);
	bool TakeConfirmed(ConfirmedFrame& frame);
	bool Ended() const;
	bool WaitConfirmed(unsigned ms);
	bool JoinStateWanted(uint32_t& frame);
	void ProvideJoinState(uint32_t frame, const Bytes& state, const Bytes& save);

	struct Impl;
private:
	std::unique_ptr<Impl> impl_;
	Session(const Session&);
	Session& operator=(const Session&);
};

// A waiting game from a ZBattle II directory.
struct ListedGame {
	ListedGame() : players(0), maxPlayers(0), encryption(Encryption::None), forced(false), transport(Transport::Tcp) {}
	std::string address;     // "a.b.c.d:port" as seen by the directory
	int players;             // 0 when the directory does not report it
	int maxPlayers;
	std::string title, nick;
	Encryption encryption;   // the host's level (TLS listings only)
	bool forced;
	std::string fingerprint; // host certificate SHA-256 (TLS listings only); use as Setup::expectedFingerprint
	Transport transport;
	std::string version;     // the host's Snes9x++ version, e.g. "0.3"
};

// Lists waiting Snes9x++ games (ZBattle II with Snes9x++ support). directory: "host" or "host:port"
// (default 7846, or 7847 with tls). Plain lists contain unencrypted games only.
// TLS verifies the directory certificate against the system roots (plus trustPem when given).
// Blocks for up to a few seconds.
bool ListGames(const std::string& directory, bool tls, std::vector<ListedGame>& games, std::string& error,
               const std::string& trustPem = std::string());

// SHA-256 of the loaded cartridge image without a copier header.
void RomIdentity(const uint8_t* data, size_t size, uint8_t sha[32]);

// True when this build supports TLS/DTLS (wolfSSL).
bool EncryptionAvailable();

// Frames of input delay for a round-trip time, as VirtuaNES-K's Auto delay.
int AutomaticDelay(int pingMs, bool pal);

// ZBattle II join links: "snes9xpp://host:port", optionally followed by "/" and "?transport=udp"
// (or "?transport=tcp"). host is a DNS name, an IPv4 address or a bracketed IPv6 address, and
// the port is 1024 to 65535. IsJoinLink checks the scheme only (any case). ParseJoinLink returns
// the "host:port" address and the transport, or false with a message for the user.
bool IsJoinLink(const char* text);
bool ParseJoinLink(const std::string& link, std::string& address, Transport& transport, std::string& error);

} // namespace net
} // namespace snes9xpp

#endif
