// Snes9x++ native netplay: portable sockets and buffered links.
// Copyright (C) 2026 the FCEUXK authors. GPL-2.0-or-later (see COPYING).

#ifdef _WIN32
#ifndef FD_SETSIZE
#define FD_SETSIZE 256
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
typedef int socklen_t;
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "socket.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mutex>

namespace snes9xpp {
namespace net {
namespace sock {

namespace {
#ifdef _WIN32
inline SOCKET Native(SocketHandle socket) { return static_cast<SOCKET>(socket); }
inline bool WouldBlock() {
	const int error = WSAGetLastError();
	return error == WSAEWOULDBLOCK || error == WSAEINPROGRESS;
}
#else
inline int Native(SocketHandle socket) { return static_cast<int>(socket); }
inline bool WouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS || errno == EINTR; }
#endif

inline SocketHandle Handle(
#ifdef _WIN32
	SOCKET socket) { return socket == INVALID_SOCKET ? kNoSocket : static_cast<SocketHandle>(socket); }
#else
	int socket) { return socket < 0 ? kNoSocket : static_cast<SocketHandle>(socket); }
#endif

void Fill(sockaddr_in& native, const Address& address) {
	memset(&native, 0, sizeof(native));
	native.sin_family = AF_INET;
	native.sin_addr.s_addr = address.ip;
	native.sin_port = htons(address.port);
}

Address FromNative(const sockaddr_in& native) {
	Address address;
	address.ip = native.sin_addr.s_addr;
	address.port = ntohs(native.sin_port);
	return address;
}

std::mutex resolveLock;
} // namespace

bool Startup() {
#ifdef _WIN32
	static const bool started = [] {
		WSADATA data;
		return WSAStartup(MAKEWORD(2, 2), &data) == 0;
	}();
	return started;
#else
	return true;
#endif
}

void Close(SocketHandle socket) {
	if (socket == kNoSocket) return;
#ifdef _WIN32
	closesocket(Native(socket));
#else
	close(Native(socket));
#endif
}

bool Configure(SocketHandle socket, bool tcp) {
#ifdef _WIN32
	unsigned long nonblocking = 1;
	if (ioctlsocket(Native(socket), FIONBIO, &nonblocking) != 0) return false;
#else
	const int flags = fcntl(Native(socket), F_GETFL, 0);
	if (flags < 0 || fcntl(Native(socket), F_SETFL, flags | O_NONBLOCK) < 0) return false;
#ifdef SO_NOSIGPIPE
	int one = 1;
	setsockopt(Native(socket), SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
#endif
	if (tcp) {
		int enabled = 1;
		setsockopt(Native(socket), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&enabled), sizeof(enabled));
	}
	return true;
}

std::string Address::HostString() const {
	const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&ip);
	char text[32];
	snprintf(text, sizeof(text), "%u.%u.%u.%u", bytes[0], bytes[1], bytes[2], bytes[3]);
	return text;
}

std::string Address::ToString() const {
	char text[16];
	snprintf(text, sizeof(text), ":%u", port);
	return HostString() + text;
}

bool ParseHostPort(const std::string& text, uint16_t defaultPort, std::string& host, uint16_t& port) {
	host = text;
	unsigned long value = defaultPort;
	const size_t colon = text.rfind(':');
	if (colon != std::string::npos) {
		host = text.substr(0, colon);
		const char* first = text.c_str() + colon + 1;
		char* end = NULL;
		value = strtoul(first, &end, 10);
		if (first == end || *end) return false;
	}
	while (!host.empty() && host[0] == ' ') host.erase(0, 1);
	while (!host.empty() && host[host.size() - 1] == ' ') host.erase(host.size() - 1);
	if (host.empty() || value == 0 || value > 65535) return false;
	port = static_cast<uint16_t>(value);
	return true;
}

bool IsNumericAddress(const std::string& host) {
	if (host.empty()) return false;
	int dots = 0;
	for (size_t i = 0; i < host.size(); ++i) {
		if (host[i] == '.') ++dots;
		else if (host[i] < '0' || host[i] > '9') return false;
	}
	return dots == 3 && inet_addr(host.c_str()) != INADDR_NONE;
}

bool Resolve(const std::string& host, uint16_t port, Address& out) {
	if (!Startup() || host.empty()) return false;
	out.port = port;
	if (IsNumericAddress(host)) {
		out.ip = inet_addr(host.c_str());
		return true;
	}
	// gethostbyname is not reentrant on every platform.
	std::lock_guard<std::mutex> lock(resolveLock);
	hostent* entry = gethostbyname(host.c_str());
	if (!entry || entry->h_addrtype != AF_INET || entry->h_length != 4 || !entry->h_addr_list[0]) return false;
	memcpy(&out.ip, entry->h_addr_list[0], 4);
	return true;
}

SocketHandle ListenTcp(uint16_t port, bool loopbackOnly, std::string& error) {
	if (!Startup()) { error = "Could not initialize networking."; return kNoSocket; }
	SocketHandle listener = Handle(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
	if (listener == kNoSocket || !Configure(listener, true)) {
		Close(listener);
		error = "Could not create the TCP listener.";
		return kNoSocket;
	}
#ifdef _WIN32
	int exclusive = 1;
	setsockopt(Native(listener), SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
#else
	int reuse = 1;
	setsockopt(Native(listener), SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
#endif
	Address local;
	local.ip = loopbackOnly ? htonl(INADDR_LOOPBACK) : htonl(INADDR_ANY);
	local.port = port;
	sockaddr_in native;
	Fill(native, local);
	if (bind(Native(listener), reinterpret_cast<const sockaddr*>(&native), sizeof(native)) != 0 ||
	    listen(Native(listener), 16) != 0) {
		Close(listener);
		char text[96];
		snprintf(text, sizeof(text), "Could not listen on TCP port %u. Another program may be using it.", port);
		error = text;
		return kNoSocket;
	}
	return listener;
}

SocketHandle ConnectTcp(const Address& address) {
	if (!Startup()) return kNoSocket;
	SocketHandle socket = Handle(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
	if (socket == kNoSocket || !Configure(socket, true)) {
		Close(socket);
		return kNoSocket;
	}
	sockaddr_in native;
	Fill(native, address);
	if (connect(Native(socket), reinterpret_cast<const sockaddr*>(&native), sizeof(native)) != 0 && !WouldBlock()) {
		Close(socket);
		return kNoSocket;
	}
	return socket;
}

int ConnectResult(SocketHandle socket) {
	PollSet poll;
	poll.Add(socket, false, true);
	if (!poll.Wait(0)) return -1;
	if (!poll.Writable(socket)) return 0;
	int error = 0;
	socklen_t size = sizeof(error);
	if (getsockopt(Native(socket), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) != 0 || error) return -1;
	return 1;
}

SocketHandle Accept(SocketHandle listener, Address* peer) {
	sockaddr_in native;
	socklen_t size = sizeof(native);
	SocketHandle socket = Handle(accept(Native(listener), reinterpret_cast<sockaddr*>(&native), &size));
	if (socket == kNoSocket) return kNoSocket;
	if (!Configure(socket, true)) {
		Close(socket);
		return kNoSocket;
	}
	if (peer) *peer = FromNative(native);
	return socket;
}

SocketHandle OpenUdp(uint16_t port, bool loopbackOnly, std::string& error) {
	if (!Startup()) { error = "Could not initialize networking."; return kNoSocket; }
	SocketHandle socket = Handle(::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
	if (socket == kNoSocket || !Configure(socket, false)) {
		Close(socket);
		error = "Could not create a UDP socket.";
		return kNoSocket;
	}
#ifdef _WIN32
	if (port) {
		int exclusive = 1;
		setsockopt(Native(socket), SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
	}
	// Ignore ICMP port unreachable reports, which otherwise fail the next recvfrom.
	BOOL report = FALSE;
	DWORD returned = 0;
	WSAIoctl(Native(socket), _WSAIOW(IOC_VENDOR, 12), &report, sizeof(report), NULL, 0, &returned, NULL, NULL);
#endif
	int buffer = 512 * 1024;
	setsockopt(Native(socket), SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buffer), sizeof(buffer));
	setsockopt(Native(socket), SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&buffer), sizeof(buffer));
	Address local;
	local.ip = loopbackOnly ? htonl(INADDR_LOOPBACK) : htonl(INADDR_ANY);
	local.port = port;
	sockaddr_in native;
	Fill(native, local);
	if (bind(Native(socket), reinterpret_cast<const sockaddr*>(&native), sizeof(native)) != 0) {
		Close(socket);
		char text[96];
		snprintf(text, sizeof(text), "Could not bind UDP port %u. Another program may be using it.", port);
		error = text;
		return kNoSocket;
	}
	return socket;
}

bool LocalAddress(SocketHandle socket, Address& out) {
	sockaddr_in native;
	socklen_t size = sizeof(native);
	if (getsockname(Native(socket), reinterpret_cast<sockaddr*>(&native), &size) != 0) return false;
	out = FromNative(native);
	return true;
}

int Send(SocketHandle socket, const void* data, size_t size) {
	const int amount = static_cast<int>(size > 65536 ? 65536 : size);
#if defined(MSG_NOSIGNAL)
	const int sent = static_cast<int>(send(Native(socket), static_cast<const char*>(data), amount, MSG_NOSIGNAL));
#else
	const int sent = static_cast<int>(send(Native(socket), static_cast<const char*>(data), amount, 0));
#endif
	if (sent > 0) return sent;
	return sent < 0 && WouldBlock() ? 0 : -1;
}

int Receive(SocketHandle socket, void* data, size_t size) {
	const int amount = static_cast<int>(size > 65536 ? 65536 : size);
	const int received = static_cast<int>(recv(Native(socket), static_cast<char*>(data), amount, 0));
	if (received > 0) return received;
	return received < 0 && WouldBlock() ? 0 : -1;
}

int SendTo(SocketHandle socket, const void* data, size_t size, const Address& to) {
	sockaddr_in native;
	Fill(native, to);
	const int sent = static_cast<int>(sendto(Native(socket), static_cast<const char*>(data), static_cast<int>(size), 0,
	                                         reinterpret_cast<const sockaddr*>(&native), sizeof(native)));
	if (sent >= 0) return sent;
	return WouldBlock() ? 0 : -1;
}

int ReceiveFrom(SocketHandle socket, void* data, size_t size, Address& from) {
	sockaddr_in native;
	socklen_t length = sizeof(native);
	const int received = static_cast<int>(recvfrom(Native(socket), static_cast<char*>(data), static_cast<int>(size), 0,
	                                               reinterpret_cast<sockaddr*>(&native), &length));
	if (received < 0) {
#ifdef _WIN32
		const int error = WSAGetLastError();
		// Oversized or reset datagrams are skipped, not fatal.
		if (error == WSAEMSGSIZE || error == WSAECONNRESET) return -2;
#endif
		return WouldBlock() ? 0 : -1;
	}
	from = FromNative(native);
	return received;
}

void PollSet::Clear() { entries_.clear(); }

void PollSet::Add(SocketHandle socket, bool read, bool write) {
	if (socket == kNoSocket || (!read && !write)) return;
	for (size_t i = 0; i < entries_.size(); ++i) {
		if (entries_[i].socket == socket) {
			entries_[i].read = entries_[i].read || read;
			entries_[i].write = entries_[i].write || write;
			return;
		}
	}
	Entry entry = { socket, read, write, false, false };
	entries_.push_back(entry);
}

bool PollSet::Wait(int timeoutMs) {
#ifdef _WIN32
	fd_set reads, writes, errors;
	FD_ZERO(&reads);
	FD_ZERO(&writes);
	FD_ZERO(&errors);
	size_t used = 0;
	for (size_t i = 0; i < entries_.size() && used < FD_SETSIZE; ++i, ++used) {
		if (entries_[i].read) FD_SET(Native(entries_[i].socket), &reads);
		if (entries_[i].write) {
			FD_SET(Native(entries_[i].socket), &writes);
			FD_SET(Native(entries_[i].socket), &errors); // Failed non-blocking connects.
		}
	}
	if (!used) {
		if (timeoutMs > 0) util::SleepMs(static_cast<unsigned>(timeoutMs));
		return true;
	}
	timeval wait;
	wait.tv_sec = timeoutMs < 0 ? 0 : timeoutMs / 1000;
	wait.tv_usec = timeoutMs < 0 ? 0 : (timeoutMs % 1000) * 1000;
	const int ready = select(0, &reads, &writes, &errors, timeoutMs < 0 ? NULL : &wait);
	if (ready < 0) return false;
	for (size_t i = 0; i < entries_.size(); ++i) {
		entries_[i].readable = ready > 0 && FD_ISSET(Native(entries_[i].socket), &reads);
		entries_[i].writable = ready > 0 && (FD_ISSET(Native(entries_[i].socket), &writes) ||
		                                     FD_ISSET(Native(entries_[i].socket), &errors));
	}
	return true;
#else
	std::vector<pollfd> fds(entries_.size());
	for (size_t i = 0; i < entries_.size(); ++i) {
		fds[i].fd = Native(entries_[i].socket);
		fds[i].events = static_cast<short>((entries_[i].read ? POLLIN : 0) | (entries_[i].write ? POLLOUT : 0));
		fds[i].revents = 0;
	}
	const int ready = poll(fds.empty() ? NULL : &fds[0], fds.size(), timeoutMs);
	if (ready < 0 && errno != EINTR) return false;
	for (size_t i = 0; i < entries_.size(); ++i) {
		const short events = ready > 0 ? fds[i].revents : 0;
		entries_[i].readable = (events & (POLLIN | POLLHUP | POLLERR)) != 0;
		entries_[i].writable = (events & (POLLOUT | POLLHUP | POLLERR)) != 0;
	}
	return true;
#endif
}

bool PollSet::Readable(SocketHandle socket) const {
	for (size_t i = 0; i < entries_.size(); ++i)
		if (entries_[i].socket == socket) return entries_[i].readable;
	return false;
}

bool PollSet::Writable(SocketHandle socket) const {
	for (size_t i = 0; i < entries_.size(); ++i)
		if (entries_[i].socket == socket) return entries_[i].writable;
	return false;
}

WakeSignal::WakeSignal() : socket_(kNoSocket) {}
WakeSignal::~WakeSignal() { Close(socket_); }

bool WakeSignal::Open() {
	std::string error;
	socket_ = OpenUdp(0, true, error);
	return socket_ != kNoSocket && LocalAddress(socket_, address_);
}

void WakeSignal::Signal() {
	if (socket_ == kNoSocket) return;
	const char byte = 1;
	SendTo(socket_, &byte, 1, address_);
}

void WakeSignal::Drain() {
	char bytes[64];
	Address from;
	for (int i = 0; i < 64 && ReceiveFrom(socket_, bytes, sizeof(bytes), from) != 0; ++i) {}
}

} // namespace sock

bool Link::Write(const void* data, size_t size) {
	if (Broken() || PendingOutput() + size > outputLimit_) {
		if (error_.empty()) error_ = "The connection's send buffer overflowed.";
		return false;
	}
	CompactOutput();
	util::PutBytes(output_, data, size);
	return true;
}

void Link::CompactOutput() {
	if (outputUsed_ && (outputUsed_ == output_.size() || outputUsed_ > 65536)) {
		output_.erase(output_.begin(), output_.begin() + static_cast<std::ptrdiff_t>(outputUsed_));
		outputUsed_ = 0;
	}
}

size_t Link::Read(void* out, size_t size) {
	const size_t count = Peek(out, size);
	inputUsed_ += count;
	if (inputUsed_ == input_.size()) {
		input_.clear();
		inputUsed_ = 0;
	} else if (inputUsed_ > 65536) {
		input_.erase(input_.begin(), input_.begin() + static_cast<std::ptrdiff_t>(inputUsed_));
		inputUsed_ = 0;
	}
	return count;
}

size_t Link::Peek(void* out, size_t size) const {
	const size_t count = Available() < size ? Available() : size;
	if (count) memcpy(out, &input_[inputUsed_], count);
	return count;
}

void Link::Deliver(const void* data, size_t size) { util::PutBytes(input_, data, size); }

TcpLink::TcpLink(SocketHandle socket, const sock::Address& remote, bool connecting)
	: socket_(socket), remote_(remote), connecting_(connecting), broken_(socket == kNoSocket), started_(util::NowMs()) {}

TcpLink::~TcpLink() { sock::Close(socket_); }

void TcpLink::AddToPoll(sock::PollSet& poll) {
	if (broken_) return;
	poll.Add(socket_, !connecting_, connecting_ || PendingOutput() > 0);
}

void TcpLink::Pump(uint64_t now) {
	if (broken_) return;
	if (connecting_) {
		const int result = sock::ConnectResult(socket_);
		if (result < 0 || (result == 0 && util::Elapsed(now, started_) > 10000)) {
			broken_ = true;
			error_ = "Could not connect to " + remote_.ToString() + ".";
			return;
		}
		if (result == 0) return;
		connecting_ = false;
	}
	uint8_t buffer[16384];
	for (int i = 0; i < 64; ++i) {
		const int received = sock::Receive(socket_, buffer, sizeof(buffer));
		if (received == 0) break;
		if (received < 0) {
			broken_ = true;
			if (error_.empty()) error_ = "The connection to " + remote_.ToString() + " closed.";
			return;
		}
		Deliver(buffer, static_cast<size_t>(received));
	}
	while (PendingOutput()) {
		const int sent = sock::Send(socket_, &output_[outputUsed_], PendingOutput());
		if (sent == 0) break;
		if (sent < 0) {
			broken_ = true;
			if (error_.empty()) error_ = "The connection to " + remote_.ToString() + " closed.";
			return;
		}
		outputUsed_ += static_cast<size_t>(sent);
	}
	CompactOutput();
}

} // namespace net
} // namespace snes9xpp
