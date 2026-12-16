// Snes9x++ native netplay: internal helpers (byte buffers, SHA-256, hex, text cleanup, clocks).
// Copyright (C) 2026 the FCEUXK authors. GPL-2.0-or-later (see COPYING).
// Ported from VirtuaNES-K's KNet.cpp/KSha256.c by the same author.

#ifndef SNES9XPP_NET_NETUTIL_H
#define SNES9XPP_NET_NETUTIL_H

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace snes9xpp {
namespace net {

typedef std::vector<uint8_t> Bytes;

namespace util {

// Milliseconds from a monotonic clock.
uint64_t NowMs();
// Milliseconds from then to now, 0 when then is later (a timestamp taken after now was read).
inline uint64_t Elapsed(uint64_t now, uint64_t then) { return now > then ? now - then : 0; }
void SleepMs(unsigned ms);

void Put8(Bytes& out, uint8_t value);
void Put16(Bytes& out, uint16_t value);
void Put32(Bytes& out, uint32_t value);
void PutBytes(Bytes& out, const void* data, size_t size);
// One length byte followed by at most 255 bytes.
void PutShortString(Bytes& out, const std::string& text);
// Four length bytes followed by the data.
void PutBlob(Bytes& out, const Bytes& data);

// Bounds-checked reader. Every Get fails once the input is exhausted; ok() then stays false.
class Reader {
public:
	Reader(const uint8_t* data, size_t size) : data_(data), size_(size), pos_(0), ok_(true) {}
	explicit Reader(const Bytes& bytes) : data_(bytes.empty() ? NULL : &bytes[0]), size_(bytes.size()), pos_(0), ok_(true) {}
	uint8_t Get8();
	uint16_t Get16();
	uint32_t Get32();
	bool GetBytes(void* out, size_t size);
	std::string GetShortString(size_t limit);
	bool GetBlob(Bytes& out, size_t limit);
	size_t Remaining() const { return ok_ ? size_ - pos_ : 0; }
	bool ok() const { return ok_; }
	bool AtEnd() const { return ok_ && pos_ == size_; }
private:
	const uint8_t* data_;
	size_t size_, pos_;
	bool ok_;
};

uint32_t Load32(const uint8_t* data);
void Store32(uint8_t* data, uint32_t value);

void Sha256Digest(const void* data, size_t size, uint8_t digest[32]);
std::string Hex(const void* data, size_t size);
bool Unhex(const std::string& text, std::string& out);

// Removes control characters and truncates to at most limit bytes without splitting a UTF-8 sequence.
std::string CleanText(const std::string& text, size_t limit);

// Fills the buffer from the system random source. Returns false when it is unavailable.
bool RandomBytes(void* out, size_t size);

// Overwrites memory that held key material.
void SecureZero(void* data, size_t size);

} // namespace util
} // namespace net
} // namespace snes9xpp

#endif
