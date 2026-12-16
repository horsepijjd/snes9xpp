// Snes9x++ native netplay: TLS 1.3 and DTLS 1.3 links through wolfSSL (internal).
// Copyright (C) 2026 the FCEUXK authors. GPL-3.0-or-later when linked with wolfSSL.
// Ported from VirtuaNES-K's KNet.cpp (StartTls, certificate handling) by the same author.

#ifndef SNES9XPP_NET_TLS_H
#define SNES9XPP_NET_TLS_H

#include "net.h"
#include "socket.h"

#include <memory>
#include <string>

namespace snes9xpp {
namespace net {

// True when the library was built with wolfSSL and it initialized.
bool TlsAvailable();

// The host's certificate and private key for one lobby.
class TlsIdentity {
public:
	TlsIdentity() : pem(false), generated(false) {}
	~TlsIdentity();
	// A temporary self-signed ECDSA P-256 certificate.
	bool Generate(std::string& error);
	// A PEM certificate or chain plus an unencrypted PEM private key. The files can be the same.
	bool LoadPem(const std::string& certificateFile, const std::string& keyFile, std::string& error);
	bool Empty() const { return certificate.empty(); }
	Bytes certificate, key;
	bool pem, generated;
	std::string fingerprint;
};

// What a client learned about the server after the handshake.
struct TlsPeer {
	TlsPeer() : generated(false), verified(false) {}
	std::string fingerprint; // SHA-256 of the leaf certificate, lowercase hex.
	bool generated;          // Self-signed with Snes9x++'s generated-certificate name.
	bool verified;           // Chain and name verified against the system roots.
};

class TlsLink : public Link {
public:
	virtual const TlsPeer& Peer() const = 0;
	virtual bool HandshakeFailed() const = 0;
};

// Algorithm preferences as configured by the user. Null policy uses wolfSSL's defaults (directory).
struct TlsOptions {
	TlsOptions() : policy(NULL), datagram(false), verifyStrict(false) {}
	const EncryptionSettings* policy;
	bool datagram;          // DTLS 1.3 records framed over the reliable UDP stream.
	std::string verifyName; // Client: host name or IP to check against the certificate. Empty: no check.
	bool verifyStrict;      // Client: fail the handshake unless the chain verifies (directory connections).
	std::string extraTrustPem;
	sock::Address peerAddress;
};

std::unique_ptr<TlsLink> TlsServer(std::unique_ptr<Link> inner, const TlsIdentity& identity, const TlsOptions& options,
                                   std::string& error);
std::unique_ptr<TlsLink> TlsClient(std::unique_ptr<Link> inner, const TlsOptions& options, std::string& error);

} // namespace net
} // namespace snes9xpp

#endif
