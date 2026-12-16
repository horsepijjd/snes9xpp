// Snes9x++ native netplay loopback tests.
// Copyright (C) 2026 the FCEUXK authors. GPL-3.0-or-later (links wolfSSL).
//
// Runs hosts, guests and spectators in one process over 127.0.0.1 with a fake deterministic
// emulator and checks that every peer computes the same frames. Not part of the emulator build;
// see build.ps1 (Windows) and build.sh (Linux, macOS) in this directory.

#include "net/net.h"
#include "net/rollback.h"
#include "net/directory.h"
#include "net/socket.h"
#include "net/tls.h"
#include "net/udp.h"
#include "net/version.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// After the system headers: wolfSSL's generated options.h undefines _GNU_SOURCE, which libstdc++ needs.
#include <wolfssl/options.h>
#include <wolfssl/ssl.h>
#include <wolfssl/wolfcrypt/asn_public.h>
#include <wolfssl/wolfcrypt/ecc.h>
#include <wolfssl/wolfcrypt/random.h>

using namespace snes9xpp::net;

namespace {

int failures = 0;
int checks = 0;
std::string currentTest;

void Note(const char* format, ...) {
	va_list args;
	va_start(args, format);
	vprintf(format, args);
	va_end(args);
	fflush(stdout);
}

#define CHECK(condition, ...) do { ++checks; if (!(condition)) { ++failures; \
	Note("  FAIL %s:%d [%s] %s: ", __FILE__, __LINE__, currentTest.c_str(), #condition); Note(__VA_ARGS__); Note("\n"); } } while (0)

bool Contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

template <typename Predicate>
bool WaitFor(Predicate predicate, unsigned ms) {
	const uint64_t start = util::NowMs();
	while (!predicate()) {
		if (util::NowMs() - start > ms) return false;
		util::SleepMs(5);
	}
	return true;
}

Bytes Text(const std::string& text) { return Bytes(text.begin(), text.end()); }

// ------------------------------------------------------------------ fake emulator

struct Emu {
	Emu() : counter(0), hash(0x1234567887654321ull) {}
	uint32_t counter;
	uint64_t hash;
	std::map<uint32_t, uint64_t> after;

	static uint64_t Mix(uint64_t x) {
		x += 0x9e3779b97f4a7c15ull;
		x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
		x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
		return x ^ (x >> 31);
	}
	void Run(uint32_t frame, const uint16_t pads[kMaxPlayers], uint8_t mask) {
		uint64_t input = static_cast<uint64_t>(frame) << 40 | static_cast<uint64_t>(mask) << 32;
		for (int i = 0; i < kMaxPlayers; ++i) input = Mix(input ^ pads[i]);
		hash = Mix(hash ^ input);
		++counter;
		after[frame] = hash;
	}
	Bytes Save() const {
		Bytes state = Text("FKEM");
		util::Put32(state, counter);
		util::Put32(state, static_cast<uint32_t>(hash));
		util::Put32(state, static_cast<uint32_t>(hash >> 32));
		// Filler so states cross several UDP segments.
		uint64_t x = hash;
		for (int i = 0; i < 3000; ++i) { x = Mix(x); state.push_back(static_cast<uint8_t>(x)); }
		return state;
	}
	bool Load(const Bytes& state) {
		if (state.size() != 16 + 3000 || memcmp(&state[0], "FKEM", 4)) return false;
		counter = util::Load32(&state[4]);
		hash = util::Load32(&state[8]) | static_cast<uint64_t>(util::Load32(&state[12])) << 32;
		return true;
	}
};

uint16_t PadFor(int slot, uint32_t frame) {
	const uint32_t x = (frame / static_cast<uint32_t>(3 + slot)) * 2654435761u + static_cast<uint32_t>(slot) * 0x9e3779b9u;
	return static_cast<uint16_t>(x >> 16);
}

// ------------------------------------------------------------------ peer runner

struct Runner {
	explicit Runner(const std::string& label) : name(label), stop(false), done(false), reported(0), hostLoads(0),
		started(false), stateLoadAt(0) {}
	~Runner() { Join(); }

	std::string name;
	Setup setup;
	Session session;
	FrameController controller;
	Emu emu;
	StartInfo info;
	std::thread thread;
	std::atomic<bool> stop, done;
	std::atomic<uint32_t> reported;
	std::atomic<int> hostLoads;
	std::atomic<bool> started;
	std::mutex lock;
	std::map<uint32_t, uint64_t> finalHash;
	uint16_t confirmedButtons[kMaxPlayers] = {};
	std::vector<std::string> chatLog;
	std::string failure;
	std::vector<std::pair<uint32_t, std::string> > chats; // frame -> message to send
	uint32_t stateLoadAt;  // host: request a state load at this frame (0: never)
	Bytes stateToLoad;

	bool Begin() { return session.Begin(setup); }

	void Start() { thread = std::thread(&Runner::Run, this); }

	void Join() {
		stop = true;
		if (thread.joinable()) thread.join();
	}

	void Run() {
		while (!stop && !session.TakeStartInfo(info)) {
			if (session.GetPhase() == Phase::Ended) {
				std::lock_guard<std::mutex> guard(lock);
				failure = "session ended before start: " + session.Error();
				done = true;
				return;
			}
			util::SleepMs(2);
		}
		if (stop) { done = true; return; }
		FrameCallbacks callbacks;
		callbacks.saveState = [this](uint32_t, Bytes& state) { state = emu.Save(); return true; };
		callbacks.loadState = [this](uint32_t, const Bytes& state) { return emu.Load(state); };
		callbacks.loadHostState = [this](uint32_t, const Bytes& state) { ++hostLoads; return emu.Load(state); };
		callbacks.runSilent = [this](uint32_t frame, const uint16_t pads[kMaxPlayers], uint8_t mask) { emu.Run(frame, pads, mask); };
		callbacks.runVisible = [this](uint32_t frame, const uint16_t pads[kMaxPlayers], uint8_t mask) { emu.Run(frame, pads, mask); };
		callbacks.confirmed = [this](const ConfirmedFrame& frame) {
			std::lock_guard<std::mutex> guard(lock);
			finalHash[frame.frame] = emu.after[frame.frame];
			for (int i = 0; i < kMaxPlayers; ++i) confirmedButtons[i] |= frame.pads[i];
			for (size_t i = 0; i < frame.chat.size(); ++i) {
				char line[32];
				snprintf(line, sizeof(line), "%u:%d:", frame.frame, frame.chat[i].slot);
				chatLog.push_back(line + frame.chat[i].Format());
			}
			reported = frame.frame + 1;
		};
		callbacks.captureSave = [](Bytes& save) { save = Text("late-join-save"); };
		if (!controller.Start(session, info, callbacks)) {
			std::lock_guard<std::mutex> guard(lock);
			failure = "controller start: " + controller.Error();
			done = true;
			return;
		}
		started = true;
		const int slot = info.spectator ? 0 : info.selfSlot;
		while (!stop) {
			const uint32_t next = controller.NextFrame();
			for (size_t i = 0; i < chats.size(); ++i)
				if (chats[i].first == next) session.SendChat(chats[i].second);
			if (stateLoadAt && next == stateLoadAt) {
				session.RequestStateLoad(stateToLoad);
				stateLoadAt = 0;
			}
			const TickResult result = controller.Tick(PadFor(slot, next), 2);
			if (result == TickResult::Ran) util::SleepMs(3);
			else if (result == TickResult::Ended) break;
			else if (result == TickResult::Failed) {
				std::lock_guard<std::mutex> guard(lock);
				failure = "tick: " + controller.Error();
				break;
			}
		}
		done = true;
	}
};

typedef std::vector<std::unique_ptr<Runner> > Runners;

std::string Address(const Runner& host) {
	char text[32];
	snprintf(text, sizeof(text), "127.0.0.1:%u", host.session.GetLobby().port);
	return text;
}

Setup HostSetup(Transport transport) {
	Setup setup;
	setup.host = true;
	setup.nick = "Hosty";
	setup.transport = transport;
	setup.port = 0;
	setup.loopbackOnly = true;
	setup.maxPlayers = 4;
	setup.title = "Test Game";
	setup.inputDelay = 1;
	return setup;
}

Setup GuestSetup(const Runner& host, const std::string& nick) {
	Setup setup;
	setup.host = false;
	setup.nick = nick;
	setup.transport = host.setup.transport;
	setup.address = Address(host);
	memcpy(setup.romSha, host.setup.romSha, sizeof(setup.romSha));
	setup.allowStateTransfer = true;
	setup.inputDelay = 1;
	return setup;
}

bool WaitLobby(Runner& host, int players, int spectators, unsigned ms = 20000) {
	return WaitFor([&] {
		const LobbyInfo lobby = host.session.GetLobby();
		return lobby.players == players && lobby.spectators == spectators && host.session.CanStart();
	}, ms);
}

bool WaitJoined(Runner& guest, unsigned ms = 20000) {
	return WaitFor([&] {
		const Phase phase = guest.session.GetPhase();
		return phase == Phase::Lobby || phase == Phase::Running || phase == Phase::Ended;
	}, ms) && guest.session.GetPhase() != Phase::Ended;
}

bool WaitEnded(Runner& guest, unsigned ms = 20000) {
	return WaitFor([&] { return guest.session.GetPhase() == Phase::Ended; }, ms);
}

// Runs every peer until each one reported `frames` confirmed frames.
bool RunUntil(Runners& peers, uint32_t frames, unsigned ms = 60000) {
	for (size_t i = 0; i < peers.size(); ++i) if (!peers[i]->thread.joinable()) peers[i]->Start();
	return WaitFor([&] {
		for (size_t i = 0; i < peers.size(); ++i) {
			if (peers[i]->done) return true;
			if (peers[i]->reported < frames) return false;
		}
		return true;
	}, ms);
}

void StopAll(Runners& peers) {
	for (size_t i = 0; i < peers.size(); ++i) peers[i]->stop = true;
	for (size_t i = 0; i < peers.size(); ++i) peers[i]->Join();
	for (size_t i = peers.size(); i-- > 0;) peers[i]->session.Close();
}

// Every peer agrees on the emulator hash of every frame they all confirmed.
void CheckSync(Runners& peers, uint32_t frames) {
	for (size_t i = 0; i < peers.size(); ++i) {
		Runner& peer = *peers[i];
		CHECK(peer.failure.empty(), "%s failed: %s", peer.name.c_str(), peer.failure.c_str());
		CHECK(peer.reported >= frames, "%s reported %u of %u frames (%s)", peer.name.c_str(), peer.reported.load(), frames,
		      peer.session.Error().c_str());
	}
	Runner& host = *peers[0];
	for (size_t i = 1; i < peers.size(); ++i) {
		Runner& peer = *peers[i];
		std::lock_guard<std::mutex> a(host.lock);
		std::lock_guard<std::mutex> b(peer.lock);
		size_t compared = 0, mismatched = 0;
		uint32_t first = 0;
		for (std::map<uint32_t, uint64_t>::const_iterator it = peer.finalHash.begin(); it != peer.finalHash.end(); ++it) {
			std::map<uint32_t, uint64_t>::const_iterator other = host.finalHash.find(it->first);
			if (other == host.finalHash.end()) continue;
			++compared;
			if (other->second != it->second && !mismatched++) first = it->first;
		}
		CHECK(compared + 5 >= frames - peer.info.startFrame, "%s compared only %u frames", peer.name.c_str(), static_cast<unsigned>(compared));
		CHECK(!mismatched, "%s desynced at frame %u (%u frames differ)", peer.name.c_str(), first, static_cast<unsigned>(mismatched));
	}
}

void CheckChat(Runners& peers) {
	Runner& host = *peers[0];
	for (size_t i = 1; i < peers.size(); ++i) {
		Runner& peer = *peers[i];
		std::lock_guard<std::mutex> a(host.lock);
		std::lock_guard<std::mutex> b(peer.lock);
		std::vector<std::string> expected;
		for (size_t j = 0; j < host.chatLog.size(); ++j) {
			const uint32_t frame = static_cast<uint32_t>(strtoul(host.chatLog[j].c_str(), NULL, 10));
			if (frame >= peer.info.startFrame && frame < peer.reported) expected.push_back(host.chatLog[j]);
		}
		std::vector<std::string> got;
		for (size_t j = 0; j < peer.chatLog.size(); ++j) {
			const uint32_t frame = static_cast<uint32_t>(strtoul(peer.chatLog[j].c_str(), NULL, 10));
			if (frame < host.reported) got.push_back(peer.chatLog[j]);
		}
		CHECK(expected == got, "%s chat log differs (%u vs %u lines)", peer.name.c_str(), static_cast<unsigned>(got.size()),
		      static_cast<unsigned>(expected.size()));
	}
}

unsigned TotalRollbacks(Runners& peers) {
	unsigned total = 0;
	for (size_t i = 0; i < peers.size(); ++i) total += peers[i]->controller.Rollbacks();
	return total;
}

// ------------------------------------------------------------------ certificates

bool MakeCertificate(const char* commonName, std::string& certificatePem, std::string& keyPem) {
	WC_RNG rng;
	if (wc_InitRng(&rng) != 0) return false;
	ecc_key key;
	bool ok = false;
	unsigned char der[4096], pem[8192];
	if (wc_ecc_init(&key) == 0) {
		Cert cert;
		if (wc_ecc_make_key_ex(&rng, 32, &key, ECC_SECP256R1) == 0 && wc_InitCert(&cert) == 0) {
			strncpy(cert.subject.commonName, commonName, CTC_NAME_SIZE - 1);
			strncpy(cert.subject.org, "Snes9x++ tests", CTC_NAME_SIZE - 1);
			cert.isCA = 1;
			cert.sigType = CTC_SHA256wECDSA;
			cert.daysValid = 30;
			int size = wc_MakeCert_ex(&cert, der, sizeof(der), ECC_TYPE, &key, &rng);
			if (size > 0) size = wc_SignCert_ex(cert.bodySz, cert.sigType, der, sizeof(der), ECC_TYPE, &key, &rng);
			int pemSize = size > 0 ? wc_DerToPem(der, static_cast<word32>(size), pem, sizeof(pem), CERT_TYPE) : -1;
			if (pemSize > 0) {
				certificatePem.assign(reinterpret_cast<char*>(pem), static_cast<size_t>(pemSize));
				size = wc_EccKeyToDer(&key, der, sizeof(der));
				pemSize = size > 0 ? wc_DerToPem(der, static_cast<word32>(size), pem, sizeof(pem), ECC_PRIVATEKEY_TYPE) : -1;
				if (pemSize > 0) {
					keyPem.assign(reinterpret_cast<char*>(pem), static_cast<size_t>(pemSize));
					ok = true;
				}
			}
		}
		wc_ecc_free(&key);
	}
	wc_FreeRng(&rng);
	return ok;
}

bool WriteFile(const std::string& path, const std::string& text) {
	FILE* file = fopen(path.c_str(), "wb");
	if (!file) return false;
	const bool ok = fwrite(text.data(), 1, text.size(), file) == text.size();
	fclose(file);
	return ok;
}

// ------------------------------------------------------------------ fake ZBattle II directory

class FakeDirectory {
public:
	FakeDirectory() : listener_(kNoSocket), port_(0), stop_(false), lastCount_(0), probes_(0) {}
	~FakeDirectory() { Stop(); }

	bool Start(bool tls, const std::string& certificateFile, const std::string& keyFile) {
		tls_ = tls;
		if (tls) {
			std::string error;
			if (!identity_.LoadPem(certificateFile, keyFile, error)) { Note("  directory identity: %s\n", error.c_str()); return false; }
		}
		std::string error;
		listener_ = sock::ListenTcp(0, true, error);
		sock::Address local;
		if (listener_ == kNoSocket || !sock::LocalAddress(listener_, local)) return false;
		port_ = local.port;
		thread_ = std::thread(&FakeDirectory::Serve, this);
		return true;
	}
	void Stop() {
		stop_ = true;
		if (thread_.joinable()) thread_.join();
		sock::Close(listener_);
		listener_ = kNoSocket;
	}
	uint16_t Port() const { return port_; }
	int LastCount() const { return lastCount_; }
	int Probes() const { return probes_; }
	int ForeignAnswers() const { return foreignAnswers_; }
	std::string LastHost() { std::lock_guard<std::mutex> guard(lock_); return lastHost_; }

private:
	struct Game { std::string row; };

	void Serve() {
		std::vector<std::thread> workers;
		while (!stop_) {
			sock::PollSet poll;
			poll.Add(listener_, true, false);
			poll.Wait(50);
			sock::Address remote;
			const SocketHandle socket = sock::Accept(listener_, &remote);
			if (socket == kNoSocket) continue;
			workers.push_back(std::thread(&FakeDirectory::Handle, this, socket, remote));
		}
		for (size_t i = 0; i < workers.size(); ++i) workers[i].join();
	}

	void Handle(SocketHandle socket, sock::Address remote) {
		std::unique_ptr<Link> link(new TcpLink(socket, remote, false));
		if (tls_) {
			std::string error;
			TlsOptions options;
			options.peerAddress = remote;
			std::unique_ptr<TlsLink> secure = TlsServer(std::move(link), identity_, options, error);
			if (!secure || !dir::WaitReady(*secure, 5000, &stop_)) return;
			link.reset(secure.release());
		}
		std::string line;
		if (!dir::ReadLine(*link, line, 5000, &stop_)) return;
		std::vector<std::string> fields;
		size_t start = 0;
		for (;;) {
			const size_t end = line.find('\t', start);
			fields.push_back(line.substr(start, end == std::string::npos ? std::string::npos : end - start));
			if (end == std::string::npos) break;
			start = end + 1;
		}
		const std::string& verb = fields[0];
		if (verb == "S9LIST1" && fields.size() == 1) {
			std::string rows;
			{
				std::lock_guard<std::mutex> guard(lock_);
				for (std::map<std::string, std::string>::const_iterator it = games_.begin(); it != games_.end(); ++it) rows += it->second + "\n";
			}
			dir::WriteAll(*link, rows + "END\n", 2000, NULL);
			return;
		}
		// S9HOST1 port limit transport encryption force fingerprint version title nick (ZBattle II src/fceuxk.rs).
		// A plain directory accepts neither an encryption level nor a fingerprint.
		if (verb != "S9HOST1" || fields.size() != 10 || (fields[3] != "tcp" && fields[3] != "udp") ||
		    (!tls_ && (fields[4] != "0" || fields[6] != "-")) || (fields[4] != "0" && fields[6].size() != 64)) {
			dir::WriteAll(*link, "ERR\n", 2000, NULL);
			return;
		}
		const bool udp = fields[3] == "udp";
		const uint16_t gamePort = static_cast<uint16_t>(atoi(fields[1].c_str()));
		const char proof[] = "00112233445566778899aabbccddeeff";
		const char cookie[] = "ffeeddccbbaa99887766554433221100";
		std::string verify = std::string("VERIFY\t") + proof + (udp ? std::string("\t") + cookie : std::string()) + "\n";
		dir::WriteAll(*link, verify, 2000, NULL);
		const std::string expected = std::string("S9PROOF1\t") + proof + "\n";
		bool verified = false;
		sock::Address game = remote;
		game.port = gamePort;
		if (udp) {
			std::string error;
			const SocketHandle probe = sock::OpenUdp(0, true, error);
			// VirtuaNES-K's check first: an Snes9x++ host must not answer it.
			const std::string foreign = std::string("VNPROBE\t") + cookie + "\n";
			const std::string request = std::string("S9PROBE1\t") + cookie + "\n";
			for (int attempt = 0; attempt < 6 && !verified; ++attempt) {
				const std::string& sent = attempt ? request : foreign;
				sock::SendTo(probe, sent.data(), sent.size(), game);
				sock::PollSet poll;
				poll.Add(probe, true, false);
				poll.Wait(250);
				char reply[64];
				sock::Address from;
				const int size = sock::ReceiveFrom(probe, reply, sizeof(reply), from);
				if (size > 0 && !attempt) ++foreignAnswers_;
				if (size > 0 && attempt && std::string(reply, static_cast<size_t>(size)) == expected) verified = true;
			}
			sock::Close(probe);
		} else {
			const SocketHandle probe = sock::ConnectTcp(game);
			TcpLink callback(probe, game, true);
			std::string reply;
			if (dir::WaitReady(callback, 2000, NULL) && dir::WriteAll(callback, "S9PROBE1\n", 2000, NULL) &&
			    dir::ReadLine(callback, reply, 2000, NULL, 64))
				verified = reply + "\n" == expected;
		}
		if (verified) ++probes_;
		if (!verified) { dir::WriteAll(*link, "ERR_PORT\n", 2000, NULL); return; }
		const std::string address = game.ToString();
		// GAME address players limit transport encryption force fingerprint version title nick
		std::string row = "GAME\t" + address + "\t1";
		for (size_t i = 2; i < fields.size(); ++i) row += "\t" + fields[i];
		{
			std::lock_guard<std::mutex> guard(lock_);
			games_[address] = row;
			lastHost_ = line;
		}
		dir::WriteAll(*link, "OK\n", 2000, NULL);
		while (!stop_) {
			if (!dir::ReadLine(*link, line, 200, &stop_)) {
				if (link->Broken()) break;
				continue;
			}
			if (line.compare(0, 6, "COUNT\t") == 0) {
				lastCount_ = atoi(line.c_str() + 6);
				std::lock_guard<std::mutex> guard(lock_);
				std::string& stored = games_[address];
				const size_t first = stored.find('\t', 5) + 1;
				stored.replace(first, 1, line.substr(6, 1));
			} else if (line != "PING") break;
			dir::WriteAll(*link, "OK\n", 2000, NULL);
		}
		std::lock_guard<std::mutex> guard(lock_);
		games_.erase(address);
	}

	bool tls_ = false;
	TlsIdentity identity_;
	SocketHandle listener_;
	uint16_t port_;
	std::thread thread_;
	std::atomic<bool> stop_;
	std::atomic<int> lastCount_, probes_;
	std::atomic<int> foreignAnswers_{0};
	std::mutex lock_;
	std::map<std::string, std::string> games_;
	std::string lastHost_;
};

// ------------------------------------------------------------------ scenarios

struct GameOptions {
	GameOptions() : transport(Transport::Tcp), rollback(false), guests(1), spectators(0), level(Encryption::None),
		frames(240), delay(1), chat(false), transfers(false), lossy(false) {}
	Transport transport;
	bool rollback;
	int guests, spectators;
	Encryption level;
	uint32_t frames;
	int delay;
	bool chat, transfers, lossy;
};

void RunGame(const GameOptions& options) {
	if (options.lossy) {
		UdpEndpoint::Faults faults;
		faults.loss = 8;
		faults.duplicate = 5;
		faults.reorder = 10;
		faults.seed = 7;
		UdpEndpoint::SetTestFaults(faults);
	}
	Runners peers;
	peers.push_back(std::unique_ptr<Runner>(new Runner("host")));
	Runner& host = *peers[0];
	host.setup = HostSetup(options.transport);
	host.setup.rollback = options.rollback;
	host.setup.inputDelay = options.delay;
	host.setup.allowSpectators = options.spectators > 0;
	host.setup.encryption.level = options.level;
	host.setup.allowStateTransfer = true;
	const Bytes rom = Text(std::string("NES\x1a") + std::string(40000, 'r'));
	RomIdentity(&rom[0], rom.size(), host.setup.romSha);
	if (options.transfers) {
		host.setup.allowRomTransfer = true;
		host.setup.rom = rom;
	}
	CHECK(host.Begin(), "host begin: %s", host.session.Error().c_str());
	for (int i = 0; i < options.guests + options.spectators; ++i) {
		const bool spectator = i >= options.guests;
		char name[16];
		snprintf(name, sizeof(name), spectator ? "watcher%d" : "guest%d", i + 1);
		peers.push_back(std::unique_ptr<Runner>(new Runner(name)));
		Runner& guest = *peers.back();
		guest.setup = GuestSetup(host, name);
		guest.setup.spectate = spectator;
		guest.setup.inputDelay = options.delay;
		// ROM transfer needs every side to enable it, including guests that have the ROM.
		if (options.transfers) guest.setup.allowRomTransfer = true;
		if (options.transfers && i == 0) memset(guest.setup.romSha, 0, sizeof(guest.setup.romSha));
		if (options.transfers && i == 1) {
			memset(guest.setup.romSha, 7, sizeof(guest.setup.romSha));
			guest.setup.findRom = [](const uint8_t*, std::string& path) { path = "roms/found.sfc"; return true; };
		}
		CHECK(guest.Begin(), "%s begin: %s", name, guest.session.Error().c_str());
		CHECK(WaitJoined(guest), "%s join: %s", name, guest.session.Error().c_str());
		if (options.chat && !spectator) guest.chats.push_back(std::make_pair(40u + 7u * i, std::string("hi from ") + name));
	}
	CHECK(WaitLobby(host, 1 + options.guests, options.spectators), "lobby never filled: %d players", host.session.GetLobby().players);
	if (options.chat) {
		host.chats.push_back(std::make_pair(33u, std::string("host says hi")));
		host.session.SendChat("lobby hello");
		CHECK(WaitFor([&] {
			Event event;
			while (peers[1]->session.PollEvent(event))
				if (event.type == EventType::LobbyChat && event.text == "Hosty: lobby hello") return true;
			return false;
		}, 5000), "guest did not see lobby chat");
	}
	StartData data;
	data.settings = Text("settings-blob");
	data.save = Text(std::string(8192, 's'));
	CHECK(host.session.StartGame(data), "start game refused");
	const bool ran = RunUntil(peers, options.frames);
	CHECK(ran, "game did not reach %u frames", options.frames);
	StopAll(peers);
	CheckSync(peers, options.frames);
	// A peer-to-peer hash comparison alone misses identical truncation on
	// every peer. Check both bytes of every controller on the wire.
	for (const auto& peer : peers) {
		for (int slot = 0; slot <= options.guests; ++slot) {
			uint16_t buttons = peer->confirmedButtons[slot];
			CHECK((buttons & 0xff00) && (buttons & 0xff), "%s lost pad bits for P%d", peer->name.c_str(), slot + 1);
		}
	}
	if (options.chat) CheckChat(peers);
	for (size_t i = 1; i < peers.size(); ++i) {
		Runner& guest = *peers[i];
		CHECK(guest.info.settings == data.settings, "%s settings blob", guest.name.c_str());
		CHECK(guest.info.save == data.save, "%s battery save", guest.name.c_str());
		CHECK(guest.info.names[0] == "Hosty", "%s host nick '%s'", guest.name.c_str(), guest.info.names[0].c_str());
		for (int p = 1; p <= options.guests; ++p) {
			char expected[16];
			snprintf(expected, sizeof(expected), "guest%d", p);
			CHECK(guest.info.names[p] == expected, "%s name[%d] '%s'", guest.name.c_str(), p, guest.info.names[p].c_str());
		}
		CHECK(guest.info.encryption == options.level, "%s encryption %d", guest.name.c_str(), static_cast<int>(guest.info.encryption));
		CHECK(guest.info.spectator == (static_cast<int>(i) > options.guests), "%s spectator flag", guest.name.c_str());
		CHECK(guest.info.players == 1 + options.guests, "%s players %d", guest.name.c_str(), guest.info.players);
	}
	if (options.transfers) {
		CHECK(peers[1]->info.rom == rom, "ROM transfer to guest1 (%u bytes)", static_cast<unsigned>(peers[1]->info.rom.size()));
		if (peers.size() > 2) {
			CHECK(peers[2]->info.rom.empty() && peers[2]->info.localRomPath == "roms/found.sfc", "guest2 local ROM '%s'",
			      peers[2]->info.localRomPath.c_str());
		}
	}
	if (options.rollback) {
		const unsigned rollbacks = TotalRollbacks(peers);
		Note("    rollbacks %u, resimulated %u frames on the host\n", rollbacks, peers[0]->controller.ResimulatedFrames());
		CHECK(rollbacks > 0, "no rollback happened");
	}
	if (options.lossy) UdpEndpoint::SetTestFaults(UdpEndpoint::Faults());
}

void TestGames() {
	struct Case { const char* name; GameOptions options; };
	std::vector<Case> cases;
	GameOptions o;
	o.guests = 3; o.spectators = 1; o.chat = true; o.transfers = true;
	cases.push_back({ "tcp delay 4 players + spectator, chat, transfers", o });
	o = GameOptions(); o.rollback = true; o.delay = 0; o.guests = 2; o.spectators = 1; o.chat = true;
	cases.push_back({ "tcp rollback 3 players + spectator", o });
	o = GameOptions(); o.transport = Transport::Udp; o.guests = 2; o.spectators = 1; o.lossy = true; o.chat = true; o.transfers = true;
	cases.push_back({ "udp delay lossy 3 players + spectator, transfers", o });
	o = GameOptions(); o.transport = Transport::Udp; o.rollback = true; o.delay = 0; o.guests = 3; o.lossy = true;
	cases.push_back({ "udp rollback lossy 4 players", o });
	for (int t = 0; t < 2; ++t)
		for (int level = 0; level < 3; ++level) {
			o = GameOptions();
			o.transport = t ? Transport::Udp : Transport::Tcp;
			o.level = static_cast<Encryption>(level);
			o.rollback = level == 1;
			o.delay = o.rollback ? 0 : 1;
			o.frames = 150;
			o.spectators = level == 2 ? 1 : 0;
			static char names[6][64];
			snprintf(names[t * 3 + level], sizeof(names[0]), "%s encryption %s", t ? "udp" : "tcp", EncryptionName(o.level));
			cases.push_back({ names[t * 3 + level], o });
		}
	o = GameOptions();
	o.transport = Transport::Udp;
	o.level = Encryption::Data;
	o.lossy = true;
	o.transfers = true;
	o.spectators = 1;
	o.delay = 3;
	o.frames = 120;
	cases.push_back({ "udp Data pairing, lossy transfer and spectator", o });
	for (size_t i = 0; i < cases.size(); ++i) {
		currentTest = cases[i].name;
		const uint64_t started = util::NowMs();
		Note("- %s\n", cases[i].name);
		RunGame(cases[i].options);
		Note("    %.1f s\n", (util::NowMs() - started) / 1000.0);
	}
}

// Lobby only: connections, security reports, policies.
struct Lobby {
	Runner host;
	std::vector<std::unique_ptr<Runner> > guests;
	Lobby() : host("host") {}
	~Lobby() {
		for (size_t i = guests.size(); i-- > 0;) guests[i]->session.Close();
		host.session.Close();
	}
	Runner& Add(const std::string& nick) {
		guests.push_back(std::unique_ptr<Runner>(new Runner(nick)));
		guests.back()->setup = GuestSetup(host, nick);
		return *guests.back();
	}
};

std::string HostSecurity(Runner& host, size_t index = 0) {
	const LobbyInfo lobby = host.session.GetLobby();
	return index < lobby.connections.size() ? lobby.connections[index].security : std::string("<none>");
}

std::string GuestSecurity(Runner& guest) {
	std::string security;
	WaitFor([&] {
		const LobbyInfo lobby = guest.session.GetLobby();
		if (lobby.connections.empty()) return false;
		security = lobby.connections[0].security;
		return true;
	}, 3000);
	return security;
}

void TestEncryptionPolicies() {
	for (int t = 0; t < 2; ++t) {
		const Transport transport = t ? Transport::Udp : Transport::Tcp;
		const char* label = t ? "udp" : "tcp";
		{
			currentTest = std::string(label) + " preferred cipher and group";
			Note("- %s\n", currentTest.c_str());
			Lobby lobby;
			lobby.host.setup = HostSetup(transport);
			lobby.host.setup.encryption.ciphers[kChaCha20Poly1305] = Choice::Prefer;
			CHECK(lobby.host.Begin(), "host begin");
			Runner& guest = lobby.Add("guest");
			for (int g = 0; g < kGroupCount; ++g) guest.setup.encryption.groups[g] = g == kX25519 ? Choice::Allow : Choice::Disallow;
			CHECK(guest.Begin() && WaitJoined(guest), "join: %s", guest.session.Error().c_str());
			const std::string security = GuestSecurity(guest);
			Note("    guest sees: %s\n", security.c_str());
			CHECK(Contains(security, "CHACHA20"), "cipher: %s", security.c_str());
			CHECK((Contains(security, "X25519") || Contains(security, "x25519")) && !Contains(security, "MLKEM"), "group: %s", security.c_str());
			CHECK(Contains(security, t ? "DTLS" : "TLS"), "version: %s", security.c_str());
		}
		{
			currentTest = std::string(label) + " default hybrid group";
			Note("- %s\n", currentTest.c_str());
			Lobby lobby;
			lobby.host.setup = HostSetup(transport);
			CHECK(lobby.host.Begin(), "host begin");
			Runner& guest = lobby.Add("guest");
			CHECK(guest.Begin() && WaitJoined(guest), "join: %s", guest.session.Error().c_str());
			const std::string security = GuestSecurity(guest);
			Note("    guest sees: %s\n", security.c_str());
			CHECK(Contains(security, "MLKEM768") && Contains(security, "AES128"), "default ranking: %s", security.c_str());
			CHECK(WaitFor([&] { return Contains(HostSecurity(lobby.host), "TLS"); }, 3000), "host report: %s", HostSecurity(lobby.host).c_str());
		}
		{
			currentTest = std::string(label) + " no common cipher";
			Note("- %s\n", currentTest.c_str());
			Lobby lobby;
			lobby.host.setup = HostSetup(transport);
			lobby.host.setup.encryption.ciphers[kAes256Gcm] = Choice::Disallow;
			lobby.host.setup.encryption.ciphers[kChaCha20Poly1305] = Choice::Disallow;
			CHECK(lobby.host.Begin(), "host begin");
			Runner& guest = lobby.Add("guest");
			guest.setup.encryption.ciphers[kAes128Gcm] = Choice::Disallow;
			guest.setup.encryption.ciphers[kChaCha20Poly1305] = Choice::Disallow;
			CHECK(guest.Begin(), "guest begin");
			CHECK(WaitEnded(guest), "guest should fail");
			Note("    guest error: %s\n", guest.session.Error().c_str());
			CHECK(Contains(guest.session.Error(), "encrypted connection"), "error: %s", guest.session.Error().c_str());
		}
	}
}

void TestForceEncryption() {
	{
		currentTest = "host forces All, guest forces Data";
		Note("- %s\n", currentTest.c_str());
		Lobby lobby;
		lobby.host.setup = HostSetup(Transport::Tcp);
		lobby.host.setup.encryption.level = Encryption::All;
		lobby.host.setup.encryption.force = true;
		CHECK(lobby.host.Begin(), "host begin");
		Runner& guest = lobby.Add("guest");
		guest.setup.encryption.level = Encryption::Data;
		guest.setup.encryption.force = true;
		CHECK(guest.Begin() && WaitEnded(guest), "guest should be refused");
		CHECK(Contains(guest.session.Error(), "forced encryption level conflicts"), "error: %s", guest.session.Error().c_str());
	}
	{
		currentTest = "guest forces None against host forcing Data";
		Note("- %s\n", currentTest.c_str());
		Lobby lobby;
		lobby.host.setup = HostSetup(Transport::Udp);
		lobby.host.setup.encryption.level = Encryption::Data;
		lobby.host.setup.encryption.force = true;
		CHECK(lobby.host.Begin(), "host begin");
		Runner& guest = lobby.Add("guest");
		guest.setup.encryption.level = Encryption::None;
		guest.setup.encryption.force = true;
		CHECK(guest.Begin() && WaitEnded(guest), "guest should be refused");
		CHECK(Contains(guest.session.Error(), "forced encryption level conflicts"), "error: %s", guest.session.Error().c_str());
	}
	{
		currentTest = "guest force decides, conflicting second guest refused";
		Note("- %s\n", currentTest.c_str());
		Lobby lobby;
		lobby.host.setup = HostSetup(Transport::Tcp);
		CHECK(lobby.host.Begin(), "host begin");
		Runner& first = lobby.Add("first");
		first.setup.encryption.level = Encryption::All;
		first.setup.encryption.force = true;
		CHECK(first.Begin() && WaitJoined(first), "first join: %s", first.session.Error().c_str());
		CHECK(WaitFor([&] {
			const LobbyInfo info = lobby.host.session.GetLobby();
			return info.encryption == Encryption::All && info.forcedByPeer;
		}, 3000), "host level should follow the forcing guest");
		Runner& second = lobby.Add("second");
		second.setup.encryption.level = Encryption::Data;
		second.setup.encryption.force = true;
		CHECK(second.Begin() && WaitEnded(second), "second guest should be refused");
		CHECK(Contains(second.session.Error(), "conflicts"), "error: %s", second.session.Error().c_str());
		Runner& third = lobby.Add("third");
		CHECK(third.Begin() && WaitJoined(third), "unforced guest join: %s", third.session.Error().c_str());
		CHECK(WaitLobby(lobby.host, 3, 0), "lobby");
		CHECK(lobby.host.session.StartGame(StartData()), "start");
		StartInfo info;
		CHECK(WaitFor([&] { return third.session.TakeStartInfo(info); }, 10000), "third started: %s", third.session.Error().c_str());
		CHECK(info.encryption == Encryption::All, "game level %d", static_cast<int>(info.encryption));
		const std::string security = GuestSecurity(third);
		CHECK(Contains(security, "TLS") && !Contains(security, "plaintext gameplay"), "All report: %s", security.c_str());
	}
	{
		currentTest = "running game locks the level for late joins";
		Note("- %s\n", currentTest.c_str());
		Runners peers;
		peers.push_back(std::unique_ptr<Runner>(new Runner("host")));
		Runner& host = *peers[0];
		host.setup = HostSetup(Transport::Tcp);
		host.setup.allowLateJoin = true;
		CHECK(host.Begin(), "host begin");
		peers.push_back(std::unique_ptr<Runner>(new Runner("guest1")));
		peers[1]->setup = GuestSetup(host, "guest1");
		CHECK(peers[1]->Begin() && WaitJoined(*peers[1]), "guest1");
		CHECK(WaitLobby(host, 2, 0), "lobby");
		CHECK(host.session.StartGame(StartData()), "start");
		CHECK(RunUntil(peers, 30), "run");
		Runner late("late");
		late.setup = GuestSetup(host, "late");
		late.setup.encryption.level = Encryption::All;
		late.setup.encryption.force = true;
		CHECK(late.Begin() && WaitEnded(late), "late forcing guest should be refused");
		CHECK(Contains(late.session.Error(), "conflicts"), "error: %s", late.session.Error().c_str());
		StopAll(peers);
	}
}

void TestCertificates(const std::string& certificateFile, const std::string& keyFile) {
	{
		currentTest = "custom certificate trust prompt";
		Note("- %s\n", currentTest.c_str());
		Lobby lobby;
		lobby.host.setup = HostSetup(Transport::Tcp);
		lobby.host.setup.encryption.certificateFile = certificateFile;
		lobby.host.setup.encryption.privateKeyFile = keyFile;
		CHECK(lobby.host.Begin(), "host begin: %s", lobby.host.session.Error().c_str());
		const std::string fingerprint = lobby.host.session.GetLobby().hostFingerprint;
		CHECK(fingerprint.size() == 64 && !lobby.host.session.GetLobby().customCertificateFailed, "custom fingerprint '%s'", fingerprint.c_str());
		Runner& guest = lobby.Add("guest");
		CHECK(guest.Begin(), "guest begin");
		bool prompted = WaitFor([&] {
			Event event;
			while (guest.session.PollEvent(event)) if (event.type == EventType::TrustPrompt) return true;
			return false;
		}, 8000);
		CHECK(prompted, "no trust prompt: %s", guest.session.Error().c_str());
		CHECK(guest.session.GetLobby().pendingFingerprint == fingerprint, "pending fingerprint '%s' (phase %d, %s)", guest.session.GetLobby().pendingFingerprint.c_str(), static_cast<int>(guest.session.GetPhase()), guest.session.Error().c_str());
		guest.session.ConfirmFingerprint(true);
		CHECK(WaitJoined(guest), "join after trust: %s", guest.session.Error().c_str());
		CHECK(guest.session.GetLobby().hostFingerprint == fingerprint, "guest fingerprint");
		Runner& declined = lobby.Add("declined");
		CHECK(declined.Begin(), "declined begin");
		CHECK(WaitFor([&] { return !declined.session.GetLobby().pendingFingerprint.empty(); }, 8000), "second prompt");
		declined.session.ConfirmFingerprint(false);
		CHECK(WaitEnded(declined) && Contains(declined.session.Error(), "declined"), "decline: %s", declined.session.Error().c_str());
	}
	{
		currentTest = "unusable custom certificate falls back";
		Note("- %s\n", currentTest.c_str());
		Lobby lobby;
		lobby.host.setup = HostSetup(Transport::Udp);
		lobby.host.setup.encryption.certificateFile = "missing-certificate.pem";
		CHECK(lobby.host.Begin(), "host begin: %s", lobby.host.session.Error().c_str());
		CHECK(lobby.host.session.GetLobby().customCertificateFailed, "fallback flag");
		Event event;
		bool fallback = false;
		while (lobby.host.session.PollEvent(event)) fallback = fallback || event.type == EventType::CertificateFallback;
		CHECK(fallback, "fallback event");
		Runner& guest = lobby.Add("guest");
		CHECK(guest.Begin() && WaitJoined(guest), "join generated: %s", guest.session.Error().c_str());
		Runner other("strict");
		other.setup = HostSetup(Transport::Tcp);
		other.setup.encryption.certificateFile = "missing-certificate.pem";
		other.setup.encryption.fallbackToGeneratedCertificate = false;
		CHECK(!other.Begin() && Contains(other.session.Error(), "custom TLS certificate"), "no fallback: %s", other.session.Error().c_str());
	}
}

void TestTransfersRefused() {
	const Bytes rom = Text(std::string("NES\x1a") + std::string(1000, 'q'));
	{
		currentTest = "ROM transfer refused unless all enable it";
		Note("- %s\n", currentTest.c_str());
		for (int variant = 0; variant < 2; ++variant) {
			Lobby lobby;
			lobby.host.setup = HostSetup(Transport::Tcp);
			lobby.host.setup.rom = rom;
			RomIdentity(&rom[0], rom.size(), lobby.host.setup.romSha);
			lobby.host.setup.allowRomTransfer = variant == 1;
			CHECK(lobby.host.Begin(), "host");
			Runner& guest = lobby.Add("needy");
			memset(guest.setup.romSha, 0, sizeof(guest.setup.romSha));
			guest.setup.allowRomTransfer = variant == 0;
			CHECK(guest.Begin() && WaitEnded(guest), "variant %d should be refused", variant);
			CHECK(Contains(guest.session.Error(), "No matching ROM"), "variant %d: %s", variant, guest.session.Error().c_str());
		}
		Lobby lobby;
		lobby.host.setup = HostSetup(Transport::Tcp);
		lobby.host.setup.rom = rom;
		RomIdentity(&rom[0], rom.size(), lobby.host.setup.romSha);
		lobby.host.setup.allowRomTransfer = true;
		CHECK(lobby.host.Begin(), "host");
		Runner& holdout = lobby.Add("holdout");
		CHECK(holdout.Begin() && WaitJoined(holdout), "holdout joins with the ROM");
		Runner& needy = lobby.Add("needy");
		memset(needy.setup.romSha, 0, sizeof(needy.setup.romSha));
		needy.setup.allowRomTransfer = true;
		CHECK(needy.Begin() && WaitEnded(needy), "third party without ROM transfer blocks the transfer");
		CHECK(Contains(needy.session.Error(), "No matching ROM"), "error: %s", needy.session.Error().c_str());
		Lobby second;
		second.host.setup = lobby.host.setup;
		CHECK(second.host.Begin(), "host 2");
		Runner& needy2 = second.Add("needy2");
		memset(needy2.setup.romSha, 0, sizeof(needy2.setup.romSha));
		needy2.setup.allowRomTransfer = true;
		CHECK(needy2.Begin() && WaitJoined(needy2), "needy joins first: %s", needy2.session.Error().c_str());
		Runner& holdout2 = second.Add("holdout2");
		CHECK(holdout2.Begin() && WaitEnded(holdout2), "a later guest without ROM transfer is refused");
		CHECK(Contains(holdout2.session.Error(), "Another player needs a ROM transfer"), "error: %s", holdout2.session.Error().c_str());
	}
	{
		currentTest = "start from state requires state transfer";
		Note("- %s\n", currentTest.c_str());
		Lobby lobby;
		lobby.host.setup = HostSetup(Transport::Tcp);
		lobby.host.setup.startFromState = true;
		CHECK(lobby.host.Begin(), "host");
		Runner& guest = lobby.Add("nostate");
		guest.setup.allowStateTransfer = false;
		CHECK(guest.Begin() && WaitEnded(guest) && Contains(guest.session.Error(), "state transfer"), "error: %s", guest.session.Error().c_str());
	}
	{
		currentTest = "spectators disabled";
		Note("- %s\n", currentTest.c_str());
		Lobby lobby;
		lobby.host.setup = HostSetup(Transport::Tcp);
		lobby.host.setup.maxPlayers = 2;
		CHECK(lobby.host.Begin(), "host");
		Runner& watcher = lobby.Add("watcher");
		watcher.setup.spectate = true;
		CHECK(watcher.Begin() && WaitEnded(watcher) && Contains(watcher.session.Error(), "spectators"), "error: %s", watcher.session.Error().c_str());
		Runner& p2 = lobby.Add("p2");
		CHECK(p2.Begin() && WaitJoined(p2), "p2");
		Runner& p3 = lobby.Add("p3");
		CHECK(p3.Begin() && WaitEnded(p3) && Contains(p3.session.Error(), "full"), "error: %s", p3.session.Error().c_str());
	}
}

void TestStateFeatures() {
	currentTest = "start state, host state load, late join of a player and a spectator";
	Note("- %s\n", currentTest.c_str());
	for (int rollback = 0; rollback < 2; ++rollback) {
		Runners peers;
		peers.push_back(std::unique_ptr<Runner>(new Runner("host")));
		Runner& host = *peers[0];
		host.setup = HostSetup(rollback ? Transport::Udp : Transport::Tcp);
		host.setup.allowLateJoin = true;
		host.setup.allowSpectators = true;
		host.setup.allowStateTransfer = true;
		host.setup.startFromState = true;
		host.setup.maxPlayers = 3;
		host.setup.rollback = rollback != 0;
		host.setup.inputDelay = rollback ? 0 : 1;
		host.chats.push_back(std::make_pair(100u, std::string("after load")));
		CHECK(host.Begin(), "host");
		peers.push_back(std::unique_ptr<Runner>(new Runner("guest1")));
		peers[1]->setup = GuestSetup(host, "guest1");
		CHECK(peers[1]->Begin() && WaitJoined(*peers[1]), "guest1");
		CHECK(WaitLobby(host, 2, 0), "lobby");
		Emu custom;
		custom.hash = 42;
		custom.counter = 5000;
		StartData data;
		data.state = custom.Save();
		CHECK(host.session.StartGame(data), "start");
		Emu loaded;
		loaded.hash = 77;
		host.stateToLoad = loaded.Save();
		host.stateLoadAt = 90;
		CHECK(RunUntil(peers, 60), "first stretch");
		peers.push_back(std::unique_ptr<Runner>(new Runner("late2")));
		peers.back()->setup = GuestSetup(host, "late2");
		CHECK(peers.back()->Begin(), "late2 begin");
		CHECK(RunUntil(peers, 120), "after late2");
		peers.push_back(std::unique_ptr<Runner>(new Runner("watcher")));
		peers.back()->setup = GuestSetup(host, "watcher");
		CHECK(peers.back()->Begin(), "watcher begin (becomes a spectator because the game is full)");
		CHECK(RunUntil(peers, 200), "after watcher");
		StopAll(peers);
		CheckSync(peers, 200);
		CheckChat(peers);
		CHECK(peers[1]->info.state == data.state, "start state transferred");
		CHECK(peers[1]->hostLoads >= 2, "guest1 loaded start state and host state (%d)", peers[1]->hostLoads.load());
		CHECK(host.hostLoads >= 2, "host loaded start state and its own state load (%d)", host.hostLoads.load());
		CHECK(peers[2]->info.startFrame > 0 && peers[2]->info.selfSlot == 2, "late2 start %u slot %d", peers[2]->info.startFrame, peers[2]->info.selfSlot);
		CHECK(peers[2]->info.save == Text("late-join-save"), "late join battery save");
		CHECK(peers[2]->info.names[2] == "late2", "late2 nick");
		CHECK(peers[3]->info.spectator && peers[3]->info.startFrame > peers[2]->info.startFrame, "watcher spectator from frame %u", peers[3]->info.startFrame);
		const LobbyInfo lobby = host.session.GetLobby();
		(void)lobby;
	}
}

void TestDirectory(const std::string& certificatePem, const std::string& certificateFile, const std::string& keyFile) {
	{
		currentTest = "ZBattle II TLS directory, TCP game";
		Note("- %s\n", currentTest.c_str());
		FakeDirectory directory;
		CHECK(directory.Start(true, certificateFile, keyFile), "fake directory");
		char address[32];
		snprintf(address, sizeof(address), "localhost:%u", directory.Port());
		Lobby lobby;
		lobby.host.setup = HostSetup(Transport::Tcp);
		lobby.host.setup.port = 0;
		lobby.host.setup.encryption.level = Encryption::Data;
		lobby.host.setup.directory = address;
		lobby.host.setup.directoryTls = true;
		lobby.host.setup.directoryTrustPem = certificatePem;
		lobby.host.setup.title = "Contra";
		CHECK(lobby.host.Begin(), "host: %s", lobby.host.session.Error().c_str());
		const uint16_t gamePort = lobby.host.session.GetLobby().port;
		if (gamePort < 1024) Note("    note: game port %u below 1024\n", gamePort);
		CHECK(WaitFor([&] { return lobby.host.session.GetLobby().directoryStatus == "Listed"; }, 10000), "status '%s'",
		      lobby.host.session.GetLobby().directoryStatus.c_str());
		CHECK(Contains(directory.LastHost(), "S9HOST1\t") &&
		      Contains(directory.LastHost(), "\ttcp\t1\t0\t" + lobby.host.session.GetLobby().hostFingerprint + "\t" SNES9XPP_VERSION_STRING "\t"),
		      "registration: %s", directory.LastHost().c_str());
		{
			// VirtuaNES-K's port check gets no proof from an Snes9x++ host.
			sock::Address game;
			CHECK(sock::Resolve("127.0.0.1", gamePort, game), "resolve the game port");
			TcpLink probe(sock::ConnectTcp(game), game, true);
			std::string reply;
			CHECK(dir::WaitReady(probe, 2000, NULL) && dir::WriteAll(probe, "VNPROBE\n", 2000, NULL) &&
			      !dir::ReadLine(probe, reply, 1500, NULL, 64), "VNPROBE answered: %s", reply.c_str());
		}
		std::vector<ListedGame> games;
		std::string error;
		CHECK(ListGames(address, true, games, error, certificatePem), "list: %s", error.c_str());
		CHECK(games.size() == 1, "games %u", static_cast<unsigned>(games.size()));
		if (games.size() == 1) {
			const ListedGame& game = games[0];
			CHECK(game.title == "Contra" && game.nick == "Hosty" && game.maxPlayers == 4 && game.players == 1, "row %s/%s %d/%d",
			      game.title.c_str(), game.nick.c_str(), game.players, game.maxPlayers);
			CHECK(game.fingerprint == lobby.host.session.GetLobby().hostFingerprint, "fingerprint");
			CHECK(game.encryption == Encryption::Data && !game.forced && game.transport == Transport::Tcp, "fields");
			CHECK(game.version == SNES9XPP_VERSION_STRING, "version '%s'", game.version.c_str());
			Runner& guest = lobby.Add("lister");
			guest.setup.address = game.address;
			guest.setup.expectedFingerprint = game.fingerprint;
			CHECK(guest.Begin() && WaitJoined(guest), "join from listing: %s", guest.session.Error().c_str());
			CHECK(WaitFor([&] { return directory.LastCount() == 2; }, 8000), "COUNT 2 (got %d)", directory.LastCount());
			CHECK(ListGames(address, true, games, error, certificatePem) && games.size() == 1 && games[0].players == 2, "listed count");
			Runner& wrong = lobby.Add("wrong");
			wrong.setup.address = game.address;
			wrong.setup.expectedFingerprint = std::string(64, 'a');
			CHECK(wrong.Begin() && WaitEnded(wrong) && Contains(wrong.session.Error(), "ZBattle II listing"), "pin mismatch: %s",
			      wrong.session.Error().c_str());
		}
		std::vector<ListedGame> none;
		CHECK(!ListGames(address, true, none, error) , "untrusted directory certificate must fail");
		Note("    untrusted: %s\n", error.c_str());
		lobby.host.session.Close();
		CHECK(WaitFor([&] {
			std::vector<ListedGame> after;
			std::string e;
			return ListGames(address, true, after, e, certificatePem) && after.empty();
		}, 5000), "listing removed after close");
	}
	{
		currentTest = "ZBattle II plain directory, UDP game";
		Note("- %s\n", currentTest.c_str());
		FakeDirectory directory;
		CHECK(directory.Start(false, std::string(), std::string()), "fake directory");
		char address[32];
		snprintf(address, sizeof(address), "127.0.0.1:%u", directory.Port());
		Lobby lobby;
		lobby.host.setup = HostSetup(Transport::Udp);
		lobby.host.setup.directory = address;
		CHECK(lobby.host.Begin(), "host: %s", lobby.host.session.Error().c_str());
		CHECK(WaitFor([&] { return lobby.host.session.GetLobby().directoryStatus == "Listed"; }, 10000), "status '%s'",
		      lobby.host.session.GetLobby().directoryStatus.c_str());
		CHECK(Contains(directory.LastHost(), "S9HOST1\t") && Contains(directory.LastHost(), "\tudp\t0\t0\t-\t"),
		      "registration: %s", directory.LastHost().c_str());
		CHECK(directory.ForeignAnswers() == 0, "the host answered VirtuaNES-K's UDP port check");
		std::vector<ListedGame> games;
		std::string error;
		CHECK(ListGames(address, false, games, error) && games.size() == 1, "list: %s", error.c_str());
		if (!games.empty()) {
			CHECK(games[0].transport == Transport::Udp && games[0].fingerprint.empty(), "udp row");
			Runner& guest = lobby.Add("udp-lister");
			guest.setup.address = games[0].address;
			CHECK(guest.Begin() && WaitJoined(guest), "join: %s", guest.session.Error().c_str());
		}
		Runner bad("bad");
		bad.setup = HostSetup(Transport::Tcp);
		bad.setup.directory = address;
		bad.setup.encryption.level = Encryption::All;
		CHECK(!bad.Begin() && Contains(bad.session.Error(), "TLS directory"), "encrypted listing needs TLS: %s", bad.session.Error().c_str());
	}
	{
		currentTest = "snes9xpp:// join links";
		Note("- %s\n", currentTest.c_str());
		struct Case { const char* link; bool ok; const char* address; Transport transport; };
		static const Case cases[] = {
			{ "snes9xpp://203.0.113.5:4046", true, "203.0.113.5:4046", Transport::Tcp },
			{ "SNES9XPP://play.example.org:4046/", true, "play.example.org:4046", Transport::Tcp },
			{ "snes9xpp://203.0.113.5:4046?transport=udp", true, "203.0.113.5:4046", Transport::Udp },
			{ "snes9xpp://203.0.113.5:4046/?transport=tcp", true, "203.0.113.5:4046", Transport::Tcp },
			{ "snes9xpp://[2001:db8::1]:4046", true, "[2001:db8::1]:4046", Transport::Tcp },
			{ "snes9xpp://203.0.113.5", false, "", Transport::Tcp },
			{ "snes9xpp://203.0.113.5:80", false, "", Transport::Tcp },
			{ "snes9xpp://203.0.113.5:70000", false, "", Transport::Tcp },
			{ "snes9xpp://203.0.113.5:4046?transport=sctp", false, "", Transport::Tcp },
			{ "snes9xpp://bad host:4046", false, "", Transport::Tcp },
			{ "snes9xpp://evil\"host:4046", false, "", Transport::Tcp },
			{ "snes9xpp://user@host:4046", false, "", Transport::Tcp },
			{ "virtuanes://203.0.113.5:4046", false, "", Transport::Tcp },
		};
		for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
			std::string address, error;
			Transport transport = Transport::Tcp;
			const bool ok = ParseJoinLink(cases[i].link, address, transport, error);
			CHECK(ok == cases[i].ok && (!ok || (address == cases[i].address && transport == cases[i].transport)) && (ok || !error.empty()),
			      "%s -> %d '%s' %d (%s)", cases[i].link, ok, address.c_str(), static_cast<int>(transport), error.c_str());
		}
		CHECK(IsJoinLink("Snes9xPP://x") && !IsJoinLink("snes9xpp:") && !IsJoinLink("C:\\roms\\game.sfc") && !IsJoinLink(NULL), "IsJoinLink");
	}
}

void TestForeignPeers() {
	currentTest = "distinct protocol magic";
	Note("- %s\n", currentTest.c_str());
	Lobby lobby;
	lobby.host.setup = HostSetup(Transport::Tcp);
	CHECK(lobby.host.Begin(), "host");
	{
		// A VirtuaNES-K Hello gets VirtuaNES-K's "use the same version" Welcome.
		sock::Address address;
		sock::Resolve("127.0.0.1", lobby.host.session.GetLobby().port, address);
		TcpLink link(sock::ConnectTcp(address), address, true);
		CHECK(dir::WaitReady(link, 2000, NULL), "connect");
		Bytes hello;
		hello.push_back(1);
		util::Put32(hello, 38);
		util::PutBytes(hello, "VNK3", 4);
		hello.resize(5 + 38, 0);
		link.Write(&hello[0], hello.size());
		uint8_t reply[6] = { 0 };
		bool answered = false;
		const uint64_t start = util::NowMs();
		while (!answered && util::NowMs() - start < 3000) {
			link.Pump(util::NowMs());
			answered = link.Peek(reply, 6) == 6;
			util::SleepMs(5);
		}
		static const uint8_t expected[6] = { 2, 1, 0, 0, 0, 3 };
		CHECK(answered && !memcmp(reply, expected, 6), "VirtuaNES-K rejection");
	}
	{
		// A guest that reaches something else reports it clearly.
		std::string error;
		const SocketHandle listener = sock::ListenTcp(0, true, error);
		sock::Address local;
		sock::LocalAddress(listener, local);
		std::atomic<bool> stop(false);
		std::thread server([&] {
			while (!stop) {
				sock::PollSet poll;
				poll.Add(listener, true, false);
				poll.Wait(20);
				const SocketHandle socket = sock::Accept(listener, NULL);
				if (socket == kNoSocket) continue;
				TcpLink link(socket, local, false);
				link.Write("SSH-2.0-OpenSSH_9.6\r\n", 21);
				dir::WaitReady(link, 100, NULL);
				link.Pump(util::NowMs());
				util::SleepMs(300);
			}
		});
		Runner guest("lost");
		guest.setup.address = local.ToString();
		CHECK(guest.Begin() && WaitEnded(guest), "guest ends");
		CHECK(Contains(guest.session.Error(), "not running Snes9x++ netplay"), "error: %s", guest.session.Error().c_str());
		stop = true;
		server.join();
		sock::Close(listener);
	}
}

} // namespace

int main(int argc, char** argv) {
	const std::string only = argc > 1 ? argv[1] : "";
	if (!EncryptionAvailable()) {
		Note("wolfSSL is unavailable\n");
		return 2;
	}
	std::string certificatePem, keyPem;
	if (!MakeCertificate("localhost", certificatePem, keyPem)) {
		Note("could not create the test certificate\n");
		return 2;
	}
	const std::string certificateFile = "snes9xpp-net-test-cert.pem", keyFile = "snes9xpp-net-test-key.pem";
	WriteFile(certificateFile, certificatePem);
	WriteFile(keyFile, keyPem);
	const uint64_t started = util::NowMs();
	if (only.empty() || only == "games") TestGames();
	if (only.empty() || only == "policies") TestEncryptionPolicies();
	if (only.empty() || only == "force") TestForceEncryption();
	if (only.empty() || only == "certificates") TestCertificates(certificateFile, keyFile);
	if (only.empty() || only == "refusals") TestTransfersRefused();
	if (only.empty() || only == "state") TestStateFeatures();
	if (only.empty() || only == "directory") TestDirectory(certificatePem, certificateFile, keyFile);
	if (only.empty() || only == "foreign") TestForeignPeers();
	remove(certificateFile.c_str());
	remove(keyFile.c_str());
	Note("%d checks, %d failures, %.1f s\n", checks, failures, (util::NowMs() - started) / 1000.0);
	return failures ? 1 : 0;
}
