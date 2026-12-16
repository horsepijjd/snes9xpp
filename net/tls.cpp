// Snes9x++ native netplay: TLS 1.3 and DTLS 1.3 links through wolfSSL.
// Copyright (C) 2026 the FCEUXK authors. GPL-3.0-or-later when linked with wolfSSL.
// Ported from VirtuaNES-K's KNet.cpp (StartTls, certificate handling) by the same author.

// wolfSSL is built with the default 64-bit time_t; keep this file consistent with it.
#ifdef _USE_32BIT_TIME_T
#undef _USE_32BIT_TIME_T
#endif

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#endif

#include "tls.h"

#include <stdio.h>
#include <string.h>

#ifdef SNES9XPP_HAVE_WOLFSSL
#include <wolfssl/options.h>
#if !defined(WOLFSSL_TLS13) || !defined(WOLFSSL_DTLS13) || !defined(WOLFSSL_DTLS_MTU) || !defined(WOLFSSL_HAVE_MLKEM) || \
    !defined(HAVE_CURVE25519) || !defined(HAVE_AESGCM) || !defined(HAVE_CHACHA) || !defined(WOLFSSL_SHA384) || \
    !defined(WOLFSSL_CERT_GEN) || !defined(WOLFSSL_KEY_GEN) || !defined(OPENSSL_EXTRA) || !defined(HAVE_SNI) || !defined(WOLFSSL_SYS_CA_CERTS) || \
    !defined(WOLFSSL_TICKET_NONCE_MALLOC)
#error Snes9x++ netplay needs wolfSSL with TLS 1.3, DTLS 1.3 (MTU), ML-KEM, X25519, AES-GCM, ChaCha20, SHA-384, certificate and key generation, SNI, system CA certificates, OPENSSL_EXTRA and WOLFSSL_TICKET_NONCE_MALLOC (see scripts/build-wolfssl.ps1).
#endif
#include <wolfssl/ssl.h>
#include <wolfssl/wolfcrypt/asn_public.h>
#include <wolfssl/wolfcrypt/ecc.h>
#include <wolfssl/wolfcrypt/random.h>
#endif

namespace snes9xpp {
namespace net {

namespace {
const char kGeneratedName[] = "Snes9x++ Generated Netplay Certificate";
const uint64_t kHandshakeTimeout = 15000;

// Paths are UTF-8 on every platform. Windows' fopen takes ANSI paths, so the path is widened there.
FILE* OpenForReading(const std::string& path) {
#ifdef _WIN32
	const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(), -1, NULL, 0);
	if (length <= 0) return NULL;
	std::wstring wide(static_cast<size_t>(length), L'\0');
	if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(), -1, &wide[0], length) != length) return NULL;
	return _wfopen(wide.c_str(), L"rb");
#else
	return fopen(path.c_str(), "rb");
#endif
}

bool ReadFile(const std::string& path, Bytes& out, size_t limit) {
	out.clear();
	if (path.empty()) return false;
	FILE* file = OpenForReading(path);
	if (!file) return false;
	uint8_t buffer[8192];
	size_t count;
	bool ok = true;
	while ((count = fread(buffer, 1, sizeof(buffer), file)) > 0) {
		if (out.size() + count > limit) { ok = false; break; }
		util::PutBytes(out, buffer, count);
	}
	fclose(file);
	return ok && !out.empty();
}
} // namespace

TlsIdentity::~TlsIdentity() {
	if (!key.empty()) util::SecureZero(&key[0], key.size());
}

#ifdef SNES9XPP_HAVE_WOLFSSL

#ifdef _WIN32
// wolfSSL's IP address name check calls InetPtonA, which the Windows SDK only declares (as a macro
// for inet_pton) for Vista and newer. Snes9x++ targets Windows XP, so it provides the function.
// The linker is told to keep it: with /GL it would otherwise drop the definition before it pulls
// in the wolfSSL objects that use it.
#ifdef _MSC_VER
#ifdef _M_IX86
#pragma comment(linker, "/include:_InetPtonA")
#else
#pragma comment(linker, "/include:InetPtonA")
#endif
#endif
#ifdef InetPtonA
#undef InetPtonA // Newer SDKs map it to inet_pton (Vista) when the target version allows it.
#endif
extern "C" int InetPtonA(int family, const char* text, void* out) {
	if (!text || !out) return -1;
	if (family == AF_INET) {
		uint8_t bytes[4];
		int part = 0;
		for (const char* p = text;; ++p) {
			if (*p < '0' || *p > '9') return 0;
			unsigned value = 0;
			int digits = 0;
			while (*p >= '0' && *p <= '9') {
				value = value * 10 + static_cast<unsigned>(*p++ - '0');
				if (++digits > 3 || value > 255) return 0;
			}
			bytes[part++] = static_cast<uint8_t>(value);
			if (part == 4) {
				if (*p) return 0;
				break;
			}
			if (*p != '.') return 0;
		}
		memcpy(out, bytes, 4);
		return 1;
	}
	if (family == AF_INET6) {
		uint16_t words[8];
		int count = 0, gap = -1;
		const char* p = text;
		if (p[0] == ':' && p[1] == ':') { gap = 0; p += 2; }
		while (*p) {
			unsigned value = 0;
			int digits = 0;
			for (; *p && *p != ':'; ++p, ++digits) {
				const char c = *p;
				const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
				if (digit < 0 || digits >= 4) return 0;
				value = value * 16 + static_cast<unsigned>(digit);
			}
			if (!digits || count == 8) return 0;
			words[count++] = static_cast<uint16_t>(value);
			if (!*p) break;
			++p;
			if (*p == ':') {
				if (gap >= 0) return 0;
				gap = count;
				++p;
			} else if (!*p) return 0;
		}
		if (gap < 0 ? count != 8 : count > 7) return 0;
		uint8_t* bytes = static_cast<uint8_t*>(out);
		memset(bytes, 0, 16);
		const int tail = gap < 0 ? 0 : count - gap;
		for (int i = 0; i < count; ++i) {
			const int index = gap >= 0 && i >= gap ? 8 - tail + (i - gap) : i;
			bytes[index * 2] = static_cast<uint8_t>(words[i] >> 8);
			bytes[index * 2 + 1] = static_cast<uint8_t>(words[i]);
		}
		return 1;
	}
	return -1;
}
#endif

bool TlsAvailable() {
	static const bool ready = wolfSSL_Init() == WOLFSSL_SUCCESS;
	return ready;
}

namespace {
std::string DerFingerprint(const unsigned char* der, int size) {
	if (!der || size <= 0) return std::string();
	uint8_t digest[32];
	util::Sha256Digest(der, static_cast<size_t>(size), digest);
	return util::Hex(digest, sizeof(digest));
}

std::string Fingerprint(WOLFSSL_X509* certificate) {
	int size = 0;
	const unsigned char* der = wolfSSL_X509_get_der(certificate, &size);
	return DerFingerprint(der, size);
}

bool IsGenerated(WOLFSSL_X509* certificate) {
	const char* name = wolfSSL_X509_get_subjectCN(certificate);
	WOLFSSL_X509_NAME* subject = wolfSSL_X509_get_subject_name(certificate);
	WOLFSSL_X509_NAME* issuer = wolfSSL_X509_get_issuer_name(certificate);
	return name && subject && issuer && !strcmp(name, kGeneratedName) && !wolfSSL_X509_NAME_cmp(subject, issuer);
}

bool LoadHostKey(WOLFSSL_CTX* context, const TlsIdentity& identity) {
	const int format = identity.pem ? WOLFSSL_FILETYPE_PEM : WOLFSSL_FILETYPE_ASN1;
	const unsigned char* certificate = &identity.certificate[0];
	const long certificateSize = static_cast<long>(identity.certificate.size());
	const int loaded = identity.pem ?
		wolfSSL_CTX_use_certificate_chain_buffer_format(context, certificate, certificateSize, format) :
		wolfSSL_CTX_use_certificate_buffer(context, certificate, certificateSize, format);
	return loaded == WOLFSSL_SUCCESS && !identity.key.empty() &&
		wolfSSL_CTX_use_PrivateKey_buffer(context, &identity.key[0], static_cast<long>(identity.key.size()), format) == WOLFSSL_SUCCESS &&
		wolfSSL_CTX_check_private_key(context) == WOLFSSL_SUCCESS;
}

// Preferred entries first, then allowed ones, each in enum order. Port of VirtuaNES-K's AlgorithmOrder.
int AlgorithmOrder(const Choice* choices, int count, int* order, int& preferred) {
	int used = 0;
	for (int i = 0; i < count; ++i) if (choices[i] == Choice::Prefer) order[used++] = i;
	preferred = used;
	for (int i = 0; i < count; ++i) if (choices[i] == Choice::Allow) order[used++] = i;
	return used;
}

std::string ErrorText(int code) {
	char text[96];
	wolfSSL_ERR_error_string_n(static_cast<unsigned long>(code), text, sizeof(text));
	char number[24];
	snprintf(number, sizeof(number), ", %d", code);
	return std::string(text) + number;
}

class WolfLink;
thread_local WolfLink* verifying = NULL;

class WolfLink : public TlsLink {
public:
	WolfLink(std::unique_ptr<Link> inner, bool server, const TlsOptions& options)
		: inner_(std::move(inner)), context_(NULL), session_(NULL), server_(server), datagram_(options.datagram),
		  strict_(options.verifyStrict), handshaken_(false), failed_(false), chainOk_(true), started_(util::NowMs()),
		  peerAddress_(options.peerAddress) {}
	~WolfLink() {
		if (session_) wolfSSL_free(session_);
		if (context_) wolfSSL_CTX_free(context_);
	}

	bool Setup(const TlsIdentity* identity, const TlsOptions& options, std::string& error) {
		WOLFSSL_METHOD* method = datagram_ ?
			(server_ ? wolfDTLSv1_3_server_method() : wolfDTLSv1_3_client_method()) :
			(server_ ? wolfTLSv1_3_server_method() : wolfTLSv1_3_client_method());
		context_ = method ? wolfSSL_CTX_new(method) : NULL;
		if (!context_) { error = "Could not create the TLS context."; return false; }
		int groups[kGroupCount], groupCount = 0, preferredGroups = 0;
		if (options.policy) {
			static const char* cipherNames[kCipherCount] = {
				"TLS13-AES128-GCM-SHA256", "TLS13-AES256-GCM-SHA384", "TLS13-CHACHA20-POLY1305-SHA256"
			};
			int order[kCipherCount], preferredCiphers = 0;
			const int count = AlgorithmOrder(options.policy->ciphers, kCipherCount, order, preferredCiphers);
			std::string list;
			for (int i = 0; i < count; ++i) {
				if (i) list += ':';
				list += cipherNames[order[i]];
			}
			if (!count || wolfSSL_CTX_set_cipher_list(context_, list.c_str()) != WOLFSSL_SUCCESS) {
				error = "Allow at least one cipher suite in the encryption settings.";
				return false;
			}
			// A host with no preference follows the guest's ranking.
			if (server_ && !preferredCiphers && wolfSSL_CTX_UseClientSuites(context_) != 0) {
				error = "Could not configure the TLS cipher order.";
				return false;
			}
			static const int groupIds[kGroupCount] = {
				WOLFSSL_SECP256R1MLKEM768, WOLFSSL_X25519MLKEM768, WOLFSSL_SECP384R1MLKEM1024,
				WOLFSSL_ECC_X25519, WOLFSSL_ECC_SECP256R1, WOLFSSL_ECC_SECP384R1
			};
			int groupOrder[kGroupCount];
			groupCount = AlgorithmOrder(options.policy->groups, kGroupCount, groupOrder, preferredGroups);
			for (int i = 0; i < groupCount; ++i) groups[i] = groupIds[groupOrder[i]];
			if (!groupCount || wolfSSL_CTX_set_groups(context_, groups, groupCount) != WOLFSSL_SUCCESS) {
				error = "Allow at least one key exchange group in the encryption settings.";
				return false;
			}
		}
		wolfSSL_CTX_SetIORecv(context_, &WolfLink::ReceiveCallback);
		wolfSSL_CTX_SetIOSend(context_, &WolfLink::SendCallback);
		if (server_) {
			if (!identity || identity->Empty() || !LoadHostKey(context_, *identity)) {
				error = "Could not load the host's TLS certificate.";
				return false;
			}
			wolfSSL_CTX_no_ticket_TLSv13(context_);
			wolfSSL_CTX_set_verify(context_, WOLFSSL_VERIFY_NONE, NULL);
		} else {
			// The chain result is recorded; netplay decides afterwards (generated certificate, pin, prompt).
			wolfSSL_CTX_set_verify(context_, WOLFSSL_VERIFY_PEER, &WolfLink::VerifyCallback);
			const bool roots = wolfSSL_CTX_load_system_CA_certs(context_) == WOLFSSL_SUCCESS;
			bool extra = false;
			if (!options.extraTrustPem.empty())
				extra = wolfSSL_CTX_load_verify_buffer(context_, reinterpret_cast<const unsigned char*>(options.extraTrustPem.data()),
					static_cast<long>(options.extraTrustPem.size()), WOLFSSL_FILETYPE_PEM) == WOLFSSL_SUCCESS;
			if (strict_ && !roots && !extra) {
				error = "Could not load the system's trusted root certificates.";
				return false;
			}
		}
		session_ = wolfSSL_new(context_);
		if (!session_) { error = "Could not create the TLS session."; return false; }
		if (!server_ && options.policy) {
			// Offer key shares for the preferred groups. The host may ask for any other allowed group.
			const int shares = preferredGroups ? preferredGroups : (groupCount < 2 ? groupCount : 2);
			for (int i = 0; i < shares; ++i)
				if (wolfSSL_UseKeyShare(session_, static_cast<word16>(groups[i])) != WOLFSSL_SUCCESS) {
					error = "Could not configure the TLS key exchange.";
					return false;
				}
		}
		wolfSSL_SetIOReadCtx(session_, this);
		wolfSSL_SetIOWriteCtx(session_, this);
		if (datagram_) {
			sockaddr_in peer;
			memset(&peer, 0, sizeof(peer));
			peer.sin_family = AF_INET;
			peer.sin_addr.s_addr = peerAddress_.ip;
			peer.sin_port = htons(peerAddress_.port);
			if (wolfSSL_dtls_set_peer(session_, &peer, sizeof(peer)) != WOLFSSL_SUCCESS) {
				error = "Could not configure DTLS.";
				return false;
			}
			wolfSSL_dtls_set_using_nonblock(session_, 1);
			wolfSSL_dtls13_set_send_more_acks(session_, 1);
			wolfSSL_dtls_set_mtu(session_, 1150);
		}
		if (!server_ && !options.verifyName.empty()) {
			const std::string& name = options.verifyName;
			if (sock::IsNumericAddress(name)) {
				if (wolfSSL_check_ip_address(session_, name.c_str()) != WOLFSSL_SUCCESS) { error = "Could not configure TLS."; return false; }
			} else if (wolfSSL_check_domain_name(session_, name.c_str()) != WOLFSSL_SUCCESS ||
			           wolfSSL_UseSNI(session_, WOLFSSL_SNI_HOST_NAME, name.c_str(), static_cast<unsigned short>(name.size())) != WOLFSSL_SUCCESS) {
				error = "Could not configure TLS.";
				return false;
			}
		}
		return true;
	}

	void Pump(uint64_t now) {
		inner_->Pump(now);
		if (failed_) return;
		if (!handshaken_) Handshake(now);
		if (handshaken_) {
			uint8_t buffer[16384];
			for (int i = 0; i < 256; ++i) {
				const int count = wolfSSL_read(session_, buffer, sizeof(buffer));
				if (count > 0) { Deliver(buffer, static_cast<size_t>(count)); continue; }
				const int code = wolfSSL_get_error(session_, count);
				if (code != WOLFSSL_ERROR_WANT_READ && code != WOLFSSL_ERROR_WANT_WRITE) {
					failed_ = true;
					if (error_.empty()) error_ = code == WOLFSSL_ERROR_ZERO_RETURN || inner_->Broken() ?
						"The encrypted connection to " + Remote() + " closed." :
						"The encrypted connection to " + Remote() + " failed (" + ErrorText(code) + ").";
				}
				break;
			}
			const size_t chunk = datagram_ ? 1000 : 16384;
			while (!failed_ && Link::PendingOutput()) {
				const size_t left = Link::PendingOutput();
				const int amount = static_cast<int>(left < chunk ? left : chunk);
				const int sent = wolfSSL_write(session_, &output_[outputUsed_], amount);
				if (sent <= 0) {
					const int code = wolfSSL_get_error(session_, sent);
					if (code != WOLFSSL_ERROR_WANT_READ && code != WOLFSSL_ERROR_WANT_WRITE) {
						failed_ = true;
						error_ = "Could not send on the encrypted connection to " + Remote() + ".";
					}
					break;
				}
				outputUsed_ += static_cast<size_t>(sent);
			}
			CompactOutput();
		}
		inner_->Pump(now);
	}

	void AddToPoll(sock::PollSet& poll) { inner_->AddToPoll(poll); }
	std::string Remote() const { return inner_->Remote(); }
	sock::Address RemoteAddress() const { return inner_->RemoteAddress(); }
	bool Broken() const { return failed_; }
	bool Ready() const { return handshaken_ && !failed_; }
	size_t PendingOutput() const { return Link::PendingOutput() + inner_->PendingOutput(); }
	std::string Security() const { return details_; }
	bool Secure() const { return true; }
	std::string Error() const { return error_.empty() ? inner_->Error() : error_; }
	const TlsPeer& Peer() const { return peer_; }
	bool HandshakeFailed() const { return failed_ && !handshaken_; }

private:
	void Handshake(uint64_t now) {
		verifying = this;
		const int status = server_ ? wolfSSL_accept(session_) : wolfSSL_connect(session_);
		verifying = NULL;
		if (status == WOLFSSL_SUCCESS) {
			handshaken_ = true;
			const char* version = wolfSSL_get_version(session_);
			const char* cipher = wolfSSL_get_cipher_name(session_);
			const int groupId = wolfSSL_get_negotiated_group(session_);
			const char* group = groupId > 0 ? wolfSSL_group_to_name(session_, groupId) : NULL;
			details_ = version ? version : "Encrypted";
			if (cipher && *cipher) details_ += std::string("  ") + cipher;
			if (group && *group) details_ += std::string("  ") + group;
			if (!server_) {
				WOLFSSL_X509* certificate = wolfSSL_get_peer_certificate(session_);
				if (certificate) {
					peer_.fingerprint = Fingerprint(certificate);
					peer_.generated = IsGenerated(certificate);
					wolfSSL_X509_free(certificate);
				}
				peer_.verified = chainOk_ && !peer_.fingerprint.empty();
				if (peer_.fingerprint.empty()) {
					failed_ = true;
					error_ = "The host sent no TLS certificate.";
				}
			}
			return;
		}
		const int code = wolfSSL_get_error(session_, status);
		if (code == WOLFSSL_ERROR_WANT_READ || code == WOLFSSL_ERROR_WANT_WRITE) {
			if (inner_->Broken()) {
				failed_ = true;
				error_ = inner_->Error().empty() ? "The peer closed the connection during the TLS handshake." : inner_->Error();
			} else if (util::Elapsed(now, started_) > kHandshakeTimeout) {
				failed_ = true;
				error_ = "The TLS handshake with " + Remote() + " timed out.";
			}
			return;
		}
		failed_ = true;
		char text[256];
		snprintf(text, sizeof(text), "The %s handshake with %s failed (%s). Check that both sides allow a common cipher suite and key exchange group%s.",
		         datagram_ ? "DTLS" : "TLS", Remote().c_str(), ErrorText(code).c_str(),
		         strict_ ? " and that the server certificate is trusted and matches its name" : "");
		error_ = text;
	}

	static int VerifyCallback(int preverify, WOLFSSL_X509_STORE_CTX* store) {
		(void)store;
		WolfLink* link = verifying;
		if (!link) return preverify;
		if (!preverify) link->chainOk_ = false;
		return link->strict_ ? preverify : 1;
	}

	static int ReceiveCallback(WOLFSSL*, char* bytes, int size, void* context) {
		WolfLink& link = *static_cast<WolfLink*>(context);
		Link& inner = *link.inner_;
		if (!link.datagram_) {
			const size_t count = inner.Read(bytes, static_cast<size_t>(size));
			if (count) return static_cast<int>(count);
			return inner.Broken() ? WOLFSSL_CBIO_ERR_CONN_CLOSE : WOLFSSL_CBIO_ERR_WANT_READ;
		}
		// DTLS records are framed with a two-byte length on the reliable UDP stream.
		uint8_t header[2];
		if (inner.Peek(header, 2) == 2) {
			const size_t length = (static_cast<size_t>(header[0]) << 8) | header[1];
			if (!length || length > static_cast<size_t>(size)) return WOLFSSL_CBIO_ERR_GENERAL;
			if (inner.Available() >= 2 + length) {
				inner.Read(header, 2);
				inner.Read(bytes, length);
				return static_cast<int>(length);
			}
		}
		return inner.Broken() ? WOLFSSL_CBIO_ERR_CONN_CLOSE : WOLFSSL_CBIO_ERR_WANT_READ;
	}

	static int SendCallback(WOLFSSL*, char* bytes, int size, void* context) {
		WolfLink& link = *static_cast<WolfLink*>(context);
		Link& inner = *link.inner_;
		if (size <= 0) return WOLFSSL_CBIO_ERR_GENERAL;
		if (link.datagram_) {
			if (size > 65535) return WOLFSSL_CBIO_ERR_GENERAL;
			const uint8_t header[2] = { static_cast<uint8_t>(size >> 8), static_cast<uint8_t>(size) };
			if (!inner.Write(header, 2)) return WOLFSSL_CBIO_ERR_CONN_CLOSE;
		}
		return inner.Write(bytes, static_cast<size_t>(size)) ? size : WOLFSSL_CBIO_ERR_CONN_CLOSE;
	}

	std::unique_ptr<Link> inner_;
	WOLFSSL_CTX* context_;
	WOLFSSL* session_;
	bool server_, datagram_, strict_, handshaken_, failed_, chainOk_;
	uint64_t started_;
	sock::Address peerAddress_;
	std::string details_;
	TlsPeer peer_;
};
} // namespace

bool TlsIdentity::Generate(std::string& error) {
	if (!TlsAvailable()) { error = "TLS is unavailable."; return false; }
	WC_RNG rng;
	if (wc_InitRng(&rng) != 0) { error = "The system random number generator is unavailable."; return false; }
	ecc_key ecc;
	int certificateSize = 0, keySize = 0;
	unsigned char certificateDer[2048], keyDer[256];
	if (wc_ecc_init(&ecc) == 0) {
		Cert cert;
		if (wc_ecc_make_key_ex(&rng, 32, &ecc, ECC_SECP256R1) == 0 && wc_InitCert(&cert) == 0) {
			cert.sigType = CTC_SHA256wECDSA;
			cert.daysValid = 2;
			strncpy(cert.subject.commonName, kGeneratedName, CTC_NAME_SIZE - 1);
			const int body = wc_MakeCert_ex(&cert, certificateDer, sizeof(certificateDer), ECC_TYPE, &ecc, &rng);
			if (body > 0) certificateSize = wc_SignCert_ex(body, cert.sigType, certificateDer, sizeof(certificateDer), ECC_TYPE, &ecc, &rng);
			if (certificateSize > 0) keySize = wc_EccKeyToDer(&ecc, keyDer, sizeof(keyDer));
		}
		wc_ecc_free(&ecc);
	}
	wc_FreeRng(&rng);
	if (keySize <= 0) {
		util::SecureZero(keyDer, sizeof(keyDer));
		error = "Could not create the host's TLS certificate.";
		return false;
	}
	certificate.assign(certificateDer, certificateDer + certificateSize);
	key.assign(keyDer, keyDer + keySize);
	util::SecureZero(keyDer, sizeof(keyDer));
	pem = false;
	generated = true;
	fingerprint = DerFingerprint(certificateDer, certificateSize);
	return true;
}

bool TlsIdentity::LoadPem(const std::string& certificateFile, const std::string& keyFile, std::string& error) {
	const size_t limit = 256 * 1024;
	error = "Could not load the custom TLS certificate and its matching private key.";
	if (!TlsAvailable() || !ReadFile(certificateFile, certificate, limit) || !ReadFile(keyFile, key, limit)) return false;
	pem = true;
	generated = false;
	WOLFSSL_CTX* context = wolfSSL_CTX_new(wolfTLSv1_3_server_method());
	if (!context) return false;
	const bool usable = LoadHostKey(context, *this);
	wolfSSL_CTX_free(context);
	if (!usable) return false;
	WOLFSSL_X509* leaf = wolfSSL_X509_load_certificate_buffer(&certificate[0], static_cast<int>(certificate.size()), WOLFSSL_FILETYPE_PEM);
	if (!leaf) return false;
	fingerprint = Fingerprint(leaf);
	wolfSSL_X509_free(leaf);
	if (fingerprint.empty()) return false;
	error.clear();
	return true;
}

std::unique_ptr<TlsLink> TlsServer(std::unique_ptr<Link> inner, const TlsIdentity& identity, const TlsOptions& options,
                                   std::string& error) {
	if (!TlsAvailable()) { error = "This build has no TLS support."; return std::unique_ptr<TlsLink>(); }
	std::unique_ptr<WolfLink> link(new WolfLink(std::move(inner), true, options));
	if (!link->Setup(&identity, options, error)) return std::unique_ptr<TlsLink>();
	return std::unique_ptr<TlsLink>(link.release());
}

std::unique_ptr<TlsLink> TlsClient(std::unique_ptr<Link> inner, const TlsOptions& options, std::string& error) {
	if (!TlsAvailable()) { error = "This build has no TLS support."; return std::unique_ptr<TlsLink>(); }
	std::unique_ptr<WolfLink> link(new WolfLink(std::move(inner), false, options));
	if (!link->Setup(NULL, options, error)) return std::unique_ptr<TlsLink>();
	return std::unique_ptr<TlsLink>(link.release());
}

#else // SNES9XPP_HAVE_WOLFSSL

bool TlsAvailable() { return false; }
bool TlsIdentity::Generate(std::string& error) { error = "This build has no TLS support."; return false; }
bool TlsIdentity::LoadPem(const std::string&, const std::string&, std::string& error) {
	error = "This build has no TLS support.";
	return false;
}
std::unique_ptr<TlsLink> TlsServer(std::unique_ptr<Link>, const TlsIdentity&, const TlsOptions&, std::string& error) {
	error = "This build has no TLS support.";
	return std::unique_ptr<TlsLink>();
}
std::unique_ptr<TlsLink> TlsClient(std::unique_ptr<Link>, const TlsOptions&, std::string& error) {
	error = "This build has no TLS support.";
	return std::unique_ptr<TlsLink>();
}

#endif

} // namespace net
} // namespace snes9xpp
