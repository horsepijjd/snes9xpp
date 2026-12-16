// Snes9x++ native netplay: reliable ordered streams over UDP (internal).
// Copyright (C) 2026 the FCEUXK authors. GPL-2.0-or-later (see COPYING).
// Design ported from VirtuaNES-K's KUdp.cpp by the same author: numbered datagrams,
// acknowledgments, retransmission with backoff, reordering and duplicate removal.

#ifndef SNES9XPP_NET_UDP_H
#define SNES9XPP_NET_UDP_H

#include "socket.h"

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace snes9xpp {
namespace net {

struct UdpConnection;

// One UDP socket carrying any number of reliable connections. A host listens on its game
// port; a guest opens one endpoint per connection so each uses its own local port.
class UdpEndpoint {
public:
	UdpEndpoint();
	~UdpEndpoint();
	bool Listen(uint16_t port, bool loopbackOnly, std::string& error);
	bool OpenClient(bool loopbackOnly, std::string& error);
	// Guest: starts opening a connection. The returned link becomes Ready() once the host answers.
	std::unique_ptr<Link> Connect(const sock::Address& host);
	// Host: a connection a guest has opened since the last call, or null.
	std::unique_ptr<Link> Accept();
	void Pump(uint64_t now);
	void AddToPoll(sock::PollSet& poll);
	// ZBattle II port check: answer request ("S9PROBE1\t<cookie>\n", 42 bytes) with proof. Empty strings stop answering.
	void SetProbeAnswer(const std::string& request, const std::string& proof);
	uint16_t LocalPort() const;

	// Test hook: simulated loss, duplication and reordering of outgoing datagrams, in percent.
	struct Faults {
		Faults() : loss(0), duplicate(0), reorder(0), seed(1) {}
		int loss, duplicate, reorder;
		unsigned seed;
	};
	static void SetTestFaults(const Faults& faults);

private:
	void Receive(const uint8_t* packet, size_t size, const sock::Address& from, uint64_t now);
	bool PumpConnection(UdpConnection& connection, uint64_t now);
	void SendRaw(const uint8_t* packet, size_t size, const sock::Address& to);
	void SendControl(const UdpConnection& connection, uint8_t type, uint32_t sequence,
	                 const uint8_t* payload = NULL, size_t size = 0);
	void FlushDelayed(uint64_t now, bool all);

	SocketHandle socket_;
	bool hosting_;
	std::vector<std::shared_ptr<UdpConnection> > connections_;
	std::vector<std::shared_ptr<UdpConnection> > accepted_;
	std::mutex probeLock_;
	std::string probeRequest_, probeProof_;
	struct Delayed { std::vector<uint8_t> bytes; sock::Address to; uint64_t due; };
	std::vector<Delayed> delayed_;
	unsigned random_;

	UdpEndpoint(const UdpEndpoint&);
	UdpEndpoint& operator=(const UdpEndpoint&);
};

} // namespace net
} // namespace snes9xpp

#endif
