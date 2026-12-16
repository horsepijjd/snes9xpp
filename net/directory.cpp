// Snes9x++ native netplay: ZBattle II waiting-game directory client.
// Copyright (C) 2026 the FCEUXK authors. GPL-2.0-or-later (see COPYING); GPL-3.0-or-later when
// linked with wolfSSL. Ported from VirtuaNES-K's KNet.cpp (Register, KListGames) by the same author.

#include "directory.h"
#include "tls.h"
#include "udp.h"
#include "version.h"

#include <stdio.h>
#include <string.h>
#include <vector>

namespace snes9xpp {
namespace net {
namespace dir {

namespace {
bool Cancelled(const std::atomic<bool>* cancel) { return cancel && cancel->load(); }

// Pumps the link until done() holds, the link breaks, the time runs out or cancel is set.
template <typename Done>
bool PumpUntil(Link& link, unsigned timeoutMs, const std::atomic<bool>* cancel, Done done) {
	const uint64_t started = util::NowMs();
	for (;;) {
		const uint64_t now = util::NowMs();
		link.Pump(now);
		if (done()) return true;
		if (link.Broken() || Cancelled(cancel) || util::Elapsed(now, started) >= timeoutMs) return false;
		sock::PollSet poll;
		link.AddToPoll(poll);
		const uint64_t left = timeoutMs - util::Elapsed(now, started);
		poll.Wait(static_cast<int>(left < 50 ? left : 50));
	}
}

std::vector<std::string> Split(const std::string& line) {
	std::vector<std::string> fields;
	size_t start = 0;
	for (;;) {
		const size_t end = line.find('\t', start);
		fields.push_back(line.substr(start, end == std::string::npos ? std::string::npos : end - start));
		if (end == std::string::npos) break;
		start = end + 1;
	}
	return fields;
}

bool IsHex(const std::string& text, size_t size) {
	if (text.size() != size) return false;
	for (size_t i = 0; i < text.size(); ++i) {
		const char c = text[i];
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
	}
	return true;
}

std::string Lower(std::string text) {
	for (size_t i = 0; i < text.size(); ++i)
		if (text[i] >= 'A' && text[i] <= 'Z') text[i] = static_cast<char>(text[i] - 'A' + 'a');
	return text;
}
} // namespace

bool WaitReady(Link& link, unsigned timeoutMs, const std::atomic<bool>* cancel) {
	return PumpUntil(link, timeoutMs, cancel, [&] { return link.Ready(); });
}

bool WriteAll(Link& link, const std::string& text, unsigned timeoutMs, const std::atomic<bool>* cancel) {
	if (!link.Write(text.data(), text.size())) return false;
	return PumpUntil(link, timeoutMs, cancel, [&] { return link.PendingOutput() == 0; });
}

bool ReadLine(Link& link, std::string& line, unsigned timeoutMs, const std::atomic<bool>* cancel, size_t limit) {
	line.clear();
	bool complete = false, overflow = false;
	PumpUntil(link, timeoutMs, cancel, [&] {
		char c;
		while (!complete && !overflow && link.Read(&c, 1) == 1) {
			if (c == '\n') complete = true;
			else if (line.size() >= limit) overflow = true;
			else line += c;
		}
		return complete || overflow;
	});
	if (!complete) return false;
	if (!line.empty() && line[line.size() - 1] == '\r') line.erase(line.size() - 1);
	return true;
}

std::unique_ptr<Link> Connect(const std::string& address, bool tls, const std::string& trustPem,
                              std::string& error, const std::atomic<bool>* cancel) {
	std::string host;
	uint16_t port = 0;
	sock::Address remote;
	if (!sock::ParseHostPort(address, static_cast<uint16_t>(tls ? kDirectoryTlsPort : kDirectoryPort), host, port) || !sock::Resolve(host, port, remote)) {
		error = "Could not resolve the directory address " + address + ".";
		return std::unique_ptr<Link>();
	}
	const SocketHandle socket = sock::ConnectTcp(remote);
	std::unique_ptr<Link> link(new TcpLink(socket, remote, true));
	if (socket == kNoSocket || !WaitReady(*link, 5000, cancel)) {
		error = "Could not connect to the directory at " + remote.ToString() + ".";
		return std::unique_ptr<Link>();
	}
	if (!tls) return link;
	TlsOptions options;
	options.verifyName = host;
	options.verifyStrict = true;
	options.extraTrustPem = trustPem;
	options.peerAddress = remote;
	std::unique_ptr<TlsLink> secure = TlsClient(std::move(link), options, error);
	if (!secure) return std::unique_ptr<Link>();
	if (!WaitReady(*secure, 8000, cancel)) {
		error = secure->Error();
		if (error.empty()) error = "The TLS connection to the directory failed.";
		error += " Check the directory port and that its certificate is trusted and matches " + host + ".";
		return std::unique_ptr<Link>();
	}
	return std::unique_ptr<Link>(secure.release());
}

Listing::Listing() : cancel_(false), players_(1) {}

Listing::~Listing() { Stop(); }

void Listing::Start(const Params& params, const std::function<void()>& changed) {
	Stop();
	params_ = params;
	changed_ = changed;
	cancel_ = false;
	SetStatus("Listing...");
	thread_ = std::thread(&Listing::Run, this);
}

void Listing::Stop() {
	cancel_ = true;
	if (thread_.joinable()) thread_.join();
	if (params_.udpEndpoint) params_.udpEndpoint->SetProbeAnswer(std::string(), std::string());
	params_.udpEndpoint = NULL;
	std::lock_guard<std::mutex> lock(lock_);
	tcpProof_.clear();
}

std::string Listing::Status() const {
	std::lock_guard<std::mutex> lock(lock_);
	return status_;
}

std::string Listing::TcpProof() const {
	std::lock_guard<std::mutex> lock(lock_);
	return tcpProof_;
}

void Listing::SetStatus(const std::string& status) {
	{
		std::lock_guard<std::mutex> lock(lock_);
		if (status_ == status) return;
		status_ = status;
	}
	if (changed_) changed_();
}

void Listing::Run() {
	std::string error;
	std::unique_ptr<Link> link = Connect(params_.directory, params_.tls, params_.trustPem, error, &cancel_);
	if (!link) {
		SetStatus(cancel_ ? "Closed" : error);
		return;
	}
	const bool secure = link->Secure();
	std::string title = util::CleanText(params_.title, kTitleLimit);
	if (title.empty()) title = "Snes9x++ game";
	std::string nick = util::CleanText(params_.nick, kNickLimit);
	if (nick.empty()) nick = "Player";
	// A plain directory accepts no fingerprint: it could not vouch for it.
	const std::string fingerprint = secure && IsHex(params_.fingerprint, 64) ? Lower(params_.fingerprint) : std::string("-");
	char fields[96];
	snprintf(fields, sizeof(fields), "S9HOST1\t%u\t%d\t%s\t%d\t%d\t", params_.port, params_.maxPlayers, params_.udp ? "udp" : "tcp",
	         static_cast<int>(params_.level), params_.force ? 1 : 0);
	const std::string command = fields + fingerprint + "\t" SNES9XPP_VERSION_STRING "\t" + util::Hex(title.data(), title.size()) + "\t" +
		util::Hex(nick.data(), nick.size());
	std::string reply;
	if (!WriteAll(*link, command + "\n", 5000, &cancel_) || !ReadLine(*link, reply, 10000, &cancel_)) {
		SetStatus(cancel_ ? "Closed" : "The directory did not answer the listing request. Snes9x++ games need ZBattle II with Snes9x++ support.");
		return;
	}
	if (reply.compare(0, 7, "VERIFY\t")) {
		SetStatus(reply == "ERR_VERSION" ? "The directory does not support this Snes9x++ listing version." :
		          "The directory refused the listing (" + util::CleanText(reply, 40) + "). It needs ZBattle II with "
		          "Snes9x++ listings enabled, and game ports below 1024 cannot be listed.");
		return;
	}
	const std::string proof = reply.substr(7, 32);
	if (reply.size() != (params_.udp ? 72u : 39u) || !IsHex(proof, 32) || (params_.udp && (reply[39] != '\t' || !IsHex(reply.substr(40), 32)))) {
		SetStatus("The directory sent an invalid port check.");
		return;
	}
	const std::string answer = std::string(kProofWord) + "\t" + proof + "\n";
	if (params_.udp && params_.udpEndpoint) params_.udpEndpoint->SetProbeAnswer(std::string(kProbeWord) + "\t" + reply.substr(40) + "\n", answer);
	else {
		std::lock_guard<std::mutex> lock(lock_);
		tcpProof_ = answer;
	}
	const bool answered = ReadLine(*link, reply, 15000, &cancel_);
	if (params_.udpEndpoint) params_.udpEndpoint->SetProbeAnswer(std::string(), std::string());
	{
		std::lock_guard<std::mutex> lock(lock_);
		tcpProof_.clear();
	}
	if (!answered || reply != "OK") {
		if (cancel_) SetStatus("Closed");
		else if (answered && reply == "ERR_PORT") SetStatus(params_.udp ?
			"The directory could not verify your UDP game port. Check UDP port forwarding." :
			"The directory could not verify your TCP game port. Check TCP port forwarding.");
		else SetStatus("Could not list the game. Check the directory address and version.");
		return;
	}
	SetStatus("Listed");
	int published = 1;
	uint64_t last = util::NowMs();
	while (!cancel_) {
		const int players = players_;
		const uint64_t now = util::NowMs();
		if (players != published || util::Elapsed(now, last) >= 5000) {
			char line[24] = "PING\n";
			if (players != published) snprintf(line, sizeof(line), "COUNT\t%d\n", players);
			if (!WriteAll(*link, line, 5000, &cancel_) || !ReadLine(*link, reply, 5000, &cancel_) || reply != "OK") {
				if (!cancel_) SetStatus("The waiting-game directory connection was lost.");
				break;
			}
			published = players;
			last = util::NowMs();
		}
		// Keep the TLS session serviced and notice a closed connection.
		link->Pump(util::NowMs());
		if (link->Broken()) {
			SetStatus("The waiting-game directory connection was lost.");
			break;
		}
		util::SleepMs(50);
	}
	if (cancel_) SetStatus("Closed");
}

} // namespace dir

bool ListGames(const std::string& directory, bool tls, std::vector<ListedGame>& games, std::string& error,
               const std::string& trustPem) {
	games.clear();
	error.clear();
	std::unique_ptr<Link> link = dir::Connect(directory, tls, trustPem, error, NULL);
	if (!link) return false;
	std::string line;
	if (!dir::WriteAll(*link, "S9LIST1\n", 5000, NULL) || !dir::ReadLine(*link, line, 5000, NULL)) {
		error = "The directory did not answer. Snes9x++ waiting games need ZBattle II with Snes9x++ support.";
		return false;
	}
	if (line == "ERR" || line == "ERR_VERSION") {
		error = "The directory does not list Snes9x++ games. It needs ZBattle II with Snes9x++ listings enabled.";
		return false;
	}
	for (;;) {
		if (line == "END") return true;
		if (games.size() == 100) break;
		// GAME address players limit transport encryption force fingerprint version title nick
		const std::vector<std::string> fields = dir::Split(line);
		if (fields.size() != 11 || fields[0] != "GAME" || fields[1].empty() || fields[1].size() > 64) break;
		ListedGame game;
		const std::string& current = fields[2];
		const std::string& limit = fields[3];
		if (limit.size() != 1 || limit[0] < '2' || limit[0] > '4' || current.size() != 1 || current[0] < '1' || current[0] > limit[0])
			break;
		if (fields[4] == "udp") game.transport = Transport::Udp;
		else if (fields[4] != "tcp") break;
		const std::string& mode = fields[5];
		if (mode.size() != 1 || mode[0] < '0' || mode[0] > '2') break;
		game.encryption = static_cast<Encryption>(mode[0] - '0');
		if (fields[6] != "0" && fields[6] != "1") break;
		game.forced = fields[6] == "1";
		const std::string& hash = fields[7];
		if (hash != "-") {
			if (!dir::IsHex(hash, 64)) break;
			// A plain connection cannot vouch for a fingerprint.
			if (tls) game.fingerprint = dir::Lower(hash);
		}
		const std::string& version = fields[8];
		if (version.empty() || version.size() > 16) break;
		std::string title, nick;
		if (!util::Unhex(fields[9], title) || !util::Unhex(fields[10], nick)) break;
		// An encrypted game is joinable from a listing only with the fingerprint to pin.
		if (game.encryption == Encryption::None || !game.fingerprint.empty()) {
			game.address = fields[1];
			game.players = current[0] - '0';
			game.maxPlayers = limit[0] - '0';
			game.version = util::CleanText(version, 16);
			game.title = util::CleanText(title, kTitleLimit);
			game.nick = util::CleanText(nick, kNickLimit);
			games.push_back(game);
		}
		if (!dir::ReadLine(*link, line, 5000, NULL)) {
			error = "The directory list was cut short.";
			return false;
		}
	}
	error = "The directory sent an invalid list.";
	return false;
}

} // namespace net
} // namespace snes9xpp
