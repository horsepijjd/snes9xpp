// Snes9x++ native netplay: wire protocol constants and message framing (internal).
// Copyright (C) 2026 the FCEUXK authors. GPL-2.0-or-later (see COPYING).
// Message flow ported from VirtuaNES-K's KNet.cpp by the same author; see README.md.

#ifndef SNES9XPP_NET_PROTOCOL_H
#define SNES9XPP_NET_PROTOCOL_H

#include "net.h"
#include "socket.h"

#include <string.h>
#include <string>

namespace snes9xpp {
namespace net {
namespace proto {

// Every connection starts with a 12-byte preamble in each direction:
// "S9XPPNET", protocol version, purpose (guest) or status (host), two zero bytes.
const char kMagic[8] = { 'S', '9', 'X', 'P', 'P', 'N', 'E', 'T' };
enum { kVersion = 1, kPreambleSize = 12, kTokenSize = 32 };

// Guest purposes.
enum { kPurposePlain = 0, kPurposeTls = 1, kPurposeGame = 2 };
// Host statuses.
enum { kStatusOk = 0, kStatusNoTls = 1, kStatusVersion = 2, kStatusPlainRefused = 3, kStatusUnknownToken = 4 };

enum Message {
	kPing = 1,          // host -> guest: u32 token
	kPong,              // guest -> host: u32 token
	kPolicy,            // guest -> host: u8 forced level or 255
	kPolicyReply,       // host -> guest: u8 level that applies
	kReject,            // host -> guest: u8 code, short string text
	kHello,             // guest -> host
	kRomOffer,          // host -> guest: sha[32]
	kRomChoice,         // guest -> host: u8 has the ROM
	kAdmitted,          // host -> guest: u8 slot (1..3, kSpectatorSlot)
	kLobby,             // host -> guest: lobby status
	kDelay,             // guest -> host: i8 delay choice
	kLobbyChat,         // guest -> host: text; host -> guest: u8 slot, nick, text
	kTransport,         // host -> guest: u8 level [+ token]
	kTransportReady,    // host -> guest: u8 level
	kStart,             // host -> guest: start header
	kBlob,              // host -> guest: u8 kind, blob
	kStartDone,         // host -> guest: empty
	kInput,             // guest -> host: u32 frame, u16 pad
	kFrame,             // host -> guest: u32 frame, u16 pads[4], u8 mask, u8 flags
	kExtras,            // host -> guest: u32 frame, chat lines, state blob
	kChat,              // guest -> host: text during the game
	kRoster,            // host -> guest: u8 slot, nick (empty: left)
	kEnd,               // either: short string reason
	kMessageCount
};

enum Reject {
	kRejectNoRom = 1, kRejectNeedState, kRejectVersion, kRejectFull, kRejectNoSpectators,
	kRejectStarted, kRejectEncryption, kRejectRomPeer, kRejectProtocol
};

enum HelloFlags { kHelloRom = 1, kHelloState = 2, kHelloSpectate = 4 };
enum LobbyFlags { kLobbySeparate = 1, kLobbyStarting = 2, kLobbyRollback = 4, kLobbyEncryptionReady = 8,
                  kLobbyForced = 16, kLobbyLateJoin = 32, kLobbySpectators = 64 };
enum BlobKind { kBlobRom = 1, kBlobSettings, kBlobSave, kBlobState };
enum FrameFlags { kFrameExtras = 1 };

inline size_t Limit(uint8_t type) {
	switch (type) {
	case kBlob: return kRomLimit + 16;
	case kExtras: return kStateLimit + 4096;
	case kStart: return 1024;
	default: return 2048;
	}
}

struct Packet {
	uint8_t type;
	Bytes body;
};

// Appends one framed message: u8 type, u32 length, body.
inline bool Send(Link& link, uint8_t type, const Bytes& body) {
	Bytes frame;
	frame.reserve(5 + body.size());
	util::Put8(frame, type);
	util::Put32(frame, static_cast<uint32_t>(body.size()));
	if (!body.empty()) util::PutBytes(frame, &body[0], body.size());
	return link.Write(&frame[0], frame.size());
}

// 1: a message was read. 0: incomplete. -1: protocol error (unknown type or oversized).
inline int Receive(Link& link, Packet& packet) {
	uint8_t header[5];
	if (link.Peek(header, 5) < 5) return 0;
	const uint32_t size = util::Load32(header + 1);
	if (header[0] < kPing || header[0] >= kMessageCount || size > Limit(header[0])) return -1;
	if (link.Available() < 5 + static_cast<size_t>(size)) return 0;
	link.Read(header, 5);
	packet.type = header[0];
	packet.body.resize(size);
	if (size) link.Read(&packet.body[0], size);
	return 1;
}

inline void Preamble(uint8_t out[kPreambleSize], uint8_t code) {
	memcpy(out, kMagic, 8);
	out[8] = kVersion;
	out[9] = code;
	out[10] = out[11] = 0;
}

} // namespace proto
} // namespace net
} // namespace snes9xpp

#endif
