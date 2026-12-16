// Snes9x++ native netplay: portable sockets and buffered links (internal).
// Copyright (C) 2026 the FCEUXK authors. GPL-2.0-or-later (see COPYING).

#ifndef SNES9XPP_NET_SOCKET_H
#define SNES9XPP_NET_SOCKET_H

#include "netutil.h"

#include <stdint.h>
#include <string>
#include <vector>

namespace snes9xpp {
namespace net {

typedef intptr_t SocketHandle;
const SocketHandle kNoSocket = -1;

namespace sock {

// Initializes Winsock once. Harmless elsewhere.
bool Startup();
void Close(SocketHandle socket);
bool Configure(SocketHandle socket, bool tcp);

// IPv4 endpoint. ip is in network byte order, port in host byte order.
struct Address {
	Address() : ip(0), port(0) {}
	uint32_t ip;
	uint16_t port;
	std::string ToString() const;
	std::string HostString() const;
	bool operator==(const Address& other) const { return ip == other.ip && port == other.port; }
	bool operator!=(const Address& other) const { return !(*this == other); }
};

// Parses "host", "host:port" or "a.b.c.d:port". host receives the name part.
bool ParseHostPort(const std::string& text, uint16_t defaultPort, std::string& host, uint16_t& port);
bool Resolve(const std::string& host, uint16_t port, Address& out);
bool IsNumericAddress(const std::string& host);

SocketHandle ListenTcp(uint16_t port, bool loopbackOnly, std::string& error);
// Starts a non-blocking connect. Use ConnectResult to learn when it finishes.
SocketHandle ConnectTcp(const Address& address);
// 1 connected, 0 still connecting, -1 failed.
int ConnectResult(SocketHandle socket);
SocketHandle Accept(SocketHandle listener, Address* peer);
SocketHandle OpenUdp(uint16_t port, bool loopbackOnly, std::string& error);
bool LocalAddress(SocketHandle socket, Address& out);

// Positive: bytes. 0: would block. Negative: closed or failed.
int Send(SocketHandle socket, const void* data, size_t size);
int Receive(SocketHandle socket, void* data, size_t size);
int SendTo(SocketHandle socket, const void* data, size_t size, const Address& to);
int ReceiveFrom(SocketHandle socket, void* data, size_t size, Address& from);

// Waits for readability or writability of a set of sockets.
class PollSet {
public:
	void Clear();
	void Add(SocketHandle socket, bool read, bool write);
	// Returns false on error. timeoutMs < 0 waits forever.
	bool Wait(int timeoutMs);
	bool Readable(SocketHandle socket) const;
	bool Writable(SocketHandle socket) const;
private:
	struct Entry { SocketHandle socket; bool read, write, readable, writable; };
	std::vector<Entry> entries_;
};

// A loopback datagram socket that wakes a PollSet from another thread.
class WakeSignal {
public:
	WakeSignal();
	~WakeSignal();
	bool Open();
	void Signal();
	void Drain();
	SocketHandle handle() const { return socket_; }
private:
	SocketHandle socket_;
	Address address_;
	WakeSignal(const WakeSignal&);
	WakeSignal& operator=(const WakeSignal&);
};

} // namespace sock

// A reliable, ordered byte stream (TCP socket, reliable UDP connection or TLS over either).
// Writes are buffered without blocking; Pump moves bytes to and from the network.
class Link {
public:
	Link() : outputLimit_(64u * 1024 * 1024) {}
	virtual ~Link() {}
	virtual void Pump(uint64_t now) = 0;
	virtual void AddToPoll(sock::PollSet& poll) = 0;
	virtual std::string Remote() const = 0;
	virtual sock::Address RemoteAddress() const = 0;
	// The transport failed or the peer closed it.
	virtual bool Broken() const = 0;
	// Connection setup (TCP connect, UDP open, TLS handshake) finished.
	virtual bool Ready() const = 0;
	virtual bool Write(const void* data, size_t size);
	size_t Read(void* out, size_t size);
	size_t Peek(void* out, size_t size) const;
	size_t Available() const { return input_.size() - inputUsed_; }
	virtual size_t PendingOutput() const { return output_.size() - outputUsed_; }
	// Text for the connection report, e.g. "TLS 1.3  TLS_AES_128_GCM_SHA256  X25519".
	virtual std::string Security() const { return std::string(); }
	virtual bool Secure() const { return false; }
	virtual std::string Error() const { return error_; }

protected:
	void Deliver(const void* data, size_t size);
	Bytes input_, output_;
	size_t inputUsed_ = 0, outputUsed_ = 0;
	size_t outputLimit_;
	std::string error_;
	void CompactOutput();

private:
	Link(const Link&);
	Link& operator=(const Link&);
};

class TcpLink : public Link {
public:
	// Takes ownership of the socket. connecting: a non-blocking connect is in progress.
	TcpLink(SocketHandle socket, const sock::Address& remote, bool connecting);
	~TcpLink();
	void Pump(uint64_t now);
	void AddToPoll(sock::PollSet& poll);
	std::string Remote() const { return remote_.ToString(); }
	sock::Address RemoteAddress() const { return remote_; }
	bool Broken() const { return broken_; }
	bool Ready() const { return !connecting_ && !broken_; }
	SocketHandle handle() const { return socket_; }
private:
	SocketHandle socket_;
	sock::Address remote_;
	bool connecting_, broken_;
	uint64_t started_;
};

} // namespace net
} // namespace snes9xpp

#endif
