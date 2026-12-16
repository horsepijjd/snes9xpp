// Snes9x++ native netplay: small public helpers and default settings.
// Copyright (C) 2026 the FCEUXK authors. GPL-2.0-or-later (see COPYING); GPL-3.0-or-later when
// linked with wolfSSL. Ported from VirtuaNES-K's KNet.cpp by the same author.

#include "net.h"
#include "netutil.h"
#include "tls.h"

#include <stdlib.h>
#include <string.h>

namespace snes9xpp {
namespace net {

EncryptionSettings::EncryptionSettings()
	: level(Encryption::None), force(false), fallbackToGeneratedCertificate(true) {
	for (int i = 0; i < kCipherCount; ++i) ciphers[i] = Choice::Allow;
	for (int i = 0; i < kGroupCount; ++i) groups[i] = Choice::Allow;
}

Setup::Setup()
	: host(false), transport(Transport::Tcp), port(kDefaultPort), inputDelay(-1), allowRomTransfer(false),
	  allowStateTransfer(false), maxPlayers(2), separateDelay(false), allowSpectators(false), allowLateJoin(false),
	  startFromState(false), rollback(false), rollbackFrames(kDefaultRollbackFrames), pal(false), loopbackOnly(false),
	  directoryTls(false), spectate(false) {
	memset(romSha, 0, sizeof(romSha));
}

LobbyInfo::LobbyInfo()
	: phase(Phase::Idle), host(false), selfSlot(-1), maxPlayers(0), port(0), transport(Transport::Tcp), rollback(false),
	  players(0), spectators(0), separateDelay(false), starting(false), canStart(false), encryption(Encryption::None),
	  encryptionReady(false), forcedByPeer(false), customCertificateFailed(false) {}

StartInfo::StartInfo()
	: host(false), spectator(false), selfSlot(0), players(0), startFrame(0), activeMask(0), rollback(false),
	  rollbackFrames(kDefaultRollbackFrames), stateTransfer(false), encryption(Encryption::None), transport(Transport::Tcp) {
	memset(delay, 0, sizeof(delay));
	memset(romSha, 0, sizeof(romSha));
}

const char* CipherName(int cipher) {
	static const char* const names[kCipherCount] = { "AES-128-GCM", "AES-256-GCM", "ChaCha20-Poly1305" };
	return cipher >= 0 && cipher < kCipherCount ? names[cipher] : "";
}

const char* GroupName(int group) {
	static const char* const names[kGroupCount] = {
		"P-256 + ML-KEM-768", "X25519 + ML-KEM-768", "P-384 + ML-KEM-1024", "X25519", "P-256", "P-384"
	};
	return group >= 0 && group < kGroupCount ? names[group] : "";
}

const char* EncryptionName(Encryption level) {
	switch (level) {
	case Encryption::Data: return "Data";
	case Encryption::All: return "Game";
	default: return "None";
	}
}

void RomIdentity(const uint8_t* data, size_t size, uint8_t sha[32]) {
	util::Sha256Digest(data, size, sha);
}

bool EncryptionAvailable() { return TlsAvailable(); }

int AutomaticDelay(int pingMs, bool pal) {
	if (pingMs <= 1) return 0;
	const int frames = (pingMs * (pal ? 50 : 60) + 999) / 1000 + 1;
	return frames > kMaxDelay ? kMaxDelay : frames;
}

namespace {
const char kLinkScheme[] = "snes9xpp://";
const size_t kLinkSchemeSize = sizeof(kLinkScheme) - 1;

bool AsciiStartsWith(const char* text, const char* prefix, size_t size) {
	for (size_t i = 0; i < size; ++i) {
		char c = text[i];
		if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
		if (c != prefix[i]) return false;
	}
	return true;
}

bool OnlyChars(const std::string& text, const char* allowed) {
	return !text.empty() && text.find_first_not_of(allowed) == std::string::npos;
}
} // namespace

bool IsJoinLink(const char* text) { return text && AsciiStartsWith(text, kLinkScheme, kLinkSchemeSize); }

bool ParseJoinLink(const std::string& link, std::string& address, Transport& transport, std::string& error) {
	address.clear();
	transport = Transport::Tcp;
	if (link.size() > 300 || !IsJoinLink(link.c_str())) {
		error = "Use an Snes9x++ link such as snes9xpp://host:port.";
		return false;
	}
	std::string endpoint = link.substr(kLinkSchemeSize);
	const size_t query = endpoint.find('?');
	if (query != std::string::npos) {
		const std::string option = endpoint.substr(query + 1);
		if (option == "transport=udp") transport = Transport::Udp;
		else if (option != "transport=tcp") {
			error = "The Snes9x++ link has an unknown option. Only ?transport=udp and ?transport=tcp are supported.";
			return false;
		}
		endpoint.erase(query);
	}
	if (!endpoint.empty() && endpoint[endpoint.size() - 1] == '/') endpoint.erase(endpoint.size() - 1);
	const size_t colon = endpoint.rfind(':');
	std::string host = colon == std::string::npos ? std::string() : endpoint.substr(0, colon);
	const std::string port = colon == std::string::npos ? std::string() : endpoint.substr(colon + 1);
	bool hostOk;
	if (host.size() > 2 && host[0] == '[' && host[host.size() - 1] == ']')
		hostOk = OnlyChars(host.substr(1, host.size() - 2), "0123456789abcdefABCDEF:.") && host.find(':') != std::string::npos;
	else
		hostOk = host.size() <= 253 && OnlyChars(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-");
	if (!hostOk || port.size() > 5 || !OnlyChars(port, "0123456789")) {
		error = "Use an Snes9x++ link with a host and port, such as snes9xpp://host:port.";
		return false;
	}
	const long number = strtol(port.c_str(), NULL, 10);
	if (number < 1024 || number > 65535) {
		error = "Use an Snes9x++ link with a port between 1024 and 65535.";
		return false;
	}
	address = endpoint;
	error.clear();
	return true;
}

} // namespace net
} // namespace snes9xpp
