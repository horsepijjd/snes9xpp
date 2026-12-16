// Snes9x++ native netplay: internal helpers.
// Copyright (C) 2026 the FCEUXK authors. GPL-2.0-or-later (see COPYING).

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincrypt.h>
#else
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#endif

#include "netutil.h"

#include <string.h>
#include <chrono>
#include <thread>

namespace snes9xpp {
namespace net {
namespace util {

uint64_t NowMs() {
	using namespace std::chrono;
	return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

void SleepMs(unsigned ms) {
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

void Put8(Bytes& out, uint8_t value) { out.push_back(value); }

void Put16(Bytes& out, uint16_t value) {
	out.push_back(static_cast<uint8_t>(value));
	out.push_back(static_cast<uint8_t>(value >> 8));
}

void Put32(Bytes& out, uint32_t value) {
	for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(value >> (i * 8)));
}

void PutBytes(Bytes& out, const void* data, size_t size) {
	if (!size) return;
	const uint8_t* first = static_cast<const uint8_t*>(data);
	out.insert(out.end(), first, first + size);
}

void PutShortString(Bytes& out, const std::string& text) {
	const size_t size = text.size() > 255 ? 255 : text.size();
	out.push_back(static_cast<uint8_t>(size));
	PutBytes(out, text.data(), size);
}

void PutBlob(Bytes& out, const Bytes& data) {
	Put32(out, static_cast<uint32_t>(data.size()));
	if (!data.empty()) PutBytes(out, &data[0], data.size());
}

uint8_t Reader::Get8() {
	if (!ok_ || pos_ + 1 > size_) { ok_ = false; return 0; }
	return data_[pos_++];
}

uint16_t Reader::Get16() {
	if (!ok_ || size_ - pos_ < 2) { ok_ = false; return 0; }
	const uint16_t value = static_cast<uint16_t>(data_[pos_] | (data_[pos_ + 1] << 8));
	pos_ += 2;
	return value;
}

uint32_t Reader::Get32() {
	if (!ok_ || size_ - pos_ < 4) { ok_ = false; return 0; }
	const uint32_t value = Load32(data_ + pos_);
	pos_ += 4;
	return value;
}

bool Reader::GetBytes(void* out, size_t size) {
	if (!ok_ || size_ - pos_ < size) { ok_ = false; return false; }
	if (size) memcpy(out, data_ + pos_, size);
	pos_ += size;
	return true;
}

std::string Reader::GetShortString(size_t limit) {
	const size_t size = Get8();
	if (!ok_ || size > limit || size_ - pos_ < size) { ok_ = false; return std::string(); }
	std::string text(reinterpret_cast<const char*>(data_ + pos_), size);
	pos_ += size;
	return text;
}

bool Reader::GetBlob(Bytes& out, size_t limit) {
	const uint32_t size = Get32();
	if (!ok_ || size > limit || size_ - pos_ < size) { ok_ = false; return false; }
	out.assign(data_ + pos_, data_ + pos_ + size);
	pos_ += size;
	return true;
}

uint32_t Load32(const uint8_t* data) {
	return static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8) |
	       (static_cast<uint32_t>(data[2]) << 16) | (static_cast<uint32_t>(data[3]) << 24);
}

void Store32(uint8_t* data, uint32_t value) {
	for (int i = 0; i < 4; ++i) data[i] = static_cast<uint8_t>(value >> (i * 8));
}

namespace {
const uint32_t kSha256Init[8] = {
	0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
};
const uint32_t kSha256K[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
	0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
	0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
	0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
	0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

inline uint32_t Rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

void Sha256Block(uint32_t state[8], const uint8_t* block) {
	uint32_t w[64];
	for (int i = 0; i < 16; ++i)
		w[i] = (static_cast<uint32_t>(block[i * 4]) << 24) | (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
		       (static_cast<uint32_t>(block[i * 4 + 2]) << 8) | block[i * 4 + 3];
	for (int i = 16; i < 64; ++i) {
		const uint32_t s0 = Rotr(w[i - 15], 7) ^ Rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
		const uint32_t s1 = Rotr(w[i - 2], 17) ^ Rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
	uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
	for (int i = 0; i < 64; ++i) {
		const uint32_t t1 = h + (Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25)) + ((e & f) ^ (~e & g)) + kSha256K[i] + w[i];
		const uint32_t t2 = (Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
		h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
	}
	state[0] += a; state[1] += b; state[2] += c; state[3] += d;
	state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}
} // namespace

void Sha256Digest(const void* data, size_t size, uint8_t digest[32]) {
	uint32_t state[8];
	memcpy(state, kSha256Init, sizeof(state));
	const uint8_t* bytes = static_cast<const uint8_t*>(data);
	size_t left = size;
	while (left >= 64) {
		Sha256Block(state, bytes);
		bytes += 64;
		left -= 64;
	}
	uint8_t tail[128];
	memset(tail, 0, sizeof(tail));
	if (left) memcpy(tail, bytes, left);
	tail[left] = 0x80;
	const size_t blocks = left + 9 > 64 ? 2 : 1;
	const uint64_t bits = static_cast<uint64_t>(size) * 8;
	for (int i = 0; i < 8; ++i) tail[blocks * 64 - 1 - i] = static_cast<uint8_t>(bits >> (i * 8));
	for (size_t i = 0; i < blocks; ++i) Sha256Block(state, tail + i * 64);
	for (int i = 0; i < 8; ++i) {
		digest[i * 4] = static_cast<uint8_t>(state[i] >> 24);
		digest[i * 4 + 1] = static_cast<uint8_t>(state[i] >> 16);
		digest[i * 4 + 2] = static_cast<uint8_t>(state[i] >> 8);
		digest[i * 4 + 3] = static_cast<uint8_t>(state[i]);
	}
}

std::string Hex(const void* data, size_t size) {
	static const char digits[] = "0123456789abcdef";
	const uint8_t* bytes = static_cast<const uint8_t*>(data);
	std::string text;
	text.reserve(size * 2);
	for (size_t i = 0; i < size; ++i) {
		text += digits[bytes[i] >> 4];
		text += digits[bytes[i] & 15];
	}
	return text;
}

namespace {
int HexDigit(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}
} // namespace

bool Unhex(const std::string& text, std::string& out) {
	out.clear();
	if (text.size() % 2) return false;
	for (size_t i = 0; i < text.size(); i += 2) {
		const int high = HexDigit(text[i]), low = HexDigit(text[i + 1]);
		if (high < 0 || low < 0) return false;
		out += static_cast<char>(high * 16 + low);
	}
	return true;
}

std::string CleanText(const std::string& text, size_t limit) {
	std::string clean;
	for (size_t i = 0; i < text.size(); ++i) {
		const unsigned char c = static_cast<unsigned char>(text[i]);
		if (c < 32 || c == 127) continue;
		clean += static_cast<char>(c);
	}
	if (clean.size() > limit) {
		size_t cut = limit;
		// Do not leave a partial UTF-8 sequence at the end.
		while (cut > 0 && (static_cast<unsigned char>(clean[cut]) & 0xC0) == 0x80) --cut;
		clean.resize(cut);
	}
	return clean;
}

bool RandomBytes(void* out, size_t size) {
#ifdef _WIN32
	HCRYPTPROV provider = 0;
	if (!CryptAcquireContextA(&provider, NULL, NULL, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT | CRYPT_SILENT)) return false;
	const BOOL ok = CryptGenRandom(provider, static_cast<DWORD>(size), static_cast<BYTE*>(out));
	CryptReleaseContext(provider, 0);
	return ok != FALSE;
#else
	const int fd = open("/dev/urandom", O_RDONLY);
	if (fd < 0) return false;
	uint8_t* bytes = static_cast<uint8_t*>(out);
	size_t done = 0;
	while (done < size) {
		const ssize_t count = read(fd, bytes + done, size - done);
		if (count <= 0) break;
		done += static_cast<size_t>(count);
	}
	close(fd);
	return done == size;
#endif
}

void SecureZero(void* data, size_t size) {
	volatile uint8_t* bytes = static_cast<volatile uint8_t*>(data);
	while (size--) *bytes++ = 0;
}

} // namespace util
} // namespace net
} // namespace snes9xpp
