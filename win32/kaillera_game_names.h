#ifndef KAILLERA_GAME_NAMES_H
#define KAILLERA_GAME_NAMES_H

// Returns the bundled No-Intro title for a 32-byte SHA-256 digest, or nullptr.
const char *KailleraGameNameForSHA256(const unsigned char *sha256);

const char *KailleraGameNameForCRC(unsigned int size, unsigned int crc);

#endif
