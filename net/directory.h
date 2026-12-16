// Snes9x++ native netplay: ZBattle II waiting-game directory client (internal).
// Copyright (C) 2026 the FCEUXK authors. GPL-2.0-or-later (see COPYING); GPL-3.0-or-later when
// linked with wolfSSL. Ported from VirtuaNES-K's KNet.cpp (Register, KListGames) by the same author.
//
// Protocol (ZBattle II, src/fceuxk.rs): one text line per command over TCP 7846 or TLS 7847.
// S9HOST1 publishes a game (port, player limit, tcp/udp, encryption level, force flag, certificate
// fingerprint or "-", Snes9x++ version, hex title, hex nickname); the directory answers VERIFY and
// checks the game port with S9PROBE1/S9PROOF1 over the game's transport, then OK. PING and
// COUNT keep the listing alive. S9LIST1 lists waiting Snes9x++ games. VirtuaNES-K's verbs and its
// VNPROBE check are not used, so the two emulators never see or claim each other's games.

#ifndef SNES9XPP_NET_DIRECTORY_H
#define SNES9XPP_NET_DIRECTORY_H

#include "net.h"
#include "socket.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace snes9xpp {
namespace net {

class UdpEndpoint;

namespace dir {

// Port-check words: the directory sends "S9PROBE1\n" on a TCP connection to the game port, or
// "S9PROBE1\t<cookie>\n" in a UDP datagram, and the host answers "S9PROOF1\t<proof>\n".
const char kProbeWord[] = "S9PROBE1";
const char kProofWord[] = "S9PROOF1";
enum { kTcpProbeSize = 9, kUdpProbeSize = 42 };
// Blocking helpers that pump a link until a condition holds. cancel may be null.
bool WaitReady(Link& link, unsigned timeoutMs, const std::atomic<bool>* cancel);
bool WriteAll(Link& link, const std::string& text, unsigned timeoutMs, const std::atomic<bool>* cancel);
// Reads one '\n'-terminated line (without the terminator).
bool ReadLine(Link& link, std::string& line, unsigned timeoutMs, const std::atomic<bool>* cancel, size_t limit = 1536);

// Connects to a directory ("host" or "host:port"). With tls, verifies the certificate chain against
// the system roots (plus trustPem) and the name.
std::unique_ptr<Link> Connect(const std::string& address, bool tls, const std::string& trustPem,
                              std::string& error, const std::atomic<bool>* cancel);

class Listing {
public:
	struct Params {
		Params() : tls(false), port(0), maxPlayers(2), level(Encryption::None), force(false), udp(false), udpEndpoint(NULL) {}
		std::string directory, trustPem;
		bool tls;
		uint16_t port;
		int maxPlayers;
		std::string title, nick;
		Encryption level;
		bool force;
		std::string fingerprint;
		bool udp;
		UdpEndpoint* udpEndpoint; // answers UDP probes; must outlive Stop()
	};
	Listing();
	~Listing();
	// Starts publishing on a worker thread. changed is called (on that thread) when Status changes.
	void Start(const Params& params, const std::function<void()>& changed);
	void Stop();
	void SetPlayers(int players) { players_ = players; }
	std::string Status() const;
	bool Running() const { return thread_.joinable(); }
	// The reply to a TCP "S9PROBE1\n" on the game port while a check is pending, else empty.
	std::string TcpProof() const;

private:
	void Run();
	void SetStatus(const std::string& status);
	Params params_;
	std::function<void()> changed_;
	std::thread thread_;
	std::atomic<bool> cancel_;
	std::atomic<int> players_;
	mutable std::mutex lock_;
	std::string status_, tcpProof_;
	Listing(const Listing&);
	Listing& operator=(const Listing&);
};

} // namespace dir
} // namespace net
} // namespace snes9xpp

#endif
