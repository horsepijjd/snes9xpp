// Snes9x++ native netplay: sessions (lobby, admission, encryption, transfers, frame exchange).
// Copyright (C) 2026 the FCEUXK authors. GPL-2.0-or-later (see COPYING); GPL-3.0-or-later when
// linked with wolfSSL. Ported from VirtuaNES-K's KNet.cpp (RunHost, RunClient, ReadAdmission,
// AcceptPeer, ConnectLobby, SetPeerTransport, Exchange, PollFrame) by the same author.
//
// One network thread per session runs an event loop over non-blocking links. The host is the
// authority: it collects every player's input for a frame, confirms the frame and sends it to all
// players and spectators. See README.md for the wire protocol.

#include "net.h"
#include "directory.h"
#include "protocol.h"
#include "tls.h"
#include "udp.h"

#include <stdio.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace snes9xpp {
namespace net {

using namespace proto;

namespace {
const uint32_t kNoFrame = 0xffffffffu;
const uint64_t kSetupTimeout = 15000;
const uint64_t kRomChoiceTimeout = 120000;
const uint64_t kLiveTimeout = 20000;
const uint64_t kJoinTimeout = 15000;
const uint64_t kPingInterval = 1000;
const size_t kSpectatorBacklog = 2 * static_cast<size_t>(kStateLimit) + (1u << 20);
const size_t kMaxIncoming = 16;
const size_t kChatPerFrame = 4;
const size_t kPendingChat = 64;
const size_t kMaxEvents = 256;

bool SameToken(const uint8_t* a, const uint8_t* b) {
	uint8_t difference = 0;
	for (int i = 0; i < kTokenSize; ++i) difference |= static_cast<uint8_t>(a[i] ^ b[i]);
	return difference == 0;
}

Bytes One(uint8_t value) { return Bytes(1, value); }

Bytes ShortText(const std::string& text) {
	Bytes body;
	util::PutShortString(body, text);
	return body;
}

const char* RejectText(int code) {
	switch (code) {
	case kRejectNoRom: return "No matching ROM. Open the same ROM, or enable Allow ROM transfer on every side.";
	case kRejectNeedState: return "The host requires state transfer. Enable Allow state transfer to join.";
	case kRejectVersion: return "Use the same Snes9x++ version as the host.";
	case kRejectFull: return "The host's game is full.";
	case kRejectNoSpectators: return "The host does not allow spectators.";
	case kRejectStarted: return "The game has already started and the host does not allow late joining.";
	case kRejectEncryption: return "The forced encryption level conflicts with the host, another guest, or the running game.";
	case kRejectRomPeer: return "Another player needs a ROM transfer, which requires every side to enable Allow ROM transfer.";
	default: return "The host refused the connection.";
	}
}

std::string SlotLabel(bool spectator, int index) {
	char text[32];
	snprintf(text, sizeof(text), spectator ? "Spectator %d" : "Player %d", index + 1);
	return text;
}

// One connection: an optional private UDP endpoint (guests) and the link on top of it.
struct Conn {
	std::unique_ptr<UdpEndpoint> endpoint;
	std::unique_ptr<Link> link;
	void Pump(uint64_t now) {
		if (endpoint) endpoint->Pump(now);
		if (link) link->Pump(now);
	}
	void Flush(uint64_t now) {
		if (link) link->Pump(now);
		if (endpoint) endpoint->Pump(now);
	}
	void Poll(sock::PollSet& poll) {
		if (endpoint) endpoint->AddToPoll(poll);
		if (link) link->AddToPoll(poll);
	}
	void Reset() {
		link.reset();
		endpoint.reset();
	}
	bool Open() const { return link.get() != NULL; }
	bool Broken() const { return link && link->Broken() && !link->Available(); }
	size_t Pending() const { return link ? link->PendingOutput() : 0; }
};

struct ChatEntry {
	int slot;
	std::string nick, text;
};

// A connection the host is admitting or serving.
struct Peer {
	enum Stage { Sniff, Handshake, Policy, Hello, RomChoice, Lobby, Pairing, Joining, Running, Closing };
	Peer() : stage(Sniff), since(0), lastHeard(0), closeAt(0), tls(false), forced(-1), spectator(false), slot(-1),
		allowRom(false), allowState(false), needsRom(false), delayChoice(-1), pingMs(-1), pingToken(0), pingSent(0),
		gameAttached(false), paired(false), joinFrame(0), firstInput(0), late(false) {
		memset(token, 0, sizeof(token));
		memset(sha, 0, sizeof(sha));
	}
	Conn control, game, retired;
	Stage stage;
	uint64_t since, lastHeard, closeAt;
	bool tls;
	int forced;
	bool spectator;
	int slot;
	std::string nick;
	bool allowRom, allowState, needsRom;
	int delayChoice, pingMs;
	uint32_t pingToken;
	uint64_t pingSent;
	uint8_t token[kTokenSize];
	bool gameAttached, paired;
	uint32_t joinFrame, firstInput;
	std::map<uint32_t, uint16_t> inputs;
	bool late;
	uint8_t sha[32];
	bool Admitted() const { return stage >= Lobby && stage <= Running; }
	bool Player() const { return Admitted() && !spectator; }
	// Sends gameplay messages on the plaintext game link in Data mode.
	Link& GameLink() { return game.Open() ? *game.link : *control.link; }
};

struct HeldFrame {
	uint32_t frame;
	uint16_t pads[kMaxPlayers];
	uint8_t mask;
	bool extras;
};

struct Extras {
	std::vector<ChatLine> chat;
	Bytes state;
};
} // namespace

struct Session::Impl {
	Impl() : cancel(false), phase(Phase::Idle), finished(false), startReady(false), delayChoice(-1), separateDelay(false),
		startRequest(false), stateLoadPending(false), trust(0), joinFrame(kNoFrame), joinProvided(false),
		statesAllowed(false), spectating(false), isHost(false), tcpListener(kNoSocket), port(0), lockedMode(Encryption::None),
		modeLocked(false), starting(false), stateTransfer(false), ports(0), nextConfirm(0), hostFirstInput(0),
		lobbyDirty(true), lastLobbySent(0), lastPing(0), pingCounter(1), joinRequested(0), stage(0), purpose(0),
		hostMode(Encryption::None), transportReady(false), pairWanted(false), pairReplied(false), pairReady(false),
		pairMode(0), selfSlot(-1), offered(false), sentNoRom(false), startHeader(false), guestNext(0),
		lastHeard(0), stageSince(0) {
		memset(delays, 0, sizeof(delays));
		memset(pairToken, 0, sizeof(pairToken));
		memset(offeredSha, 0, sizeof(offeredSha));
	}

	// ---- configuration and threading ----
	~Impl() {
		listing.Stop();
		sock::Close(tcpListener);
	}
	Setup setup;
	std::atomic<bool> cancel;
	sock::WakeSignal wake;
	std::thread worker;

	// ---- shared with the API (lock) ----
	mutable std::mutex lock;
	std::condition_variable frameReady;
	Phase phase;
	bool finished;
	std::string error;
	LobbyInfo lobby;
	std::deque<Event> events;
	std::deque<ConfirmedFrame> confirmed;
	bool startReady;
	StartInfo start;
	int delayChoice;
	bool separateDelay;
	bool startRequest;
	StartData startData;
	std::vector<std::string> chatOut;
	std::deque<std::pair<uint32_t, uint16_t> > inputsOut;
	Bytes stateLoad;
	bool stateLoadPending;
	int trust; // 0 none, 1 asked, 2 trusted, 3 declined
	uint32_t joinFrame;
	bool joinProvided;
	Bytes joinState, joinSave;
	bool statesAllowed, spectating;
	bool isHost;

	// ---- host (network thread) ----
	TlsIdentity identity;
	bool customFailed = false;
	SocketHandle tcpListener;
	std::unique_ptr<UdpEndpoint> udpHost;
	uint16_t port;
	std::vector<std::unique_ptr<Peer> > peers;
	dir::Listing listing;
	Encryption lockedMode;
	bool modeLocked, starting, stateTransfer;
	int ports;
	uint8_t delays[kMaxPlayers];
	std::string names[kMaxPlayers];
	StartData hostStart;
	uint32_t nextConfirm, hostFirstInput;
	std::map<uint32_t, uint16_t> hostInputs;
	std::deque<ChatEntry> pendingChat;
	std::atomic<bool> lobbyDirty;
	Bytes pendingStateLoad;
	bool stateLoadQueued = false;
	uint64_t lastLobbySent, lastPing;
	uint32_t pingCounter;
	uint64_t joinRequested; // when the host asked its emulator for a join state, 0 when idle

	// ---- guest (network thread) ----
	enum { GPreamble = 1, GTls, GTrust, GPolicy, GJoin, GRunning };
	int stage, purpose;
	Conn hostCtl, hostGame;
	sock::Address hostAddress;
	std::string hostName, trustedFingerprint;
	Encryption hostMode;
	bool transportReady, pairWanted, pairReplied, pairReady;
	uint8_t pairMode, pairToken[kTokenSize];
	int selfSlot;
	bool offered, sentNoRom;
	uint8_t offeredSha[32];
	std::string localRomPath;
	bool startHeader;
	StartInfo pending;
	uint32_t guestNext;
	std::map<uint32_t, Extras> extras;
	std::deque<HeldFrame> held;
	uint64_t lastHeard, stageSince;
	int sentDelay = -2;
	LobbyInfo guestLobby;

	// ---- shared helpers ----
	void PostEvent(EventType type, int slot, const std::string& text) {
		std::lock_guard<std::mutex> guard(lock);
		if (events.size() >= kMaxEvents) events.pop_front();
		Event event;
		event.type = type;
		event.slot = slot;
		event.text = text;
		events.push_back(event);
	}
	void SetPhase(Phase value) {
		std::lock_guard<std::mutex> guard(lock);
		phase = value;
		lobby.phase = value;
	}
	// Ends the session with a reason (first reason wins).
	void Finish(const std::string& reason, bool failed) {
		{
			std::lock_guard<std::mutex> guard(lock);
			if (phase == Phase::Ended) return;
			if (failed || error.empty()) error = reason;
			phase = Phase::Ended;
			lobby.phase = Phase::Ended;
			lobby.error = error;
		}
		frameReady.notify_all();
		PostEvent(EventType::Ended, -1, reason);
		cancel = true;
	}
	bool Ending() const { return cancel.load(); }
	void PushConfirmed(ConfirmedFrame& frame) {
		{
			std::lock_guard<std::mutex> guard(lock);
			confirmed.push_back(ConfirmedFrame());
			confirmed.back().frame = frame.frame;
			memcpy(confirmed.back().pads, frame.pads, sizeof(frame.pads));
			confirmed.back().activeMask = frame.activeMask;
			confirmed.back().chat.swap(frame.chat);
			confirmed.back().state.swap(frame.state);
		}
		frameReady.notify_all();
	}
	TlsOptions Options(const sock::Address& remote) const {
		TlsOptions options;
		options.policy = &setup.encryption;
		options.datagram = setup.transport == Transport::Udp;
		options.peerAddress = remote;
		return options;
	}

	void Run();

	// ---- host ----
	bool HostOpen();
	void HostLoop();
	void HostShutdown();
	void AcceptIncoming(uint64_t now);
	void ServicePeer(Peer& peer, uint64_t now);
	void Sniff(Peer& peer, uint64_t now);
	bool ResolveMode(const Peer* candidate, Encryption& mode, bool* forcedByPeer) const;
	bool PlainAcceptable() const;
	void HandleHello(Peer& peer, const Bytes& body, uint64_t now);
	void Admit(Peer& peer, uint64_t now);
	void HostMessage(Peer& peer, const Packet& packet, uint64_t now);
	void Reject(Peer& peer, int code, uint64_t now);
	void Drop(Peer& peer, const std::string& reason, uint64_t now);
	void ClosePeer(Peer& peer, uint64_t now);
	void CompactSlots();
	int PlayerCount() const;
	int SpectatorCount() const;
	Peer* PlayerAt(int slot);
	bool CanStartNow() const;
	void BeginStart(uint64_t now);
	void SendTransport(Peer& peer);
	void FinishPairing(Peer& peer, uint64_t now);
	void CompleteStart(uint64_t now);
	bool SendStart(Peer& peer, uint32_t frame, uint8_t mask, const Bytes& save, const Bytes& state);
	void ServeJoins(uint64_t now);
	void TakeHostCommands(uint64_t now);
	void Confirm();
	void Broadcast(uint8_t type, const Bytes& body, bool runningOnly);
	void SendLobby(Peer& peer);
	void HostPings(uint64_t now);
	void PublishHost();
	uint8_t RunningMask() const;

	// ---- guest ----
	bool GuestOpen();
	void GuestLoop();
	bool Dial(Conn& conn, int purpose, const uint8_t* token);
	void GuestStep(uint64_t now);
	void GuestPreamble(uint64_t now);
	void GuestTls(uint64_t now);
	void GuestMessage(const Packet& packet, bool fromGame, uint64_t now);
	void GuestSendHello();
	void GuestPairing(uint64_t now);
	void GuestStart(const Bytes& body);
	void GuestBlob(const Bytes& body);
	void GuestStartDone();
	void GuestFrame(const Bytes& body);
	void GuestExtras(const Bytes& body);
	void DeliverHeld();
	void GuestCommands();
	void PublishGuest();
	void Fail(const std::string& reason) { Finish(reason, true); }
};

// ======================================================================== host

int Session::Impl::PlayerCount() const {
	int count = 1;
	for (size_t i = 0; i < peers.size(); ++i) if (peers[i]->Player()) ++count;
	return count;
}

int Session::Impl::SpectatorCount() const {
	int count = 0;
	for (size_t i = 0; i < peers.size(); ++i) if (peers[i]->Admitted() && peers[i]->spectator) ++count;
	return count;
}

Peer* Session::Impl::PlayerAt(int slot) {
	for (size_t i = 0; i < peers.size(); ++i)
		if (peers[i]->Player() && peers[i]->slot == slot) return peers[i].get();
	return NULL;
}

uint8_t Session::Impl::RunningMask() const {
	uint8_t mask = 1;
	for (size_t i = 0; i < peers.size(); ++i)
		if (peers[i]->stage == Peer::Running && !peers[i]->spectator && peers[i]->slot > 0)
			mask = static_cast<uint8_t>(mask | (1 << peers[i]->slot));
	return mask;
}

bool Session::Impl::CanStartNow() const {
	if (phase != Phase::Lobby || starting) return false;
	for (size_t i = 0; i < peers.size(); ++i)
		if (peers[i]->stage == Peer::Pairing) return false;
	return PlayerCount() >= 2 || SpectatorCount() > 0;
}

// Port of VirtuaNES-K's ResolveLobbyMode: a forced level applies to everyone; conflicting forces
// fail; a plaintext peer can only stay while the level is None.
bool Session::Impl::ResolveMode(const Peer* candidate, Encryption& mode, bool* forcedByPeer) const {
	int forced = setup.encryption.force ? static_cast<int>(setup.encryption.level) : -1;
	const bool hostForced = forced >= 0;
	bool plain = false;
	for (size_t i = 0; i <= peers.size(); ++i) {
		const Peer* peer = i < peers.size() ? peers[i].get() : candidate;
		if (!peer || (i < peers.size() && peer == candidate)) continue;
		if (i < peers.size() && !(peer->stage >= Peer::Hello && peer->stage <= Peer::Running)) continue;
		if (peer->forced >= 0) {
			if (forced >= 0 && forced != peer->forced) return false;
			forced = peer->forced;
		}
		plain = plain || !peer->tls;
	}
	if (forcedByPeer) *forcedByPeer = forced >= 0 && !hostForced;
	mode = forced < 0 ? setup.encryption.level : static_cast<Encryption>(forced);
	return !plain || mode == Encryption::None;
}

bool Session::Impl::PlainAcceptable() const {
	if (modeLocked) return lockedMode == Encryption::None;
	if (setup.encryption.level != Encryption::None) return false;
	Peer plain;
	plain.tls = false;
	Encryption mode;
	return ResolveMode(&plain, mode, NULL);
}

bool Session::Impl::HostOpen() {
	isHost = true;
	std::string message;
	if (EncryptionAvailable()) {
		bool loaded = false;
		if (!setup.encryption.certificateFile.empty()) {
			const std::string keyFile = setup.encryption.privateKeyFile.empty() ? setup.encryption.certificateFile : setup.encryption.privateKeyFile;
			loaded = identity.LoadPem(setup.encryption.certificateFile, keyFile, message);
			if (!loaded) {
				if (!setup.encryption.fallbackToGeneratedCertificate) {
					Fail(message);
					return false;
				}
				customFailed = true;
				PostEvent(EventType::CertificateFallback, -1, message + " A generated certificate is used instead.");
			}
		}
		if (!loaded && !identity.Generate(message)) {
			Fail(message);
			return false;
		}
	}
	if (setup.transport == Transport::Udp) {
		udpHost.reset(new UdpEndpoint);
		if (!udpHost->Listen(setup.port, setup.loopbackOnly, message)) {
			Fail(message);
			return false;
		}
		port = udpHost->LocalPort();
	} else {
		tcpListener = sock::ListenTcp(setup.port, setup.loopbackOnly, message);
		if (tcpListener == kNoSocket) {
			Fail(message);
			return false;
		}
		sock::Address local;
		port = sock::LocalAddress(tcpListener, local) ? local.port : setup.port;
	}
	names[0] = setup.nick;
	{
		std::lock_guard<std::mutex> guard(lock);
		delayChoice = setup.inputDelay;
		separateDelay = setup.separateDelay;
	}
	if (!setup.directory.empty()) {
		dir::Listing::Params params;
		params.directory = setup.directory;
		params.tls = setup.directoryTls;
		params.trustPem = setup.directoryTrustPem;
		params.port = port;
		params.maxPlayers = setup.maxPlayers;
		params.title = setup.title;
		params.nick = setup.nick;
		params.level = setup.encryption.level;
		params.force = setup.encryption.force;
		params.fingerprint = identity.fingerprint;
		params.udp = setup.transport == Transport::Udp;
		params.udpEndpoint = udpHost.get();
		listing.Start(params, [this] { lobbyDirty = true; wake.Signal(); });
	}
	SetPhase(Phase::Lobby);
	return true;
}

void Session::Impl::AcceptIncoming(uint64_t now) {
	size_t incoming = 0;
	for (size_t i = 0; i < peers.size(); ++i) if (!peers[i]->Admitted()) ++incoming;
	for (int i = 0; i < 8; ++i) {
		std::unique_ptr<Link> link;
		if (udpHost) link = udpHost->Accept();
		else if (tcpListener != kNoSocket) {
			sock::Address remote;
			const SocketHandle socket = sock::Accept(tcpListener, &remote);
			if (socket != kNoSocket) link.reset(new TcpLink(socket, remote, false));
		}
		if (!link) break;
		if (incoming >= kMaxIncoming || peers.size() >= kMaxIncoming + kMaxPlayers + kMaxSpectators) continue;
		std::unique_ptr<Peer> peer(new Peer);
		peer->control.link = std::move(link);
		peer->since = peer->lastHeard = now;
		peers.push_back(std::move(peer));
		++incoming;
	}
}

void Session::Impl::ClosePeer(Peer& peer, uint64_t now) {
	if (peer.stage == Peer::Closing) return;
	const bool wasPlayer = peer.Player();
	const bool wasRunning = peer.stage == Peer::Running || peer.stage == Peer::Joining;
	peer.stage = Peer::Closing;
	peer.closeAt = now + 2000;
	lobbyDirty = true;
	if (wasPlayer && phase == Phase::Lobby) CompactSlots();
	if (wasPlayer && wasRunning && phase == Phase::Running && peer.slot > 0) {
		names[peer.slot].clear();
		Bytes roster;
		util::Put8(roster, static_cast<uint8_t>(peer.slot));
		util::PutShortString(roster, std::string());
		Broadcast(kRoster, roster, true);
		PostEvent(EventType::RosterChanged, peer.slot, std::string());
	}
}

void Session::Impl::Reject(Peer& peer, int code, uint64_t now) {
	Bytes body;
	util::Put8(body, static_cast<uint8_t>(code));
	util::PutShortString(body, RejectText(code));
	if (peer.control.Open()) Send(*peer.control.link, kReject, body);
	ClosePeer(peer, now);
}

// A connected peer left or failed.
void Session::Impl::Drop(Peer& peer, const std::string& reason, uint64_t now) {
	if (peer.stage == Peer::Closing) return;
	const bool running = phase == Phase::Running && (peer.stage == Peer::Running || peer.stage == Peer::Joining);
	if (running && peer.Player() && peer.stage == Peer::Running && !setup.allowLateJoin) {
		// Without late join the game cannot continue with a missing player (VirtuaNES-K DropPlayer).
		const std::string text = (peer.nick.empty() ? SlotLabel(false, peer.slot) : peer.nick) + " left the game" +
			(reason.empty() ? std::string(".") : " (" + reason + ")");
		ClosePeer(peer, now);
		Finish(text, false);
		return;
	}
	ClosePeer(peer, now);
	(void)reason;
}

void Session::Impl::CompactSlots() {
	// Lobby players keep consecutive slots, as in VirtuaNES-K.
	int next = 1;
	for (size_t i = 0; i < peers.size(); ++i) {
		Peer& peer = *peers[i];
		if (!peer.Player()) continue;
		if (peer.slot != next) {
			peer.slot = next;
			names[next] = peer.nick;
		}
		++next;
	}
	for (int slot = next; slot < kMaxPlayers; ++slot) names[slot].clear();
	lobbyDirty = true;
}

void Session::Impl::Sniff(Peer& peer, uint64_t now) {
	Link& link = *peer.control.link;
	uint8_t bytes[kPreambleSize + kTokenSize];
	const size_t have = link.Peek(bytes, sizeof(bytes));
	if (have >= dir::kTcpProbeSize && !memcmp(bytes, dir::kProbeWord, 8) && bytes[8] == '\n') {
		const std::string proof = listing.TcpProof();
		// ZBattle II connects for the port check right after it sent VERIFY, so the probe can
		// arrive before the listing thread has read VERIFY (over TLS it often does). Wait for
		// the proof while the listing is being published.
		if (proof.empty() && listing.Running() && listing.Status() == "Listing..." && util::Elapsed(now, peer.since) < 5000) return;
		link.Read(bytes, dir::kTcpProbeSize);
		if (!proof.empty()) link.Write(proof.data(), proof.size());
		ClosePeer(peer, now);
		return;
	}
	if (have >= 5 && bytes[0] == 1 && memcmp(bytes, kMagic, 5)) {
		// A VirtuaNES-K Hello: answer with its "different version" Welcome so the user sees why.
		static const uint8_t welcome[6] = { 2, 1, 0, 0, 0, 3 };
		link.Write(welcome, sizeof(welcome));
		ClosePeer(peer, now);
		return;
	}
	if (have >= 1 && have < 8 && memcmp(bytes, kMagic, have) && memcmp(bytes, dir::kProbeWord, have)) {
		ClosePeer(peer, now);
		return;
	}
	if (have < kPreambleSize) {
		if (util::Elapsed(now, peer.since) > 8000) ClosePeer(peer, now);
		return;
	}
	if (memcmp(bytes, kMagic, 8)) {
		ClosePeer(peer, now);
		return;
	}
	uint8_t reply[kPreambleSize];
	if (bytes[8] != kVersion) {
		link.Read(bytes, kPreambleSize);
		Preamble(reply, kStatusVersion);
		link.Write(reply, sizeof(reply));
		ClosePeer(peer, now);
		return;
	}
	const uint8_t want = bytes[9];
	if (want == kPurposeGame) {
		if (have < kPreambleSize + kTokenSize) {
			if (util::Elapsed(now, peer.since) > 8000) ClosePeer(peer, now);
			return;
		}
		link.Read(bytes, kPreambleSize + kTokenSize);
		for (size_t i = 0; i < peers.size(); ++i) {
			Peer& target = *peers[i];
			if (target.stage != Peer::Pairing || target.gameAttached || !SameToken(target.token, bytes + kPreambleSize)) continue;
			Preamble(reply, kStatusOk);
			link.Write(reply, sizeof(reply));
			target.game.link = std::move(peer.control.link);
			target.gameAttached = true;
			peer.stage = Peer::Closing;
			peer.closeAt = now;
			FinishPairing(target, now);
			return;
		}
		Preamble(reply, kStatusUnknownToken);
		link.Write(reply, sizeof(reply));
		ClosePeer(peer, now);
		return;
	}
	link.Read(bytes, kPreambleSize);
	if (want == kPurposeTls && !identity.Empty()) {
		Preamble(reply, kStatusOk);
		link.Write(reply, sizeof(reply));
		std::string message;
		const sock::Address remote = link.RemoteAddress();
		std::unique_ptr<TlsLink> secure = TlsServer(std::move(peer.control.link), identity, Options(remote), message);
		if (!secure) {
			ClosePeer(peer, now);
			return;
		}
		peer.control.link.reset(secure.release());
		peer.tls = true;
		peer.stage = Peer::Handshake;
		peer.since = now;
		return;
	}
	if ((want == kPurposeTls || want == kPurposePlain) && PlainAcceptable()) {
		Preamble(reply, static_cast<uint8_t>(want == kPurposeTls ? kStatusNoTls : kStatusOk));
		link.Write(reply, sizeof(reply));
		peer.tls = false;
		peer.stage = Peer::Hello;
		peer.since = now;
		return;
	}
	Preamble(reply, kStatusPlainRefused);
	link.Write(reply, sizeof(reply));
	ClosePeer(peer, now);
}

void Session::Impl::HandleHello(Peer& peer, const Bytes& body, uint64_t now) {
	util::Reader in(body);
	const uint16_t version = in.Get16();
	const uint8_t flags = in.Get8();
	in.GetBytes(peer.sha, sizeof(peer.sha));
	const std::string nick = in.GetShortString(255);
	const int8_t delay = static_cast<int8_t>(in.Get8());
	if (!in.AtEnd()) { Reject(peer, kRejectProtocol, now); return; }
	if (version != kVersion) { Reject(peer, kRejectVersion, now); return; }
	peer.allowRom = (flags & kHelloRom) != 0;
	peer.allowState = (flags & kHelloState) != 0;
	peer.delayChoice = delay >= 0 && delay <= kMaxDelay ? delay : -1;
	peer.nick = util::CleanText(nick, kNickLimit);
	const bool running = phase == Phase::Running || starting;
	if (running && (!setup.allowLateJoin || starting)) { Reject(peer, kRejectStarted, now); return; }
	const bool full = PlayerCount() >= (running ? ports : setup.maxPlayers);
	peer.spectator = (flags & kHelloSpectate) != 0 || (full && setup.allowSpectators);
	if (peer.spectator && !setup.allowSpectators) { Reject(peer, kRejectNoSpectators, now); return; }
	if (peer.spectator && SpectatorCount() >= kMaxSpectators) { Reject(peer, kRejectFull, now); return; }
	if (!peer.spectator && full) { Reject(peer, kRejectFull, now); return; }
	if ((running || setup.startFromState) && !peer.allowState) { Reject(peer, kRejectNeedState, now); return; }
	// ROM transfer only happens when every side enabled it; see README.md.
	if (!peer.allowRom) {
		for (size_t i = 0; i < peers.size(); ++i)
			if (peers[i]->Admitted() && peers[i]->needsRom) { Reject(peer, kRejectRomPeer, now); return; }
	}
	if (memcmp(peer.sha, setup.romSha, sizeof(peer.sha))) {
		Send(*peer.control.link, kRomOffer, Bytes(setup.romSha, setup.romSha + sizeof(setup.romSha)));
		peer.stage = Peer::RomChoice;
		peer.since = now;
		return;
	}
	Admit(peer, now);
}

void Session::Impl::Admit(Peer& peer, uint64_t now) {
	if (peer.needsRom) {
		bool everyone = setup.allowRomTransfer && peer.allowRom;
		for (size_t i = 0; i < peers.size(); ++i)
			if (peers[i]->Admitted() && !peers[i]->allowRom) everyone = false;
		if (!everyone) { Reject(peer, kRejectNoRom, now); return; }
	}
	if (starting) { Reject(peer, kRejectStarted, now); return; }
	if (peer.nick.empty()) peer.nick = "Player";
	const bool running = phase == Phase::Running;
	if (peer.spectator) peer.slot = kSpectatorSlot;
	else if (running) {
		peer.slot = -1;
		for (int slot = 1; slot < ports && peer.slot < 0; ++slot) {
			bool used = false;
			for (size_t i = 0; i < peers.size(); ++i)
				if (peers[i].get() != &peer && peers[i]->Player() && peers[i]->slot == slot) used = true;
			if (!used) peer.slot = slot;
		}
		if (peer.slot < 0) {
			if (!setup.allowSpectators) { Reject(peer, kRejectFull, now); return; }
			peer.spectator = true;
			peer.slot = kSpectatorSlot;
		}
	} else peer.slot = PlayerCount();
	peer.stage = Peer::Lobby;
	peer.since = peer.lastHeard = now;
	peer.late = running;
	if (!peer.spectator && !running) names[peer.slot] = peer.nick;
	Send(*peer.control.link, kAdmitted, One(static_cast<uint8_t>(peer.slot)));
	lobbyDirty = true;
	SendLobby(peer);
	if (running) SendTransport(peer);
}

void Session::Impl::SendTransport(Peer& peer) {
	peer.stage = Peer::Pairing;
	peer.since = util::NowMs();
	peer.gameAttached = false;
	peer.paired = false;
	const Encryption mode = lockedMode;
	if (!peer.tls) {
		peer.paired = true;
		FinishPairing(peer, peer.since);
		return;
	}
	Bytes body = One(static_cast<uint8_t>(mode));
	if (mode != Encryption::All) {
		if (!util::RandomBytes(peer.token, sizeof(peer.token))) {
			Drop(peer, "no random numbers", peer.since);
			return;
		}
		util::PutBytes(body, peer.token, sizeof(peer.token));
	}
	Send(*peer.control.link, kTransport, body);
	if (mode == Encryption::All) {
		peer.paired = true;
		FinishPairing(peer, peer.since);
	}
}

// The guest's transport for the locked level is in place.
void Session::Impl::FinishPairing(Peer& peer, uint64_t now) {
	if (!peer.paired) {
		if (!peer.gameAttached) return;
		Send(*peer.control.link, kTransportReady, One(static_cast<uint8_t>(lockedMode)));
		if (lockedMode == Encryption::None) {
			// Port of UsePlainTransport: the plaintext connection replaces the TLS lobby.
			peer.retired.link = std::move(peer.control.link);
			peer.control.link = std::move(peer.game.link);
		}
		peer.paired = true;
	}
	lobbyDirty = true;
	if (phase != Phase::Running) {
		peer.stage = Peer::Lobby;
		return;
	}
	{
		peer.stage = Peer::Joining;
		peer.since = now;
		std::lock_guard<std::mutex> guard(lock);
		if (joinFrame == kNoFrame) {
			joinFrame = nextConfirm;
			joinProvided = false;
			joinRequested = now;
		}
	}
}

void Session::Impl::SendLobby(Peer& peer) {
	if (!peer.control.Open()) return;
	bool forcedByPeer = false;
	Encryption mode = lockedMode;
	if (!modeLocked && !ResolveMode(NULL, mode, &forcedByPeer)) mode = setup.encryption.level;
	bool separate;
	int hostDelay;
	{
		std::lock_guard<std::mutex> guard(lock);
		separate = separateDelay;
		hostDelay = delayChoice;
	}
	Bytes body;
	util::Put8(body, static_cast<uint8_t>(peer.slot));
	util::Put8(body, static_cast<uint8_t>(setup.maxPlayers));
	uint8_t flags = 0;
	if (separate) flags |= kLobbySeparate;
	if (starting) flags |= kLobbyStarting;
	if (setup.rollback) flags |= kLobbyRollback;
	if (modeLocked) flags |= kLobbyEncryptionReady;
	if (forcedByPeer) flags |= kLobbyForced;
	if (setup.allowLateJoin) flags |= kLobbyLateJoin;
	if (setup.allowSpectators) flags |= kLobbySpectators;
	util::Put8(body, flags);
	util::Put8(body, static_cast<uint8_t>(mode));
	util::Put8(body, static_cast<uint8_t>(PlayerCount()));
	util::Put8(body, static_cast<uint8_t>(SpectatorCount()));
	for (int slot = 0; slot < kMaxPlayers; ++slot) {
		const Peer* player = slot ? PlayerAt(slot) : NULL;
		const bool present = slot == 0 || player != NULL;
		util::Put8(body, present ? 1 : 0);
		util::PutShortString(body, slot == 0 ? setup.nick : player ? player->nick : std::string());
		const int ping = slot == 0 ? 0 : player ? player->pingMs : -1;
		util::Put16(body, static_cast<uint16_t>(ping < 0 ? 0xffff : ping > 0xfffe ? 0xfffe : ping));
		util::Put8(body, static_cast<uint8_t>(static_cast<int8_t>(slot == 0 ? hostDelay : player ? player->delayChoice : -1)));
		util::Put8(body, modeLocked ? delays[slot] : 0);
		util::Put8(body, player && player->needsRom ? 1 : 0);
	}
	Send(*peer.control.link, kLobby, body);
}

void Session::Impl::Broadcast(uint8_t type, const Bytes& body, bool runningOnly) {
	for (size_t i = 0; i < peers.size(); ++i) {
		Peer& peer = *peers[i];
		if (!peer.control.Open() || peer.stage == Peer::Closing) continue;
		if (runningOnly ? peer.stage != Peer::Running : !peer.Admitted()) continue;
		Send(*peer.control.link, type, body);
	}
}

void Session::Impl::HostMessage(Peer& peer, const Packet& packet, uint64_t now) {
	util::Reader in(packet.body);
	peer.lastHeard = now;
	switch (packet.type) {
	case kPolicy: {
		if (peer.stage != Peer::Policy) break;
		const uint8_t level = in.Get8();
		if (!in.AtEnd() || (level != 255 && level > static_cast<uint8_t>(Encryption::All))) { Reject(peer, kRejectProtocol, now); return; }
		peer.forced = level == 255 ? -1 : level;
		Encryption mode = lockedMode;
		const bool accepted = modeLocked ? peer.forced < 0 || peer.forced == static_cast<int>(lockedMode) : ResolveMode(&peer, mode, NULL);
		if (!accepted) { Reject(peer, kRejectEncryption, now); return; }
		Send(*peer.control.link, kPolicyReply, One(static_cast<uint8_t>(mode)));
		peer.stage = Peer::Hello;
		peer.since = now;
		lobbyDirty = true;
		return;
	}
	case kHello:
		if (peer.stage != Peer::Hello) break;
		HandleHello(peer, packet.body, now);
		return;
	case kRomChoice: {
		if (peer.stage != Peer::RomChoice) break;
		const uint8_t have = in.Get8();
		if (!in.AtEnd() || have > 1) break;
		peer.needsRom = have == 0;
		Admit(peer, now);
		return;
	}
	case kPong: {
		const uint32_t token = in.Get32();
		if (!in.AtEnd()) break;
		if (token == peer.pingToken && peer.pingSent) {
			peer.pingMs = static_cast<int>(util::Elapsed(now, peer.pingSent));
			peer.pingSent = 0;
			lobbyDirty = true;
		}
		return;
	}
	case kDelay: {
		const int8_t delay = static_cast<int8_t>(in.Get8());
		if (!in.AtEnd()) break;
		if (!peer.Admitted()) return;
		peer.delayChoice = delay >= 0 && delay <= kMaxDelay ? delay : -1;
		lobbyDirty = true;
		return;
	}
	case kLobbyChat: {
		const std::string text = util::CleanText(in.GetShortString(255), kChatLimit);
		if (!in.AtEnd()) break;
		if (!peer.Admitted() || peer.spectator || text.empty() || phase != Phase::Lobby) return;
		Bytes body;
		util::Put8(body, static_cast<uint8_t>(peer.slot));
		util::PutShortString(body, peer.nick);
		util::PutShortString(body, text);
		Broadcast(kLobbyChat, body, false);
		PostEvent(EventType::LobbyChat, peer.slot, peer.nick + ": " + text);
		return;
	}
	case kChat: {
		const std::string text = util::CleanText(in.GetShortString(255), kChatLimit);
		if (!in.AtEnd()) break;
		if (!peer.Admitted() || peer.spectator || text.empty() || peer.stage != Peer::Running || pendingChat.size() >= kPendingChat) return;
		ChatEntry entry = { peer.slot, peer.nick, text };
		pendingChat.push_back(entry);
		return;
	}
	case kInput: {
		const uint32_t frame = in.Get32();
		const uint16_t pad = in.Get16();
		if (!in.AtEnd() || peer.stage != Peer::Running || peer.spectator) break;
		if (static_cast<int32_t>(frame - peer.firstInput) < 0 || static_cast<int32_t>(frame - nextConfirm) < 0) return;
		if (static_cast<int32_t>(frame - nextConfirm) > 600 || peer.inputs.size() > 600) break;
		peer.inputs[frame] = pad;
		return;
	}
	case kEnd:
		Drop(peer, util::CleanText(in.GetShortString(255), 120), now);
		return;
	default:
		break;
	}
	// Anything unexpected from a guest ends its connection.
	if (peer.Admitted()) Drop(peer, "protocol error", now);
	else Reject(peer, kRejectProtocol, now);
}

void Session::Impl::ServicePeer(Peer& peer, uint64_t now) {
	if (peer.stage == Peer::Closing) return;
	if (peer.stage == Peer::Sniff) {
		Sniff(peer, now);
		if (peer.stage == Peer::Sniff && peer.control.Broken()) ClosePeer(peer, now);
		return;
	}
	if (peer.stage == Peer::Handshake) {
		TlsLink& tls = static_cast<TlsLink&>(*peer.control.link);
		if (tls.Ready()) {
			peer.stage = Peer::Policy;
			peer.since = now;
		} else if (tls.Broken() || util::Elapsed(now, peer.since) > kSetupTimeout) {
			ClosePeer(peer, now);
			return;
		}
	}
	for (int round = 0; round < 2; ++round) {
		Conn& conn = round == 0 ? peer.control : peer.game;
		if (!conn.Open()) continue;
		for (int i = 0; i < 4096 && peer.stage != Peer::Closing; ++i) {
			Packet packet;
			const int status = Receive(*conn.link, packet);
			if (status == 0) break;
			if (status < 0) {
				if (peer.Admitted()) Drop(peer, "protocol error", now);
				else ClosePeer(peer, now);
				return;
			}
			if (round == 1 && packet.type != kInput) {
				Drop(peer, "protocol error", now);
				return;
			}
			HostMessage(peer, packet, now);
		}
		if (peer.stage == Peer::Closing) return;
		if (conn.Broken()) {
			Drop(peer, conn.link->Error(), now);
			return;
		}
	}
	const uint64_t limit = peer.stage == Peer::RomChoice ? kRomChoiceTimeout : kSetupTimeout;
	if (peer.stage < Peer::Lobby && util::Elapsed(now, peer.since) > limit) { ClosePeer(peer, now); return; }
	if (peer.stage == Peer::Pairing && util::Elapsed(now, peer.since) > kSetupTimeout) { Drop(peer, "the game connection did not open", now); return; }
	if (peer.Admitted() && util::Elapsed(now, peer.lastHeard) > kLiveTimeout) { Drop(peer, "timed out", now); return; }
	if (peer.stage == Peer::Running && peer.spectator && peer.control.Pending() + peer.game.Pending() > kSpectatorBacklog) {
		Drop(peer, "too slow", now);
		return;
	}
}

void Session::Impl::HostPings(uint64_t now) {
	if (util::Elapsed(now, lastPing) < kPingInterval) return;
	lastPing = now;
	for (size_t i = 0; i < peers.size(); ++i) {
		Peer& peer = *peers[i];
		if (!peer.Admitted() || !peer.control.Open()) continue;
		if (peer.pingSent && util::Elapsed(now, peer.pingSent) < 5000) continue;
		peer.pingToken = pingCounter++;
		peer.pingSent = now;
		Bytes body;
		util::Put32(body, peer.pingToken);
		Send(*peer.control.link, kPing, body);
	}
}

void Session::Impl::BeginStart(uint64_t now) {
	bool forcedByPeer = false;
	Encryption mode;
	if (!ResolveMode(NULL, mode, &forcedByPeer)) mode = setup.encryption.level;
	lockedMode = mode;
	modeLocked = true;
	starting = true;
	{
		std::lock_guard<std::mutex> guard(lock);
		hostStart = startData;
		startData = StartData();
		lobby.starting = true;
	}
	stateTransfer = setup.allowStateTransfer;
	for (size_t i = 0; i < peers.size(); ++i)
		if (peers[i]->Admitted() && !peers[i]->allowState) stateTransfer = false;
	for (size_t i = 0; i < peers.size(); ++i) {
		Peer& peer = *peers[i];
		if (!peer.Admitted()) continue;
		SendTransport(peer);
	}
	lobbyDirty = true;
	(void)now;
}

bool Session::Impl::SendStart(Peer& peer, uint32_t frame, uint8_t mask, const Bytes& save, const Bytes& state) {
	Bytes header;
	util::Put32(header, frame);
	util::Put8(header, static_cast<uint8_t>(peer.spectator ? kSpectatorSlot : peer.slot));
	util::Put8(header, static_cast<uint8_t>(ports));
	util::Put8(header, mask);
	util::PutBytes(header, delays, sizeof(delays));
	util::Put8(header, setup.rollback ? 1 : 0);
	util::Put8(header, static_cast<uint8_t>(setup.rollbackFrames));
	util::Put8(header, stateTransfer ? 1 : 0);
	util::Put8(header, static_cast<uint8_t>(lockedMode));
	util::Put8(header, static_cast<uint8_t>(setup.transport));
	util::PutBytes(header, setup.romSha, sizeof(setup.romSha));
	for (int slot = 0; slot < kMaxPlayers; ++slot) util::PutShortString(header, names[slot]);
	Link& link = *peer.control.link;
	bool ok = Send(link, kStart, header);
	struct { uint8_t kind; const Bytes* data; } blobs[] = {
		{ kBlobRom, &setup.rom }, { kBlobSettings, &hostStart.settings }, { kBlobSave, &save }, { kBlobState, &state }
	};
	for (size_t i = 0; i < sizeof(blobs) / sizeof(blobs[0]) && ok; ++i) {
		if (blobs[i].kind == kBlobRom && !peer.needsRom) continue;
		if (blobs[i].data->empty()) continue;
		Bytes body;
		util::Put8(body, blobs[i].kind);
		util::PutBlob(body, *blobs[i].data);
		ok = Send(link, kBlob, body);
	}
	return ok && Send(link, kStartDone, Bytes());
}

void Session::Impl::CompleteStart(uint64_t now) {
	starting = false;
	const int players = PlayerCount();
	ports = setup.allowLateJoin ? setup.maxPlayers : players;
	int hostDelay;
	bool separate;
	{
		std::lock_guard<std::mutex> guard(lock);
		hostDelay = delayChoice;
		separate = separateDelay && players > 2;
	}
	int maxPing = 0;
	for (int slot = 1; slot < kMaxPlayers; ++slot) {
		const Peer* player = PlayerAt(slot);
		if (player && player->pingMs > maxPing) maxPing = player->pingMs;
	}
	for (int slot = 0; slot < kMaxPlayers; ++slot) {
		const Peer* player = slot ? PlayerAt(slot) : NULL;
		int manual = hostDelay;
		if (separate && player) manual = player->delayChoice;
		int delay = manual;
		if (delay < 0) {
			const int ping = separate ? (slot == 0 ? 0 : player ? player->pingMs : maxPing) : maxPing;
			delay = AutomaticDelay(ping, setup.pal);
			// Rollback covers part of the round trip; keep half the window for prediction.
			if (setup.rollback) delay = delay > setup.rollbackFrames / 2 ? delay - setup.rollbackFrames / 2 : 0;
		}
		delays[slot] = static_cast<uint8_t>(delay > kMaxDelay ? kMaxDelay : delay);
	}
	for (int slot = 0; slot < kMaxPlayers; ++slot) {
		const Peer* player = slot ? PlayerAt(slot) : NULL;
		names[slot] = slot == 0 ? setup.nick : player ? player->nick : std::string();
	}
	// A game that admits late joiners stays listed with its player count (COUNT), as ZBattle II
	// lists games with open seats; other games leave the waiting-game list when they start.
	if (!setup.allowLateJoin) listing.Stop();
	nextConfirm = 0;
	hostFirstInput = delays[0];
	uint8_t mask = 1;
	for (size_t i = 0; i < peers.size(); ++i)
		if (peers[i]->Player()) mask = static_cast<uint8_t>(mask | (1 << peers[i]->slot));
	for (size_t i = 0; i < peers.size(); ++i) {
		Peer& peer = *peers[i];
		if (!peer.Admitted() || peer.stage == Peer::Closing) continue;
		peer.stage = Peer::Running;
		peer.joinFrame = 0;
		peer.firstInput = peer.spectator ? 0 : delays[peer.slot];
		if (!SendStart(peer, 0, mask, hostStart.save, hostStart.state)) Drop(peer, "send failed", now);
	}
	StartInfo info;
	info.host = true;
	info.selfSlot = 0;
	info.players = ports;
	info.startFrame = 0;
	info.activeMask = mask;
	memcpy(info.delay, delays, sizeof(delays));
	info.rollback = setup.rollback;
	info.rollbackFrames = setup.rollbackFrames;
	info.stateTransfer = stateTransfer;
	info.encryption = lockedMode;
	info.transport = setup.transport;
	memcpy(info.romSha, setup.romSha, sizeof(info.romSha));
	info.settings = hostStart.settings;
	info.save = hostStart.save;
	info.state = hostStart.state;
	for (int slot = 0; slot < kMaxPlayers; ++slot) info.names[slot] = names[slot];
	{
		std::lock_guard<std::mutex> guard(lock);
		start = info;
		startReady = true;
		statesAllowed = stateTransfer;
		phase = Phase::Running;
		lobby.phase = Phase::Running;
		lobby.starting = false;
	}
	PostEvent(EventType::Started, 0, std::string());
	lobbyDirty = true;
}

void Session::Impl::ServeJoins(uint64_t now) {
	bool provided;
	uint32_t frame;
	Bytes state, save;
	{
		std::lock_guard<std::mutex> guard(lock);
		frame = joinFrame;
		provided = joinProvided;
		if (provided) {
			state.swap(joinState);
			save.swap(joinSave);
		}
	}
	if (frame == kNoFrame) return;
	if (!provided) {
		if (joinRequested && util::Elapsed(now, joinRequested) > kJoinTimeout) {
			for (size_t i = 0; i < peers.size(); ++i)
				if (peers[i]->stage == Peer::Joining) Drop(*peers[i], "the host did not provide a state", now);
			std::lock_guard<std::mutex> guard(lock);
			joinFrame = kNoFrame;
			joinRequested = 0;
		}
		return;
	}
	uint8_t mask = RunningMask();
	for (size_t i = 0; i < peers.size(); ++i)
		if (peers[i]->stage == Peer::Joining && !peers[i]->spectator) mask = static_cast<uint8_t>(mask | (1 << peers[i]->slot));
	for (size_t i = 0; i < peers.size(); ++i) {
		Peer& peer = *peers[i];
		if (peer.stage != Peer::Joining) continue;
		if (!peer.spectator) names[peer.slot] = peer.nick;
	}
	for (size_t i = 0; i < peers.size(); ++i) {
		Peer& peer = *peers[i];
		if (peer.stage != Peer::Joining) continue;
		peer.stage = Peer::Running;
		peer.joinFrame = frame;
		peer.firstInput = peer.spectator ? frame : frame + delays[peer.slot];
		peer.inputs.clear();
		if (!SendStart(peer, frame, mask, save, state)) {
			Drop(peer, "send failed", now);
			continue;
		}
		if (!peer.spectator) {
			Bytes roster;
			util::Put8(roster, static_cast<uint8_t>(peer.slot));
			util::PutShortString(roster, peer.nick);
			for (size_t j = 0; j < peers.size(); ++j)
				if (peers[j].get() != &peer && peers[j]->stage == Peer::Running && peers[j]->control.Open())
					Send(*peers[j]->control.link, kRoster, roster);
			PostEvent(EventType::RosterChanged, peer.slot, peer.nick);
		}
	}
	std::lock_guard<std::mutex> guard(lock);
	joinFrame = kNoFrame;
	joinProvided = false;
	joinRequested = 0;
	lobbyDirty = true;
}

void Session::Impl::TakeHostCommands(uint64_t now) {
	std::vector<std::string> chat;
	bool startNow = false, separateChanged = false;
	std::deque<std::pair<uint32_t, uint16_t> > inputs;
	Bytes load;
	bool loadPending = false;
	{
		std::lock_guard<std::mutex> guard(lock);
		chat.swap(chatOut);
		inputs.swap(inputsOut);
		startNow = startRequest;
		startRequest = false;
		if (stateLoadPending) {
			load.swap(stateLoad);
			loadPending = true;
			stateLoadPending = false;
		}
		separateChanged = lobby.separateDelay != separateDelay;
	}
	if (separateChanged) lobbyDirty = true;
	for (size_t i = 0; i < inputs.size(); ++i) {
		if (phase != Phase::Running || static_cast<int32_t>(inputs[i].first - hostFirstInput) < 0) continue;
		if (hostInputs.size() < 1200) hostInputs[inputs[i].first] = inputs[i].second;
	}
	for (size_t i = 0; i < chat.size(); ++i) {
		const std::string text = util::CleanText(chat[i], kChatLimit);
		if (text.empty()) continue;
		if (phase == Phase::Lobby) {
			Bytes body;
			util::Put8(body, 0);
			util::PutShortString(body, setup.nick);
			util::PutShortString(body, text);
			Broadcast(kLobbyChat, body, false);
			PostEvent(EventType::LobbyChat, 0, setup.nick + ": " + text);
		} else if (phase == Phase::Running && pendingChat.size() < kPendingChat) {
			ChatEntry entry = { 0, setup.nick, text };
			pendingChat.push_back(entry);
		}
	}
	if (loadPending && phase == Phase::Running && stateTransfer) {
		pendingStateLoad.swap(load);
		stateLoadQueued = true;
	}
	if (startNow && CanStartNow()) BeginStart(now);
}

void Session::Impl::Confirm() {
	if (phase != Phase::Running) return;
	for (int guard = 0; guard < 600; ++guard) {
		uint32_t wanted;
		{
			std::lock_guard<std::mutex> lockGuard(lock);
			wanted = joinFrame;
		}
		const uint32_t frame = nextConfirm;
		if (wanted != kNoFrame && static_cast<int32_t>(frame - wanted) >= 0) return;
		uint16_t pads[kMaxPlayers] = { 0, 0, 0, 0 };
		uint8_t mask = 1;
		if (static_cast<int32_t>(frame - hostFirstInput) >= 0) {
			std::map<uint32_t, uint16_t>::iterator found = hostInputs.find(frame);
			if (found == hostInputs.end()) return;
			pads[0] = found->second;
		}
		for (int slot = 1; slot < ports; ++slot) {
			Peer* player = NULL;
			for (size_t i = 0; i < peers.size(); ++i)
				if (peers[i]->stage == Peer::Running && !peers[i]->spectator && peers[i]->slot == slot) player = peers[i].get();
			if (!player) continue;
			mask = static_cast<uint8_t>(mask | (1 << slot));
			if (static_cast<int32_t>(frame - player->firstInput) < 0) continue;
			std::map<uint32_t, uint16_t>::iterator found = player->inputs.find(frame);
			if (found == player->inputs.end()) return;
			pads[slot] = found->second;
		}
		ConfirmedFrame out;
		out.frame = frame;
		memcpy(out.pads, pads, sizeof(pads));
		out.activeMask = mask;
		while (!pendingChat.empty() && out.chat.size() < kChatPerFrame) {
			ChatLine line;
			line.slot = pendingChat.front().slot;
			line.nick = pendingChat.front().nick;
			line.text = pendingChat.front().text;
			out.chat.push_back(line);
			pendingChat.pop_front();
		}
		if (stateLoadQueued) {
			out.state.swap(pendingStateLoad);
			stateLoadQueued = false;
		}
		const bool hasExtras = !out.chat.empty() || !out.state.empty();
		Bytes extrasBody, frameBody;
		if (hasExtras) {
			util::Put32(extrasBody, frame);
			util::Put8(extrasBody, static_cast<uint8_t>(out.chat.size()));
			for (size_t i = 0; i < out.chat.size(); ++i) {
				util::Put8(extrasBody, static_cast<uint8_t>(out.chat[i].slot));
				util::PutShortString(extrasBody, out.chat[i].nick);
				util::PutShortString(extrasBody, out.chat[i].text);
			}
			util::PutBlob(extrasBody, out.state);
		}
		util::Put32(frameBody, frame);
		for (int i = 0; i < kMaxPlayers; ++i) util::Put16(frameBody, pads[i]);
		util::Put8(frameBody, mask);
		util::Put8(frameBody, hasExtras ? kFrameExtras : 0);
		for (size_t i = 0; i < peers.size(); ++i) {
			Peer& peer = *peers[i];
			if (peer.stage != Peer::Running || static_cast<int32_t>(frame - peer.joinFrame) < 0) continue;
			if (hasExtras) Send(*peer.control.link, kExtras, extrasBody);
			Send(peer.GameLink(), kFrame, frameBody);
			peer.inputs.erase(frame);
		}
		hostInputs.erase(frame);
		PushConfirmed(out);
		++nextConfirm;
	}
}

void Session::Impl::PublishHost() {
	LobbyInfo info;
	info.phase = phase;
	info.host = true;
	info.selfSlot = 0;
	info.maxPlayers = setup.maxPlayers;
	info.port = port;
	info.transport = setup.transport;
	info.rollback = setup.rollback;
	info.players = PlayerCount();
	info.spectators = SpectatorCount();
	bool forcedByPeer = false;
	Encryption mode = lockedMode;
	if (!modeLocked && !ResolveMode(NULL, mode, &forcedByPeer)) mode = setup.encryption.level;
	info.encryption = mode;
	info.encryptionReady = modeLocked;
	info.forcedByPeer = forcedByPeer;
	info.hostFingerprint = identity.fingerprint;
	info.customCertificateFailed = customFailed;
	info.directoryStatus = listing.Status();
	info.starting = starting;
	int hostDelay;
	{
		std::lock_guard<std::mutex> guard(lock);
		hostDelay = delayChoice;
		info.separateDelay = separateDelay;
	}
	for (int slot = 0; slot < kMaxPlayers; ++slot) {
		PlayerInfo& player = info.slots[slot];
		const Peer* peer = slot ? PlayerAt(slot) : NULL;
		player.present = slot == 0 || peer != NULL;
		player.nick = slot == 0 ? setup.nick : peer ? peer->nick : std::string();
		player.pingMs = slot == 0 ? 0 : peer ? peer->pingMs : -1;
		player.delayChoice = slot == 0 ? hostDelay : peer ? peer->delayChoice : -1;
		player.delay = phase == Phase::Running ? delays[slot] : 0;
		player.needsRom = peer && peer->needsRom;
	}
	int spectator = 0;
	for (size_t i = 0; i < peers.size(); ++i) {
		const Peer& peer = *peers[i];
		if (!peer.Admitted() || !peer.control.Open()) continue;
		PeerSecurity entry;
		entry.label = SlotLabel(peer.spectator, peer.spectator ? spectator++ : peer.slot);
		entry.transport = setup.transport == Transport::Udp ? "UDP" : "TCP";
		entry.security = peer.control.link->Secure() ? peer.control.link->Security() : "Plaintext";
		if (peer.control.link->Secure() && peer.game.Open()) entry.security += "  + plaintext gameplay";
		info.connections.push_back(entry);
	}
	std::lock_guard<std::mutex> guard(lock);
	info.canStart = CanStartNow();
	info.error = error;
	lobby = info;
}

void Session::Impl::HostLoop() {
	while (!Ending()) {
		const uint64_t now = util::NowMs();
		sock::PollSet poll;
		poll.Add(wake.handle(), true, false);
		if (tcpListener != kNoSocket) poll.Add(tcpListener, true, false);
		if (udpHost) udpHost->AddToPoll(poll);
		for (size_t i = 0; i < peers.size(); ++i) {
			peers[i]->control.Poll(poll);
			peers[i]->game.Poll(poll);
			peers[i]->retired.Poll(poll);
		}
		poll.Wait(udpHost ? 4 : 15);
		wake.Drain();
		const uint64_t tick = util::NowMs();
		if (udpHost) udpHost->Pump(tick);
		AcceptIncoming(tick);
		for (size_t i = 0; i < peers.size(); ++i) {
			peers[i]->control.Pump(tick);
			peers[i]->game.Pump(tick);
			peers[i]->retired.Pump(tick);
		}
		TakeHostCommands(tick);
		for (size_t i = 0; i < peers.size() && !Ending(); ++i) ServicePeer(*peers[i], tick);
		if (Ending()) break;
		if (starting) {
			bool waiting = false;
			for (size_t i = 0; i < peers.size(); ++i)
				if (peers[i]->stage == Peer::Pairing) waiting = true;
			if (!waiting) CompleteStart(tick);
		}
		if (phase == Phase::Running) {
			ServeJoins(tick);
			Confirm();
		}
		HostPings(tick);
		if (lobbyDirty || util::Elapsed(tick, lastLobbySent) >= 1000) {
			// Every dirty update also resets the periodic timer. Include running
			// peers so frequent ping updates cannot starve late-join notifications.
			for (const auto& peer : peers)
				if (peer->Admitted()) SendLobby(*peer);
			lastLobbySent = tick;
			listing.SetPlayers(PlayerCount());
			lobbyDirty = false;
			PublishHost();
		}
		for (size_t i = 0; i < peers.size(); ++i) {
			peers[i]->control.Flush(tick);
			peers[i]->game.Flush(tick);
			peers[i]->retired.Flush(tick);
		}
		if (udpHost) udpHost->Pump(tick);
		for (size_t i = 0; i < peers.size();) {
			Peer& peer = *peers[i];
			if (peer.stage == Peer::Closing && (tick >= peer.closeAt || !peer.control.Open() || peer.control.Broken())) {
				peers.erase(peers.begin() + static_cast<std::ptrdiff_t>(i));
				lobbyDirty = true;
			} else {
				// The guest closes the retired TLS lobby link once it switched to the plaintext one.
				if (peer.retired.Open() && (peer.retired.Broken() || util::Elapsed(tick, peer.since) > 30000)) peer.retired.Reset();
				++i;
			}
		}
		(void)now;
	}
	HostShutdown();
}

void Session::Impl::HostShutdown() {
	std::string reason;
	{
		std::lock_guard<std::mutex> guard(lock);
		reason = error;
	}
	listing.Stop();
	const Bytes bye = ShortText(reason.empty() ? "The host closed the game." : reason);
	for (size_t i = 0; i < peers.size(); ++i)
		if (peers[i]->control.Open() && peers[i]->stage != Peer::Closing && peers[i]->Admitted()) Send(*peers[i]->control.link, kEnd, bye);
	const uint64_t started = util::NowMs();
	while (util::Elapsed(util::NowMs(), started) < 400) {
		const uint64_t now = util::NowMs();
		bool busy = false;
		for (size_t i = 0; i < peers.size(); ++i) {
			peers[i]->control.Pump(now);
			peers[i]->control.Flush(now);
			busy = busy || peers[i]->control.Pending() > 0;
		}
		if (udpHost) udpHost->Pump(now);
		if (!busy) break;
		util::SleepMs(5);
	}
	peers.clear();
	udpHost.reset();
	sock::Close(tcpListener);
	tcpListener = kNoSocket;
}

// ======================================================================= guest

bool Session::Impl::Dial(Conn& conn, int want, const uint8_t* token) {
	conn.Reset();
	std::string message;
	if (setup.transport == Transport::Udp) {
		conn.endpoint.reset(new UdpEndpoint);
		const bool loopback = reinterpret_cast<const uint8_t*>(&hostAddress.ip)[0] == 127;
		if (!conn.endpoint->OpenClient(loopback, message)) {
			Fail(message);
			return false;
		}
		conn.link = conn.endpoint->Connect(hostAddress);
	} else {
		const SocketHandle socket = sock::ConnectTcp(hostAddress);
		if (socket == kNoSocket) {
			Fail("Could not connect to " + hostAddress.ToString() + ".");
			return false;
		}
		conn.link.reset(new TcpLink(socket, hostAddress, true));
	}
	uint8_t preamble[kPreambleSize + kTokenSize];
	Preamble(preamble, static_cast<uint8_t>(want));
	size_t size = kPreambleSize;
	if (token) {
		memcpy(preamble + kPreambleSize, token, kTokenSize);
		size += kTokenSize;
	}
	conn.link->Write(preamble, size);
	return true;
}

bool Session::Impl::GuestOpen() {
	std::string host;
	uint16_t hostPort = 0;
	if (!sock::ParseHostPort(setup.address, setup.port ? setup.port : static_cast<uint16_t>(kDefaultPort), host, hostPort) ||
	    !sock::Resolve(host, hostPort, hostAddress)) {
		Fail("Could not resolve the game host " + setup.address + ".");
		return false;
	}
	hostName = host;
	{
		std::lock_guard<std::mutex> guard(lock);
		delayChoice = setup.inputDelay;
	}
	guestLobby.host = false;
	guestLobby.transport = setup.transport;
	SetPhase(Phase::Connecting);
	purpose = EncryptionAvailable() ? kPurposeTls : kPurposePlain;
	if (!Dial(hostCtl, purpose, NULL)) return false;
	stage = GPreamble;
	stageSince = lastHeard = util::NowMs();
	return true;
}

void Session::Impl::GuestPreamble(uint64_t now) {
	Link& link = *hostCtl.link;
	uint8_t reply[kPreambleSize];
	const size_t have = link.Peek(reply, sizeof(reply));
	if (have >= 1 && memcmp(reply, kMagic, have < 8 ? have : 8)) {
		Fail("The host at " + hostAddress.ToString() + " is not running Snes9x++ netplay.");
		return;
	}
	if (have < kPreambleSize) {
		if (hostCtl.Broken()) {
			Fail(have ? "The host at " + hostAddress.ToString() + " is not running Snes9x++ netplay." :
			     link.Error().empty() ? "Could not connect to " + hostAddress.ToString() + "." : link.Error() +
			     (setup.transport == Transport::Udp ? " Check that the host uses UDP and forwards its UDP port." : ""));
		} else if (util::Elapsed(now, stageSince) > 10000) {
			Fail(link.Ready() ? "The host at " + hostAddress.ToString() + " did not answer. It may not be running Snes9x++ netplay." :
			     "Could not connect to " + hostAddress.ToString() + ".");
		}
		return;
	}
	link.Read(reply, sizeof(reply));
	if (reply[8] != kVersion || reply[9] == kStatusVersion) {
		Fail("The host uses a different Snes9x++ netplay version.");
		return;
	}
	const bool forcedSecure = setup.encryption.force && setup.encryption.level != Encryption::None;
	if (reply[9] == kStatusPlainRefused) {
		Fail("The host requires an encrypted connection, which this build does not support.");
		return;
	}
	if (reply[9] == kStatusNoTls || (reply[9] == kStatusOk && purpose == kPurposePlain)) {
		if (forcedSecure || !setup.expectedFingerprint.empty()) {
			Fail("The host does not support encryption, but this connection requires it.");
			return;
		}
		hostMode = Encryption::None;
		transportReady = true;
		{
			std::lock_guard<std::mutex> guard(lock);
			guestLobby.encryption = Encryption::None;
			guestLobby.encryptionReady = true;
		}
		GuestSendHello();
		stage = GJoin;
		stageSince = now;
		return;
	}
	if (reply[9] != kStatusOk) {
		Fail("The host refused the connection.");
		return;
	}
	TlsOptions options = Options(hostAddress);
	options.verifyName = hostName;
	std::string message;
	std::unique_ptr<TlsLink> secure = TlsClient(std::move(hostCtl.link), options, message);
	if (!secure) {
		Fail(message);
		return;
	}
	hostCtl.link.reset(secure.release());
	stage = GTls;
	stageSince = now;
}

void Session::Impl::GuestTls(uint64_t now) {
	TlsLink& tls = static_cast<TlsLink&>(*hostCtl.link);
	if (!tls.Ready()) {
		if (tls.Broken() || util::Elapsed(now, stageSince) > kSetupTimeout) {
			const std::string reason = tls.Error();
			Fail("Could not establish an encrypted connection with the host. " +
			     (reason.empty() ? std::string("The TLS handshake timed out.") : reason));
		}
		return;
	}
	const TlsPeer& peer = tls.Peer();
	if (!setup.expectedFingerprint.empty() && peer.fingerprint != setup.expectedFingerprint) {
		Fail("The host's TLS certificate differs from its ZBattle II listing.");
		return;
	}
	const bool trusted = !setup.expectedFingerprint.empty() || peer.generated || peer.verified ||
		(!trustedFingerprint.empty() && trustedFingerprint == peer.fingerprint);
	if (!trustedFingerprint.empty() && trustedFingerprint != peer.fingerprint && !peer.generated) {
		Fail("The host's TLS certificate changed during connection.");
		return;
	}
	if (!trusted) {
		// Port of ConnectLobby: close while the user decides so the host can admit others.
		// Copy the fingerprint first: peer belongs to the link that is closed here.
		const std::string fingerprint = peer.fingerprint;
		hostCtl.Reset();
		stage = GTrust;
		{
			std::lock_guard<std::mutex> guard(lock);
			trust = 1;
			guestLobby.pendingFingerprint = fingerprint;
			guestLobby.hostFingerprint = fingerprint;
		}
		PublishGuest();
		PostEvent(EventType::TrustPrompt, -1, fingerprint);
		return;
	}
	{
		std::lock_guard<std::mutex> guard(lock);
		guestLobby.hostFingerprint = peer.fingerprint;
		guestLobby.pendingFingerprint.clear();
	}
	const uint8_t requested = setup.encryption.force ? static_cast<uint8_t>(setup.encryption.level) : 255;
	Send(*hostCtl.link, kPolicy, One(requested));
	stage = GPolicy;
	stageSince = now;
}

void Session::Impl::GuestSendHello() {
	Bytes hello;
	util::Put16(hello, kVersion);
	util::Put8(hello, static_cast<uint8_t>((setup.allowRomTransfer ? kHelloRom : 0) | (setup.allowStateTransfer ? kHelloState : 0) |
	                                        (setup.spectate ? kHelloSpectate : 0)));
	util::PutBytes(hello, setup.romSha, sizeof(setup.romSha));
	util::PutShortString(hello, setup.nick);
	int delay;
	{
		std::lock_guard<std::mutex> guard(lock);
		delay = delayChoice;
	}
	util::Put8(hello, static_cast<uint8_t>(static_cast<int8_t>(delay)));
	sentDelay = delay;
	Send(*hostCtl.link, kHello, hello);
}

void Session::Impl::GuestPairing(uint64_t now) {
	if (!pairWanted) return;
	if (!pairReplied && hostGame.Open()) {
		uint8_t reply[kPreambleSize];
		if (hostGame.link->Peek(reply, sizeof(reply)) == sizeof(reply)) {
			hostGame.link->Read(reply, sizeof(reply));
			if (memcmp(reply, kMagic, 8) || reply[9] != kStatusOk) {
				Fail("Could not establish the agreed game encryption level.");
				return;
			}
			pairReplied = true;
		} else if (hostGame.Broken() || util::Elapsed(now, stageSince) > kSetupTimeout) {
			Fail("Could not open the game connection to the host.");
			return;
		}
	}
	if (pairReplied && pairReady) {
		pairWanted = false;
		transportReady = true;
		if (pairMode == static_cast<uint8_t>(Encryption::None)) {
			hostCtl.link = std::move(hostGame.link);
			hostCtl.endpoint.swap(hostGame.endpoint);
			hostGame.Reset();
		}
		std::lock_guard<std::mutex> guard(lock);
		guestLobby.encryption = static_cast<Encryption>(pairMode);
		guestLobby.encryptionReady = true;
	}
}

void Session::Impl::GuestStart(const Bytes& body) {
	util::Reader in(body);
	StartInfo info;
	info.startFrame = in.Get32();
	info.selfSlot = in.Get8();
	info.players = in.Get8();
	info.activeMask = in.Get8();
	in.GetBytes(info.delay, sizeof(info.delay));
	info.rollback = in.Get8() != 0;
	info.rollbackFrames = in.Get8();
	info.stateTransfer = in.Get8() != 0 && setup.allowStateTransfer;
	const uint8_t mode = in.Get8();
	const uint8_t transport = in.Get8();
	in.GetBytes(info.romSha, sizeof(info.romSha));
	for (int slot = 0; slot < kMaxPlayers; ++slot) info.names[slot] = util::CleanText(in.GetShortString(255), kNickLimit);
	bool valid = in.AtEnd() && info.players >= 1 && info.players <= kMaxPlayers && info.rollbackFrames >= 1 &&
		info.rollbackFrames <= kMaxRollbackFrames && mode <= static_cast<uint8_t>(Encryption::All) &&
		transport == static_cast<uint8_t>(setup.transport) && mode == static_cast<uint8_t>(hostMode) && transportReady &&
		(info.selfSlot == kSpectatorSlot || (info.selfSlot >= 1 && info.selfSlot < info.players)) &&
		(!setup.spectate || info.selfSlot == kSpectatorSlot) && (info.activeMask & 1);
	for (int slot = 0; slot < kMaxPlayers; ++slot) if (info.delay[slot] > kMaxDelay) valid = false;
	if (offered && memcmp(info.romSha, offeredSha, sizeof(offeredSha))) valid = false;
	if (!valid || startHeader) {
		Fail("The host sent an invalid game start.");
		return;
	}
	info.host = false;
	info.spectator = info.selfSlot == kSpectatorSlot;
	info.encryption = static_cast<Encryption>(mode);
	info.transport = setup.transport;
	info.localRomPath = localRomPath;
	info.hostAddress = setup.address;
	pending = info;
	startHeader = true;
}

void Session::Impl::GuestBlob(const Bytes& body) {
	util::Reader in(body);
	const uint8_t kind = in.Get8();
	size_t limit = 0;
	Bytes* target = NULL;
	switch (kind) {
	case kBlobRom: limit = sentNoRom && setup.allowRomTransfer ? kRomLimit : 0; target = &pending.rom; break;
	case kBlobSettings: limit = kSettingsLimit; target = &pending.settings; break;
	case kBlobSave: limit = kSaveLimit; target = &pending.save; break;
	case kBlobState: limit = setup.allowStateTransfer ? kStateLimit : 0; target = &pending.state; break;
	default: break;
	}
	Bytes data;
	if (!startHeader || !target || !in.GetBlob(data, limit) || !in.AtEnd() || data.empty()) {
		Fail("The host sent an unexpected or oversized transfer.");
		return;
	}
	target->swap(data);
}

void Session::Impl::GuestStartDone() {
	if (!startHeader) {
		Fail("The host sent an invalid game start.");
		return;
	}
	if (!pending.rom.empty()) {
		uint8_t sha[32];
		RomIdentity(&pending.rom[0], pending.rom.size(), sha);
		if (memcmp(sha, pending.romSha, sizeof(sha))) {
			Fail("The transferred ROM does not match the host's ROM.");
			return;
		}
	} else if (memcmp(setup.romSha, pending.romSha, sizeof(setup.romSha)) && localRomPath.empty()) {
		Fail("No matching ROM. Open the same ROM, or enable Allow ROM transfer on every side.");
		return;
	}
	if (pending.startFrame != 0 && pending.state.empty()) {
		Fail("The host did not send the state for joining the running game.");
		return;
	}
	selfSlot = pending.selfSlot;
	guestNext = pending.startFrame;
	{
		std::lock_guard<std::mutex> guard(lock);
		start = pending;
		startReady = true;
		statesAllowed = pending.stateTransfer;
		spectating = pending.spectator;
		phase = Phase::Running;
		guestLobby.phase = Phase::Running;
		guestLobby.selfSlot = selfSlot;
		for (int slot = 0; slot < kMaxPlayers; ++slot) {
			guestLobby.slots[slot].delay = pending.delay[slot];
			if (!pending.names[slot].empty()) guestLobby.slots[slot].nick = pending.names[slot];
		}
		lobby = guestLobby;
	}
	stage = GRunning;
	PostEvent(EventType::Started, selfSlot, std::string());
}

void Session::Impl::GuestFrame(const Bytes& body) {
	util::Reader in(body);
	HeldFrame frame;
	frame.frame = in.Get32();
	for (int i = 0; i < kMaxPlayers; ++i) frame.pads[i] = in.Get16();
	frame.mask = in.Get8();
	const uint8_t flags = in.Get8();
	frame.extras = (flags & kFrameExtras) != 0;
	const uint32_t expected = guestNext + static_cast<uint32_t>(held.size());
	if (!in.AtEnd() || stage != GRunning || frame.frame != expected || held.size() > 1024) {
		Fail("The host sent frames out of order.");
		return;
	}
	held.push_back(frame);
	DeliverHeld();
}

void Session::Impl::GuestExtras(const Bytes& body) {
	util::Reader in(body);
	const uint32_t frame = in.Get32();
	const uint8_t count = in.Get8();
	Extras entry;
	for (int i = 0; i < count && in.ok() && i < 16; ++i) {
		ChatLine line;
		line.slot = in.Get8();
		line.nick = util::CleanText(in.GetShortString(255), kNickLimit);
		line.text = util::CleanText(in.GetShortString(255), kChatLimit);
		entry.chat.push_back(line);
	}
	const bool states = pending.stateTransfer;
	in.GetBlob(entry.state, states ? kStateLimit : 0);
	if (!in.AtEnd() || count > 16 || stage != GRunning || static_cast<int32_t>(frame - guestNext) < 0 || extras.size() > 64) {
		Fail("The host sent invalid frame data.");
		return;
	}
	extras[frame].chat.swap(entry.chat);
	extras[frame].state.swap(entry.state);
	DeliverHeld();
}

void Session::Impl::DeliverHeld() {
	while (!held.empty()) {
		const HeldFrame& front = held.front();
		std::map<uint32_t, Extras>::iterator found = extras.find(front.frame);
		if (front.extras && found == extras.end()) return;
		ConfirmedFrame out;
		out.frame = front.frame;
		memcpy(out.pads, front.pads, sizeof(out.pads));
		out.activeMask = front.mask;
		if (found != extras.end()) {
			out.chat.swap(found->second.chat);
			out.state.swap(found->second.state);
			extras.erase(found);
		}
		PushConfirmed(out);
		held.pop_front();
		++guestNext;
	}
}

void Session::Impl::GuestMessage(const Packet& packet, bool fromGame, uint64_t now) {
	util::Reader in(packet.body);
	lastHeard = now;
	if (fromGame && packet.type != kFrame) {
		Fail("The host sent an invalid message.");
		return;
	}
	switch (packet.type) {
	case kPing: {
		const uint32_t token = in.Get32();
		if (!in.AtEnd()) break;
		Bytes body;
		util::Put32(body, token);
		Send(*hostCtl.link, kPong, body);
		return;
	}
	case kPolicyReply: {
		const uint8_t mode = in.Get8();
		if (!in.AtEnd() || stage != GPolicy || mode > static_cast<uint8_t>(Encryption::All)) break;
		if (setup.encryption.force && mode != static_cast<uint8_t>(setup.encryption.level)) {
			Fail(RejectText(kRejectEncryption));
			return;
		}
		hostMode = static_cast<Encryption>(mode);
		{
			std::lock_guard<std::mutex> guard(lock);
			guestLobby.encryption = hostMode;
		}
		GuestSendHello();
		stage = GJoin;
		stageSince = now;
		return;
	}
	case kReject: {
		const uint8_t code = in.Get8();
		const std::string text = util::CleanText(in.GetShortString(255), 200);
		Fail(text.empty() ? RejectText(code) : text);
		return;
	}
	case kRomOffer: {
		if (stage != GJoin || offered || packet.body.size() != 32) break;
		offered = true;
		memcpy(offeredSha, &packet.body[0], 32);
		bool have = false;
		std::string path;
		if (setup.findRom && setup.findRom(offeredSha, path) && !path.empty()) {
			have = true;
			localRomPath = path;
		}
		sentNoRom = !have;
		Send(*hostCtl.link, kRomChoice, One(have ? 1 : 0));
		return;
	}
	case kAdmitted: {
		const uint8_t slot = in.Get8();
		if (!in.AtEnd() || stage != GJoin || (slot != kSpectatorSlot && (slot < 1 || slot >= kMaxPlayers))) break;
		selfSlot = slot;
		{
			std::lock_guard<std::mutex> guard(lock);
			guestLobby.selfSlot = slot;
		}
		SetPhase(Phase::Lobby);
		PostEvent(EventType::LobbyChanged, slot, std::string());
		return;
	}
	case kLobby: {
		LobbyInfo& info = guestLobby;
		const uint8_t slot = in.Get8();
		const uint8_t maxPlayers = in.Get8();
		const uint8_t flags = in.Get8();
		const uint8_t mode = in.Get8();
		const uint8_t players = in.Get8();
		const uint8_t spectators = in.Get8();
		PlayerInfo slots[kMaxPlayers];
		for (int i = 0; i < kMaxPlayers; ++i) {
			slots[i].present = in.Get8() != 0;
			slots[i].nick = util::CleanText(in.GetShortString(255), kNickLimit);
			const uint16_t ping = in.Get16();
			slots[i].pingMs = ping == 0xffff ? -1 : ping;
			const int8_t choice = static_cast<int8_t>(in.Get8());
			slots[i].delayChoice = choice >= 0 && choice <= kMaxDelay ? choice : -1;
			slots[i].delay = in.Get8();
			slots[i].needsRom = in.Get8() != 0;
		}
		if (!in.AtEnd() || mode > static_cast<uint8_t>(Encryption::All) || maxPlayers > kMaxPlayers) break;
		std::lock_guard<std::mutex> guard(lock);
		if (stage != GRunning) {
			info.selfSlot = slot;
			selfSlot = slot;
		}
		info.maxPlayers = maxPlayers;
		info.separateDelay = (flags & kLobbySeparate) != 0;
		info.starting = (flags & kLobbyStarting) != 0;
		info.rollback = (flags & kLobbyRollback) != 0;
		info.forcedByPeer = (flags & kLobbyForced) != 0;
		if (!info.encryptionReady) info.encryption = static_cast<Encryption>(mode);
		info.players = players;
		info.spectators = spectators;
		for (int i = 0; i < kMaxPlayers; ++i) {
			const int delay = info.slots[i].delay;
			info.slots[i] = slots[i];
			if (stage == GRunning) info.slots[i].delay = delay;
		}
		return;
	}
	case kLobbyChat: {
		const uint8_t slot = in.Get8();
		const std::string nick = util::CleanText(in.GetShortString(255), kNickLimit);
		const std::string text = util::CleanText(in.GetShortString(255), kChatLimit);
		if (!in.AtEnd() || slot >= kMaxPlayers) break;
		PostEvent(EventType::LobbyChat, slot, nick + ": " + text);
		return;
	}
	case kTransport: {
		const uint8_t mode = in.Get8();
		if (stage != GJoin || pairWanted || transportReady || mode > static_cast<uint8_t>(Encryption::All) ||
		    mode != static_cast<uint8_t>(hostMode) || (setup.encryption.force && mode != static_cast<uint8_t>(setup.encryption.level))) {
			Fail("Could not establish the agreed game encryption level.");
			return;
		}
		pairMode = mode;
		if (mode == static_cast<uint8_t>(Encryption::All)) {
			if (!in.AtEnd()) break;
			transportReady = true;
			std::lock_guard<std::mutex> guard(lock);
			guestLobby.encryption = Encryption::All;
			guestLobby.encryptionReady = true;
			return;
		}
		in.GetBytes(pairToken, sizeof(pairToken));
		if (!in.AtEnd()) break;
		pairWanted = true;
		pairReplied = pairReady = false;
		stageSince = now;
		Dial(hostGame, kPurposeGame, pairToken);
		return;
	}
	case kTransportReady: {
		const uint8_t mode = in.Get8();
		if (!in.AtEnd() || !pairWanted || mode != pairMode) break;
		pairReady = true;
		GuestPairing(now);
		return;
	}
	case kStart:
		if (stage != GJoin) break;
		GuestStart(packet.body);
		return;
	case kBlob:
		if (stage != GJoin) break;
		GuestBlob(packet.body);
		return;
	case kStartDone:
		if (stage != GJoin || !packet.body.empty()) break;
		GuestStartDone();
		return;
	case kFrame:
		GuestFrame(packet.body);
		return;
	case kExtras:
		GuestExtras(packet.body);
		return;
	case kRoster: {
		const uint8_t slot = in.Get8();
		const std::string nick = util::CleanText(in.GetShortString(255), kNickLimit);
		if (!in.AtEnd() || slot < 1 || slot >= kMaxPlayers || stage != GRunning) break;
		{
			std::lock_guard<std::mutex> guard(lock);
			guestLobby.slots[slot].present = !nick.empty();
			guestLobby.slots[slot].nick = nick;
		}
		PostEvent(EventType::RosterChanged, slot, nick);
		return;
	}
	case kEnd: {
		const std::string text = util::CleanText(in.GetShortString(255), 200);
		Finish(text.empty() ? "The host closed the game." : text, false);
		return;
	}
	default:
		break;
	}
	Fail("The host sent an invalid message.");
}

void Session::Impl::GuestCommands() {
	std::vector<std::string> chat;
	std::deque<std::pair<uint32_t, uint16_t> > inputs;
	int delay;
	{
		std::lock_guard<std::mutex> guard(lock);
		chat.swap(chatOut);
		inputs.swap(inputsOut);
		delay = delayChoice;
	}
	if (!hostCtl.Open()) return;
	if (stage == GJoin && selfSlot > 0 && selfSlot < kMaxPlayers && delay != sentDelay) {
		Send(*hostCtl.link, kDelay, One(static_cast<uint8_t>(static_cast<int8_t>(delay))));
		sentDelay = delay;
	}
	// Chat and input need an admitted player slot; spectators cannot chat.
	if (selfSlot < 1 || selfSlot >= kMaxPlayers) return;
	for (size_t i = 0; i < chat.size(); ++i) {
		const std::string text = util::CleanText(chat[i], kChatLimit);
		if (text.empty()) continue;
		if (stage == GJoin) Send(*hostCtl.link, kLobbyChat, ShortText(text));
		else if (stage == GRunning) Send(*hostCtl.link, kChat, ShortText(text));
	}
	if (stage != GRunning) return;
	Link& game = hostGame.Open() ? *hostGame.link : *hostCtl.link;
	for (size_t i = 0; i < inputs.size(); ++i) {
		Bytes body;
		util::Put32(body, inputs[i].first);
		util::Put16(body, inputs[i].second);
		Send(game, kInput, body);
	}
}

void Session::Impl::PublishGuest() {
	std::lock_guard<std::mutex> guard(lock);
	guestLobby.phase = phase;
	guestLobby.host = false;
	guestLobby.transport = setup.transport;
	guestLobby.canStart = false;
	guestLobby.error = error;
	guestLobby.connections.clear();
	if (hostCtl.Open() && stage >= GPolicy) {
		PeerSecurity entry;
		entry.label = "Host";
		entry.transport = setup.transport == Transport::Udp ? "UDP" : "TCP";
		entry.security = hostCtl.link->Secure() ? hostCtl.link->Security() : "Plaintext";
		if (hostCtl.link->Secure() && hostGame.Open() && transportReady) entry.security += "  + plaintext gameplay";
		guestLobby.connections.push_back(entry);
	}
	lobby = guestLobby;
}

void Session::Impl::GuestStep(uint64_t now) {
	if (stage == GTrust) {
		int decision;
		{
			std::lock_guard<std::mutex> guard(lock);
			decision = trust;
		}
		if (decision == 3) {
			Fail("The host's custom TLS certificate was declined.");
		} else if (decision == 2) {
			{
				std::lock_guard<std::mutex> guard(lock);
				trustedFingerprint = guestLobby.pendingFingerprint;
				guestLobby.pendingFingerprint.clear();
				trust = 0;
			}
			if (Dial(hostCtl, kPurposeTls, NULL)) {
				stage = GPreamble;
				stageSince = lastHeard = now;
			}
		}
		return;
	}
	if (stage == GPreamble) { GuestPreamble(now); return; }
	if (stage == GTls) { GuestTls(now); if (stage == GTls || Ending()) return; }
	for (int round = 0; round < 2 && !Ending(); ++round) {
		Conn& conn = round == 0 ? hostCtl : hostGame;
		// The two channels are independently ordered. TransportReady may
		// arrive before the gameplay preamble. Leave Start queued across
		// poll iterations until GuestPairing has consumed that preamble.
		if (!conn.Open() || (pairWanted && pairReady)) continue;
		// Data mode can deliver controller frames while the control
		// channel is still transferring the initial ROM or snapshot.
		if (round == 1 && (pairWanted || stage != GRunning)) continue;
		for (int i = 0; i < 4096 && !Ending(); ++i) {
			Packet packet;
			const int status = Receive(*conn.link, packet);
			if (status == 0) break;
			if (status < 0) {
				Fail("The host sent an invalid message.");
				return;
			}
			GuestMessage(packet, round == 1, now);
			if (round == 0 && !hostCtl.Open()) break;
			// Messages after TransportReady (the game start) wait until the game connection is paired.
			if (round == 0 && pairWanted && pairReady) break;
		}
	}
	if (Ending()) return;
	GuestPairing(now);
	if (Ending()) return;
	if (hostCtl.Broken() || (hostGame.Open() && !pairWanted && hostGame.Broken())) {
		const std::string reason = hostCtl.Broken() ? hostCtl.link->Error() : hostGame.link->Error();
		Fail(reason.empty() ? "The connection to the host closed." : reason);
		return;
	}
	if (stage < GJoin && util::Elapsed(now, stageSince) > kSetupTimeout) {
		Fail("The host did not answer the encryption negotiation.");
		return;
	}
	if (stage >= GJoin && util::Elapsed(now, lastHeard) > kLiveTimeout) Fail("The host stopped responding.");
}

void Session::Impl::GuestLoop() {
	uint64_t lastPublish = 0;
	while (!Ending()) {
		sock::PollSet poll;
		poll.Add(wake.handle(), true, false);
		hostCtl.Poll(poll);
		hostGame.Poll(poll);
		poll.Wait(setup.transport == Transport::Udp ? 4 : 15);
		wake.Drain();
		const uint64_t now = util::NowMs();
		hostCtl.Pump(now);
		hostGame.Pump(now);
		GuestCommands();
		GuestStep(now);
		hostCtl.Flush(now);
		hostGame.Flush(now);
		if (util::Elapsed(now, lastPublish) >= 50) {
			PublishGuest();
			lastPublish = now;
		}
	}
	PublishGuest();
	if (hostCtl.Open() && !hostCtl.Broken()) {
		Send(*hostCtl.link, kEnd, ShortText("left"));
		const uint64_t started = util::NowMs();
		while (util::Elapsed(util::NowMs(), started) < 300 && hostCtl.Pending() > 0 && !hostCtl.Broken()) {
			const uint64_t now = util::NowMs();
			hostCtl.Pump(now);
			hostCtl.Flush(now);
			util::SleepMs(5);
		}
	}
	hostGame.Reset();
	hostCtl.Reset();
}

void Session::Impl::Run() {
	if (setup.host) HostLoop();
	else if (GuestOpen()) GuestLoop();
	{
		std::lock_guard<std::mutex> guard(lock);
		if (phase != Phase::Ended) {
			phase = Phase::Ended;
			lobby.phase = Phase::Ended;
		}
		finished = true;
	}
	frameReady.notify_all();
}

// ===================================================================== Session

Session::Session() : impl_(new Impl) {}

Session::~Session() { Close(); }

bool Session::Begin(const Setup& request) {
	Close();
	impl_.reset(new Impl);
	Impl& s = *impl_;
	s.setup = request;
	Setup& setup = s.setup;
	setup.nick = util::CleanText(setup.nick, kNickLimit);
	if (setup.nick.empty()) setup.nick = setup.host ? "Host" : "Player";
	if (setup.maxPlayers < 2 || setup.maxPlayers > kMaxPlayers) setup.maxPlayers = setup.maxPlayers < 2 ? 2 : kMaxPlayers;
	if (setup.rollbackFrames < 1) setup.rollbackFrames = 1;
	if (setup.rollbackFrames > kMaxRollbackFrames) setup.rollbackFrames = kMaxRollbackFrames;
	if (setup.inputDelay < -1 || setup.inputDelay > kMaxDelay) setup.inputDelay = -1;
	setup.title = util::CleanText(setup.title, kTitleLimit);
	if (setup.rom.empty() || setup.rom.size() > kRomLimit) setup.allowRomTransfer = setup.allowRomTransfer && !setup.host;
	std::string error;
	const EncryptionSettings& encryption = setup.encryption;
	bool cipher = false, group = false;
	for (int i = 0; i < kCipherCount; ++i) cipher = cipher || encryption.ciphers[i] != Choice::Disallow;
	for (int i = 0; i < kGroupCount; ++i) group = group || encryption.groups[i] != Choice::Disallow;
	if (!cipher || !group) error = "Allow at least one cipher and one key exchange group in the encryption settings.";
	else if (encryption.level != Encryption::None && !EncryptionAvailable()) error = "This build has no TLS support.";
	else if (setup.host && !setup.directory.empty() && encryption.level != Encryption::None && !setup.directoryTls)
		error = "Check TLS directory to list a game that uses encryption.";
	else if (!setup.host && setup.address.empty()) error = "Enter the host's address.";
	else if (!sock::Startup()) error = "Could not initialize networking.";
	else if (!s.wake.Open()) error = "Could not create the network wake-up socket.";
	if (!error.empty()) {
		s.error = error;
		s.phase = Phase::Ended;
		s.lobby.phase = Phase::Ended;
		s.lobby.error = error;
		s.finished = true;
		return false;
	}
	s.isHost = setup.host;
	s.phase = setup.host ? Phase::Lobby : Phase::Connecting;
	s.lobby.phase = s.phase;
	s.lobby.host = setup.host;
	s.lobby.selfSlot = setup.host ? 0 : -1;
	// The host's certificate and listener are set up here so their errors reach the caller.
	if (setup.host && !s.HostOpen()) {
		s.finished = true;
		return false;
	}
	if (setup.host) s.PublishHost();
	try {
		s.worker = std::thread(&Impl::Run, &s);
	} catch (...) {
		s.error = "Could not start the network thread.";
		s.phase = Phase::Ended;
		s.finished = true;
		return false;
	}
	return true;
}

void Session::Close() {
	if (!impl_) return;
	impl_->cancel = true;
	impl_->wake.Signal();
	if (impl_->worker.joinable()) impl_->worker.join();
	std::lock_guard<std::mutex> guard(impl_->lock);
	if (impl_->phase != Phase::Idle) {
		impl_->phase = Phase::Ended;
		impl_->lobby.phase = Phase::Ended;
	}
	impl_->finished = true;
}

Phase Session::GetPhase() const {
	std::lock_guard<std::mutex> guard(impl_->lock);
	return impl_->phase;
}

LobbyInfo Session::GetLobby() const {
	std::lock_guard<std::mutex> guard(impl_->lock);
	LobbyInfo info = impl_->lobby;
	info.phase = impl_->phase;
	if (info.error.empty()) info.error = impl_->error;
	return info;
}

std::string Session::Error() const {
	std::lock_guard<std::mutex> guard(impl_->lock);
	return impl_->error;
}

bool Session::PollEvent(Event& event) {
	std::lock_guard<std::mutex> guard(impl_->lock);
	if (impl_->events.empty()) return false;
	event = impl_->events.front();
	impl_->events.pop_front();
	return true;
}

void Session::SetInputDelay(int delay) {
	{
		std::lock_guard<std::mutex> guard(impl_->lock);
		impl_->delayChoice = delay >= 0 && delay <= kMaxDelay ? delay : -1;
	}
	impl_->lobbyDirty = true;
	impl_->wake.Signal();
}

void Session::SetSeparateDelay(bool enabled) {
	{
		std::lock_guard<std::mutex> guard(impl_->lock);
		impl_->separateDelay = enabled;
	}
	impl_->wake.Signal();
}

bool Session::CanStart() const {
	std::lock_guard<std::mutex> guard(impl_->lock);
	return impl_->isHost && impl_->lobby.canStart && impl_->phase == Phase::Lobby;
}

bool Session::StartGame(const StartData& data) {
	Impl& s = *impl_;
	if (data.settings.size() > kSettingsLimit || data.save.size() > kSaveLimit || data.state.size() > kStateLimit) return false;
	if (s.setup.startFromState && data.state.empty()) return false;
	{
		std::lock_guard<std::mutex> guard(s.lock);
		if (!s.isHost || s.phase != Phase::Lobby || !s.lobby.canStart || s.startRequest) return false;
		s.startData = data;
		if (!s.setup.startFromState) s.startData.state.clear();
		s.startRequest = true;
	}
	s.wake.Signal();
	return true;
}

void Session::ConfirmFingerprint(bool trusted) {
	{
		std::lock_guard<std::mutex> guard(impl_->lock);
		if (impl_->trust != 1) return;
		impl_->trust = trusted ? 2 : 3;
	}
	impl_->wake.Signal();
}

void Session::SendChat(const std::string& text) {
	const std::string clean = util::CleanText(text, kChatLimit);
	if (clean.empty()) return;
	{
		std::lock_guard<std::mutex> guard(impl_->lock);
		if (impl_->spectating || impl_->chatOut.size() >= 16) return;
		impl_->chatOut.push_back(clean);
	}
	impl_->wake.Signal();
}

bool Session::TakeStartInfo(StartInfo& info) {
	std::lock_guard<std::mutex> guard(impl_->lock);
	if (!impl_->startReady) return false;
	info = impl_->start;
	impl_->startReady = false;
	impl_->start.rom.clear();
	impl_->start.state.clear();
	return true;
}

bool Session::IsHost() const { return impl_->isHost; }

bool Session::Spectating() const {
	std::lock_guard<std::mutex> guard(impl_->lock);
	return impl_->spectating;
}

bool Session::StatesAllowed() const {
	std::lock_guard<std::mutex> guard(impl_->lock);
	return impl_->statesAllowed && impl_->phase == Phase::Running;
}

bool Session::RequestStateLoad(const Bytes& state) {
	if (state.empty() || state.size() > kStateLimit) return false;
	{
		std::lock_guard<std::mutex> guard(impl_->lock);
		if (!impl_->isHost || !impl_->statesAllowed || impl_->phase != Phase::Running) return false;
		impl_->stateLoad = state;
		impl_->stateLoadPending = true;
	}
	impl_->wake.Signal();
	return true;
}

void Session::SubmitInput(uint32_t frame, uint16_t pad) {
	{
		std::lock_guard<std::mutex> guard(impl_->lock);
		if (impl_->spectating || impl_->phase != Phase::Running || impl_->inputsOut.size() > 1200) return;
		impl_->inputsOut.push_back(std::make_pair(frame, pad));
	}
	impl_->wake.Signal();
}

bool Session::TakeConfirmed(ConfirmedFrame& frame) {
	std::lock_guard<std::mutex> guard(impl_->lock);
	if (impl_->confirmed.empty()) return false;
	ConfirmedFrame& front = impl_->confirmed.front();
	frame.frame = front.frame;
	memcpy(frame.pads, front.pads, sizeof(frame.pads));
	frame.activeMask = front.activeMask;
	frame.chat.swap(front.chat);
	frame.state.swap(front.state);
	impl_->confirmed.pop_front();
	return true;
}

bool Session::Ended() const {
	std::lock_guard<std::mutex> guard(impl_->lock);
	return impl_->phase == Phase::Ended && impl_->confirmed.empty();
}

bool Session::WaitConfirmed(unsigned ms) {
	std::unique_lock<std::mutex> guard(impl_->lock);
	impl_->frameReady.wait_for(guard, std::chrono::milliseconds(ms), [this] {
		return !impl_->confirmed.empty() || impl_->phase == Phase::Ended || (impl_->joinFrame != kNoFrame && !impl_->joinProvided);
	});
	return !impl_->confirmed.empty();
}

bool Session::JoinStateWanted(uint32_t& frame) {
	std::lock_guard<std::mutex> guard(impl_->lock);
	if (!impl_->isHost || impl_->joinFrame == kNoFrame || impl_->joinProvided) return false;
	frame = impl_->joinFrame;
	return true;
}

void Session::ProvideJoinState(uint32_t frame, const Bytes& state, const Bytes& save) {
	{
		std::lock_guard<std::mutex> guard(impl_->lock);
		if (impl_->joinFrame != frame || impl_->joinProvided || state.size() > kStateLimit) return;
		impl_->joinState = state;
		impl_->joinSave = save.size() <= kSaveLimit ? save : Bytes();
		impl_->joinProvided = true;
	}
	impl_->wake.Signal();
}

} // namespace net
} // namespace snes9xpp
