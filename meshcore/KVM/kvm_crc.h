#ifndef KVM_CRC_H
#define KVM_CRC_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Mix one 32 bit word into the running tile fingerprint (unsigned, wraps by design).
static uint32_t kvm_crc_mix(uint32_t hval, uint32_t word)
{
	hval += (hval << 1) + (hval << 4) + (hval << 7) + (hval << 8) + (hval << 24);
	return hval ^ word;
}

// Hash `length` bytes at `bp`: full native-endian 4 byte words, then a zero padded final word
// built only from the 1-3 bytes that remain. Reads nothing outside bp[0..length).
static uint32_t kvm_crc_row(uint32_t hval, const unsigned char* bp, size_t length)
{
	uint32_t word;

	while (length >= 4)
	{
		memcpy(&word, bp, 4);
		hval = kvm_crc_mix(hval, word);
		bp += 4;
		length -= 4;
	}
	if (length > 0)
	{
		word = 0;
		memcpy(&word, bp, length);
		hval = kvm_crc_mix(hval, word);
	}
	return hval;
}

// Fingerprint a tile of 3 byte pixels inside a desktop buffer of `desktopsize` bytes whose rows
// are `stride_px` pixels wide. A row that is not wholly inside the buffer is skipped, so no
// byte outside it is read.
static uint32_t kvm_crc_tile(const unsigned char* desktop, long long desktopsize, int stride_px, int x, int y, int tilewidth, int tileheight)
{
	uint32_t hval = 0;
	long long height;
	long long pixels = desktopsize / 3;

	if (desktop == NULL || stride_px < 0 || x < 0 || y < 0 || tilewidth < 0 || tileheight < 0) { return 0; }
	for (height = y; height < (long long)y + tileheight; height++)
	{
		// All operands are below 2^32, so the product cannot overflow; compare in pixels before scaling by 3.
		long long rowpx = height * (long long)stride_px;
		if (rowpx > pixels) { break; }
		if (x > pixels - rowpx || tilewidth > pixels - rowpx - x) { continue; }
		hval = kvm_crc_row(hval, desktop + 3 * (rowpx + x), (size_t)tilewidth * 3);
	}
	return hval;
}

#endif
