// Snes9x++ native netplay: reliable ordered streams over UDP.
// Copyright (C) 2026 the FCEUXK authors. GPL-2.0-or-later (see COPYING).
// Design ported from VirtuaNES-K's KUdp.cpp by the same author.

#include "udp.h"
#include "directory.h"

#include <string.h>
#include <atomic>

namespace snes9xpp {
namespace net {

namespace {
const uint8_t kMagic[4] = { 'S', '9', 'U', '1' };
enum { Open = 1, Opened, Data, Ack, Close, KeepAlive };
enum { kHeader = 17, kPayload = 1150, kWindow = 64, kMaxConnections = 32 };
const uint64_t kIdleTimeout = 30000;
const uint64_t kSegmentTimeout = 15000;
const uint64_t kOpenTimeout = 8000;

std::mutex faultLock;
UdpEndpoint::Faults faults;
std::atomic<bool> faultsEnabled(false);
} // namespace

struct UdpConnection {
	UdpConnection() : sendNext(0), receiveNext(0), roundTrip(100), lastSeen(0), lastSent(0), created(0),
		open(false), broken(false), remoteClosed(false), abandoned(false) { memset(id, 0, sizeof(id)); }
	struct Segment {
		Segment() : first(0), sent(0), attempts(0) {}
		std::vector<uint8_t> bytes;
		uint64_t first, sent;
		unsigned attempts;
	};
	sock::Address address;
	uint8_t id[8];
	uint32_t sendNext, receiveNext;
	uint64_t roundTrip, lastSeen, lastSent, created;
	bool open, broken, remoteClosed, abandoned;
	std::string error;
	std::map<uint32_t, Segment> outgoing;
	std::map<uint32_t, std::vector<uint8_t> > incoming;
	// Shared with the link. Only the network worker thread touches either side.
	Bytes received;   // In order, not yet taken by the link.
	Bytes sendStream; // Written by the link, not yet split into segments.
	size_t sendUsed = 0;
};

namespace {
class UdpLink : public Link {
public:
	explicit UdpLink(const std::shared_ptr<UdpConnection>& connection) : connection_(connection) {}
	~UdpLink() { connection_->abandoned = true; }
	void Pump(uint64_t) {
		UdpConnection& c = *connection_;
		if (!c.received.empty()) {
			Deliver(&c.received[0], c.received.size());
			c.received.clear();
		}
		if (Link::PendingOutput()) {
			util::PutBytes(c.sendStream, &output_[outputUsed_], Link::PendingOutput());
			outputUsed_ = output_.size();
			CompactOutput();
		}
		if (c.broken && error_.empty()) error_ = c.error.empty() ? "The UDP connection to " + Remote() + " closed." : c.error;
	}
	size_t PendingOutput() const {
		const UdpConnection& c = *connection_;
		return Link::PendingOutput() + (c.sendStream.size() - c.sendUsed);
	}
	void AddToPoll(sock::PollSet&) {}
	std::string Remote() const { return connection_->address.ToString(); }
	sock::Address RemoteAddress() const { return connection_->address; }
	bool Broken() const { return connection_->broken && connection_->received.empty(); }
	bool Ready() const { return connection_->open && !connection_->broken; }
private:
	std::shared_ptr<UdpConnection> connection_;
};

uint32_t Next(unsigned& state) {
	state = state * 1103515245u + 12345u;
	return (state >> 16) & 0x7fff;
}
} // namespace

void UdpEndpoint::SetTestFaults(const Faults& value) {
	std::lock_guard<std::mutex> lock(faultLock);
	faults = value;
	faultsEnabled = value.loss > 0 || value.duplicate > 0 || value.reorder > 0;
}

UdpEndpoint::UdpEndpoint() : socket_(kNoSocket), hosting_(false), random_(1) {}

UdpEndpoint::~UdpEndpoint() {
	for (size_t i = 0; i < connections_.size(); ++i) {
		UdpConnection& c = *connections_[i];
		if (c.open && !c.broken) for (int n = 0; n < 2; ++n) SendControl(c, Close, 0);
		c.broken = true;
	}
	sock::Close(socket_);
}

bool UdpEndpoint::Listen(uint16_t port, bool loopbackOnly, std::string& error) {
	hosting_ = true;
	socket_ = sock::OpenUdp(port, loopbackOnly, error);
	return socket_ != kNoSocket;
}

bool UdpEndpoint::OpenClient(bool loopbackOnly, std::string& error) {
	hosting_ = false;
	socket_ = sock::OpenUdp(0, loopbackOnly, error);
	return socket_ != kNoSocket;
}

uint16_t UdpEndpoint::LocalPort() const {
	sock::Address local;
	return sock::LocalAddress(socket_, local) ? local.port : 0;
}

std::unique_ptr<Link> UdpEndpoint::Connect(const sock::Address& host) {
	std::shared_ptr<UdpConnection> connection(new UdpConnection);
	connection->address = host;
	connection->created = connection->lastSeen = util::NowMs();
	connection->lastSent = connection->created - 1000;
	if (!util::RandomBytes(connection->id, sizeof(connection->id))) {
		connection->broken = true;
		connection->error = "The system random number generator is unavailable.";
	}
	connections_.push_back(connection);
	return std::unique_ptr<Link>(new UdpLink(connection));
}

std::unique_ptr<Link> UdpEndpoint::Accept() {
	if (accepted_.empty()) return std::unique_ptr<Link>();
	std::shared_ptr<UdpConnection> connection = accepted_.front();
	accepted_.erase(accepted_.begin());
	return std::unique_ptr<Link>(new UdpLink(connection));
}

void UdpEndpoint::SetProbeAnswer(const std::string& request, const std::string& proof) {
	std::lock_guard<std::mutex> lock(probeLock_);
	probeRequest_ = request;
	probeProof_ = proof;
}

void UdpEndpoint::AddToPoll(sock::PollSet& poll) { poll.Add(socket_, true, false); }

void UdpEndpoint::SendRaw(const uint8_t* packet, size_t size, const sock::Address& to) {
	if (faultsEnabled) {
		Faults active;
		{
			std::lock_guard<std::mutex> lock(faultLock);
			active = faults;
			if (random_ == 1) random_ = active.seed ? active.seed : 1;
		}
		if (static_cast<int>(Next(random_) % 100) < active.loss) return;
		if (static_cast<int>(Next(random_) % 100) < active.reorder) {
			Delayed held;
			held.bytes.assign(packet, packet + size);
			held.to = to;
			held.due = util::NowMs() + 5 + Next(random_) % 30;
			delayed_.push_back(held);
			return;
		}
		if (static_cast<int>(Next(random_) % 100) < active.duplicate) sock::SendTo(socket_, packet, size, to);
	}
	sock::SendTo(socket_, packet, size, to);
}

void UdpEndpoint::FlushDelayed(uint64_t now, bool all) {
	for (size_t i = 0; i < delayed_.size();) {
		if (all || now >= delayed_[i].due) {
			sock::SendTo(socket_, &delayed_[i].bytes[0], delayed_[i].bytes.size(), delayed_[i].to);
			delayed_.erase(delayed_.begin() + static_cast<std::ptrdiff_t>(i));
		} else ++i;
	}
}

void UdpEndpoint::SendControl(const UdpConnection& c, uint8_t type, uint32_t sequence, const uint8_t* payload, size_t size) {
	uint8_t packet[kHeader + kPayload];
	memcpy(packet, kMagic, 4);
	packet[4] = type;
	memcpy(packet + 5, c.id, 8);
	packet[13] = static_cast<uint8_t>(sequence >> 24);
	packet[14] = static_cast<uint8_t>(sequence >> 16);
	packet[15] = static_cast<uint8_t>(sequence >> 8);
	packet[16] = static_cast<uint8_t>(sequence);
	if (size) memcpy(packet + kHeader, payload, size);
	SendRaw(packet, kHeader + size, c.address);
}

void UdpEndpoint::Receive(const uint8_t* packet, size_t size, const sock::Address& from, uint64_t now) {
	if (hosting_ && size == dir::kUdpProbeSize && !memcmp(packet, dir::kProbeWord, 8) && packet[8] == '\t') {
		std::lock_guard<std::mutex> lock(probeLock_);
		if (!probeProof_.empty() && probeRequest_.size() == size && !memcmp(packet, probeRequest_.data(), size))
			sock::SendTo(socket_, probeProof_.data(), probeProof_.size(), from);
		return;
	}
	if (size < kHeader || size > kHeader + kPayload || memcmp(packet, kMagic, 4)) return;
	const uint8_t type = packet[4];
	if (type < Open || type > KeepAlive || (type == Data ? size == kHeader : size != kHeader)) return;
	std::shared_ptr<UdpConnection> found;
	for (size_t i = 0; i < connections_.size(); ++i) {
		UdpConnection& candidate = *connections_[i];
		if (candidate.address == from && !memcmp(candidate.id, packet + 5, 8)) { found = connections_[i]; break; }
	}
	if (!found && hosting_ && type == Open) {
		if (connections_.size() >= kMaxConnections) return;
		found.reset(new UdpConnection);
		found->address = from;
		memcpy(found->id, packet + 5, 8);
		found->open = true;
		found->created = now;
		found->lastSent = now;
		connections_.push_back(found);
		accepted_.push_back(found);
	}
	if (!found || found->broken) return;
	UdpConnection& c = *found;
	c.lastSeen = now;
	const uint32_t sequence = (static_cast<uint32_t>(packet[13]) << 24) | (static_cast<uint32_t>(packet[14]) << 16) |
	                          (static_cast<uint32_t>(packet[15]) << 8) | packet[16];
	if (type == Open) {
		if (hosting_) SendControl(c, Opened, 0);
	} else if (type == Opened) {
		if (!hosting_) c.open = true;
	} else if (type == Close) {
		c.remoteClosed = true;
	} else if (c.open && type == Ack) {
		std::map<uint32_t, UdpConnection::Segment>::iterator sent = c.outgoing.find(sequence);
		if (sent != c.outgoing.end()) {
			if (sent->second.attempts == 1) c.roundTrip = (7 * c.roundTrip + (util::Elapsed(now, sent->second.first))) / 8;
			c.outgoing.erase(sent);
		}
	} else if (c.open && type == Data) {
		const int32_t ahead = static_cast<int32_t>(sequence - c.receiveNext);
		if (ahead < kWindow * 2) {
			if (ahead >= 0 && c.incoming.find(sequence) == c.incoming.end())
				c.incoming[sequence].assign(packet + kHeader, packet + size);
			SendControl(c, Ack, sequence);
		}
	}
}

bool UdpEndpoint::PumpConnection(UdpConnection& c, uint64_t now) {
	if (c.abandoned) {
		if (c.open && !c.broken) for (int n = 0; n < 2; ++n) SendControl(c, Close, 0);
		return false;
	}
	if (c.broken) return true; // Kept until the link lets go of it.
	if (util::Elapsed(now, c.lastSeen) >= kIdleTimeout) {
		c.broken = true;
		c.error = "The UDP connection to " + c.address.ToString() + " timed out.";
		return true;
	}
	if (!c.open) {
		if (util::Elapsed(now, c.created) >= kOpenTimeout) {
			c.broken = true;
			c.error = "No Snes9x++ UDP reply from " + c.address.ToString() + ".";
		} else if (util::Elapsed(now, c.lastSent) >= 150) {
			SendControl(c, Open, 0);
			c.lastSent = now;
		}
		return true;
	}
	for (;;) {
		std::map<uint32_t, std::vector<uint8_t> >::iterator next = c.incoming.find(c.receiveNext);
		if (next == c.incoming.end()) break;
		if (!next->second.empty()) util::PutBytes(c.received, &next->second[0], next->second.size());
		c.incoming.erase(next);
		++c.receiveNext;
	}
	if (c.remoteClosed && c.incoming.empty()) {
		c.broken = true;
		c.error = "The peer at " + c.address.ToString() + " closed the UDP connection.";
		return true;
	}
	while (c.sendUsed < c.sendStream.size() && (c.outgoing.empty() || c.sendNext - c.outgoing.begin()->first < kWindow)) {
		const size_t left = c.sendStream.size() - c.sendUsed;
		const size_t count = left < static_cast<size_t>(kPayload) ? left : static_cast<size_t>(kPayload);
		UdpConnection::Segment& segment = c.outgoing[c.sendNext++];
		segment.first = now;
		segment.bytes.assign(c.sendStream.begin() + static_cast<std::ptrdiff_t>(c.sendUsed),
		                     c.sendStream.begin() + static_cast<std::ptrdiff_t>(c.sendUsed + count));
		c.sendUsed += count;
	}
	if (c.sendUsed == c.sendStream.size()) {
		c.sendStream.clear();
		c.sendUsed = 0;
	} else if (c.sendUsed > 262144) {
		c.sendStream.erase(c.sendStream.begin(), c.sendStream.begin() + static_cast<std::ptrdiff_t>(c.sendUsed));
		c.sendUsed = 0;
	}
	for (std::map<uint32_t, UdpConnection::Segment>::iterator it = c.outgoing.begin(); it != c.outgoing.end(); ++it) {
		UdpConnection::Segment& segment = it->second;
		if (util::Elapsed(now, segment.first) >= kSegmentTimeout) {
			c.broken = true;
			c.error = "The UDP connection to " + c.address.ToString() + " stopped responding.";
			return true;
		}
		const uint64_t base = c.roundTrip < 20 ? 40 : c.roundTrip * 2;
		const unsigned shift = segment.attempts > 4 ? 3 : segment.attempts ? segment.attempts - 1 : 0;
		uint64_t delay = base << shift;
		if (delay > 500) delay = 500;
		if (!segment.attempts || util::Elapsed(now, segment.sent) >= delay) {
			SendControl(c, Data, it->first, &segment.bytes[0], segment.bytes.size());
			segment.sent = c.lastSent = now;
			++segment.attempts;
		}
	}
	if (util::Elapsed(now, c.lastSent) >= 1000) {
		SendControl(c, KeepAlive, 0);
		c.lastSent = now;
	}
	return true;
}

void UdpEndpoint::Pump(uint64_t now) {
	if (socket_ == kNoSocket) return;
	uint8_t packet[kHeader + kPayload + 1];
	for (int i = 0; i < 512; ++i) {
		sock::Address from;
		const int count = sock::ReceiveFrom(socket_, packet, sizeof(packet), from);
		if (count == -2) continue;
		if (count <= 0) break;
		Receive(packet, static_cast<size_t>(count), from, now);
	}
	for (size_t i = 0; i < connections_.size();) {
		if (PumpConnection(*connections_[i], now)) ++i;
		else connections_.erase(connections_.begin() + static_cast<std::ptrdiff_t>(i));
	}
	FlushDelayed(now, false);
}

} // namespace net
} // namespace snes9xpp
